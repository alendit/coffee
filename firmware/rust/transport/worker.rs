//! A directional worker sleeps between UART leases. A lease is available
//! only after both queue members are installed. Completion hands them back
//! to the supervisor before the worker waits for another start.
#![forbid(unsafe_code)]
use super::{forward, receipts::Drain, worker_adapter::*};
use crate::{control, snapshots::UartTransfer};
use core::mem::MaybeUninit;
mod input;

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
            let steam = self.perform(STEAM);
            let intercept = self
                .endpoint
                .borrow(true, |core, _| {
                    control::update_water(Some(core), steam, self.endpoint.now())
                })
                .unwrap_or(false);
            let Some(bytes) = self.transfer.bytes.get(..count as usize) else {
                break;
            };
            let ok = if intercept || controlled {
                self.input(count as usize)
            } else {
                let sent = self.endpoint.raw(bytes, self.transfer.time_us);
                self.check_write(sent, count as usize)
            };
            if !ok {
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
            let direction = self.endpoint.port() as u32;
            let Some(due) = self.endpoint.borrow(false, |core, ledger| {
                let event = core.service_direction(direction, self.endpoint.now(), &mut slot);
                control::sync_receipt(core, ledger, direction);
                event
            }) else {
                break;
            };
            if !closing {
                self.perform(REFRESH);
            }
            let Some(event) = due else { break };
            ok = if event.startup_prime_off {
                self.prime_off(event)
            } else {
                let Some(bytes) = event.output.get(..usize::from(event.output_length)) else {
                    return false;
                };
                closing && bytes.is_empty() || self.write_raw(bytes, event.rx_us)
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
        let Some(authorized) = self.endpoint.borrow(true, |core, _| {
            control::authorize(Some(core), Some(event), self.endpoint.now())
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
        self.complete(event);
        self.perform(REFRESH);
        result == forward::CANCELLED
            || self.check_write((result, count), usize::from(event.output_length))
    }

    fn complete(&self, event: &control::Event) {
        if event.frame_id != 0 {
            self.endpoint
                .borrow(false, |core, _| control::complete(Some(core), Some(event)));
        }
    }

    fn write_raw(&mut self, data: &[u8], now: u64) -> bool {
        self.check_write(self.endpoint.raw(data, now), data.len())
    }

    fn check_write(&mut self, (result, count): (u32, usize), requested: usize) -> bool {
        if result == forward::COMPLETE {
            return true;
        }
        self.endpoint.abandon(requested.saturating_sub(count));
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
