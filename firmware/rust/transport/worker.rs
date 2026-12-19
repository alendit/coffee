//! A directional worker sleeps between UART leases. A lease is available
//! only after both queue members are installed. Completion hands them back
//! to the supervisor before the worker waits for another start.
#![forbid(unsafe_code)]
use super::{forward, receipts::Drain, worker_adapter::*};
use crate::{control, snapshots::UartTransfer};
use core::mem::MaybeUninit;

struct Lease<'a> {
    endpoint: &'a mut Endpoint,
    transfer: UartTransfer,
}

impl Endpoint {
    fn take(&mut self) -> Option<Lease<'_>> {
        let mut transfer = UartTransfer::EMPTY;
        if self.io(TAKE, &mut transfer) == 0 {
            return None;
        }
        Some(Lease {
            endpoint: self,
            transfer,
        })
    }

    pub(super) fn work(&mut self) {
        if self.port() >= 2 {
            return;
        }
        while let Some(mut lease) = self.take() {
            if lease.start() {
                lease.run();
            }
            lease.finish();
        }
    }
}

impl Lease<'_> {
    #[inline(always)]
    fn perform(&mut self, op: u8) -> bool {
        self.endpoint.io(op, &mut self.transfer) != 0
    }

    fn member(&mut self, op: u8) -> u8 {
        u8::try_from(self.endpoint.io(op, &mut self.transfer)).unwrap_or(BAD_MEMBER)
    }

    fn start(&mut self) -> bool {
        loop {
            let state = self.endpoint.io(START, &mut self.transfer);
            // A committed lease must enter run() even if it is already
            // stopping. That path records the final stack sample.
            if state & i32::from(COMMITTED) != 0 {
                return true;
            }
            if state & i32::from(STOPPING | FAULTED) != 0 || !self.perform(WAIT_START) {
                return false;
            }
            // A wakeup is only a hint. Check the committed flag again.
        }
    }

    #[inline(never)]
    fn command(&mut self) {
        let port = self.endpoint.port();
        let id = self.transfer.id;
        let generation = self.transfer.run_generation;
        let bit = 1u8 << port;
        let Some(mut owned) = self.endpoint.locked(&mut self.transfer, |commands, _| {
            commands.take(port, id).then(|| commands.owned() & bit != 0)
        }) else {
            self.perform(FAULT);
            return;
        };
        let cleanup = owned && self.perform(CLEANUP);
        let mut count = 0;
        let mut time = 0;
        let result = if cleanup && !self.service(false) {
            forward::CANCELLED
        } else {
            if cleanup {
                owned = self.endpoint.locked(&mut self.transfer, |commands, _| {
                    commands.owned() & bit != 0
                });
            }
            if self.transfer.direction as usize != port
                || self.transfer.length == 0
                || self.transfer.length as usize > self.transfer.bytes.len()
            {
                forward::IO_ERROR
            } else if owned {
                forward::CONTROL_OWNED
            } else if generation != self.transfer.run_generation || !self.perform(RUNNING) {
                forward::CANCELLED
            } else {
                let sent = self.endpoint.io(SEND, &mut self.transfer);
                count = self.transfer.length as u16;
                time = self.transfer.time_us;
                sent as u32
            }
        };
        let fault = self.endpoint.locked(&mut self.transfer, |commands, _| {
            commands.finish(port, id, result, count, time)
        });
        if fault != 0 {
            self.transfer.fault = fault;
            self.perform(TX_FAULT);
        }
    }

    fn drain(&mut self) {
        while !self.perform(STOP) {
            let count = self.endpoint.io(READ, &mut self.transfer);
            if count == 0 {
                break;
            }
            if count < 0 || count as usize > self.transfer.bytes.len() {
                self.perform(READ_ERROR);
                break;
            }
            self.transfer.length = count as u32;
            let port = self.endpoint.port();
            let controlled = self
                .endpoint
                .locked(&mut self.transfer, |commands, _| commands.inspect(port));
            let route = if self.perform(STEAM) || controlled {
                CONTROL
            } else {
                FORWARD
            };
            if !self.perform(route) {
                break;
            }
            // Even a continuously busy RX must give queued commands a turn.
            match self.member(POLL) {
                COMMAND => self.command(),
                IDLE | DATA | OTHER => {}
                event => {
                    if event == RX_ERROR {
                        self.perform(RX_ERROR);
                    }
                    self.perform(FAULT);
                    break;
                }
            }
        }
    }

    fn run(&mut self) {
        self.perform(SAMPLE);
        while !self.perform(STOP) {
            match self.member(WAIT) {
                IDLE => {}
                COMMAND => self.command(),
                DATA => self.drain(),
                OTHER => {
                    self.perform(SAMPLE);
                    continue;
                }
                RX_ERROR => {
                    self.perform(RX_ERROR);
                    break;
                }
                _ => {
                    self.perform(FAULT);
                    break;
                }
            }
            if !self.service(false) {
                break;
            }
            self.perform(SAMPLE);
        }
        self.perform(SAMPLE);
    }

    // Keep service scratch off the frame used while forwarding live RX.
    // Shutdown gives a pinned candidate and its rescan one turn each.
    #[inline(never)]
    fn service(&mut self, closing: bool) -> bool {
        let mut slot = MaybeUninit::uninit();
        let mut ok = true;
        let turns = if closing { 2 } else { 1 };
        for _ in 0..turns {
            let Some(due) = self.endpoint.due(&mut slot) else {
                break;
            };
            if !closing {
                self.perform(REFRESH);
            }
            let Some(event) = due else { break };
            ok = if event.startup_prime_off {
                self.prime_off(event)
            } else {
                closing && event.output_length == 0 || self.endpoint.send(RAW, event).0 != 0
            };
            if !ok {
                break;
            }
        }
        if closing {
            self.perform(REFRESH);
        }
        ok
    }

    fn prime_off(&mut self, event: &mut control::Event) -> bool {
        if !event.ready {
            return true;
        }
        let Some(authorized) = self.endpoint.borrow(true, |core, _, now| {
            control::authorize(Some(core), Some(event), now)
        }) else {
            return false;
        };
        let (result, count) = if authorized && !event.dropped && event.output_length != 0 {
            let sent = self.endpoint.send(FRAME, event);
            event.tx_succeeded = sent.0 == forward::COMPLETE;
            sent
        } else {
            (forward::CANCELLED, 0)
        };
        if event.frame_id != 0 {
            self.endpoint.borrow(false, |core, _, _| {
                control::complete(Some(core), Some(event))
            });
        }
        self.perform(REFRESH);
        if matches!(result, forward::COMPLETE | forward::CANCELLED) {
            return true;
        }
        self.endpoint
            .abandon(usize::from(event.output_length).saturating_sub(count));
        self.transfer.fault = super::receipts::tx_fault(result);
        self.perform(TX_FAULT);
        false
    }

    fn finish(mut self) {
        self.service(true);
        let port = self.endpoint.port();
        loop {
            let action = self
                .endpoint
                .locked(&mut self.transfer, |commands, _| commands.drain(port));
            match action {
                Drain::Done => break,
                Drain::Wait => {
                    self.perform(PAUSE);
                }
                Drain::Cancel => match self.member(CANCEL) {
                    COMMAND => {
                        self.endpoint.locked(&mut self.transfer, |commands, item| {
                            commands.cancel(port, item.id)
                        });
                    }
                    BAD_MEMBER => break,
                    _ => {}
                },
            }
        }
        self.perform(FINISH);
    }
}
