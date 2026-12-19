//! A directional worker sleeps between UART leases. A lease is available
//! only after both queue members are installed. Completion hands them back
//! to the supervisor before the worker waits for another start.
#![forbid(unsafe_code)]
use super::{forward, receipts::Drain, worker_adapter::*};
use crate::snapshots::UartTransfer;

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
            if lease.perform(START) {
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

    #[inline(never)]
    fn command(&mut self) {
        let port = self.endpoint.port();
        let id = self.transfer.id;
        let generation = self.transfer.run_generation;
        let bit = 1u8 << port;
        let taken = self
            .endpoint
            .locked(&mut self.transfer, |commands, _| commands.take(port, id));
        if !taken {
            self.perform(FAULT);
            return;
        }
        let mut owned = self.transfer.owned & bit != 0;
        let cleanup = owned && self.perform(CLEANUP);
        let mut count = 0;
        let mut time = 0;
        let result = if cleanup && !self.perform(SERVICE) {
            forward::CANCELLED
        } else {
            if cleanup {
                owned = self
                    .endpoint
                    .locked(&mut self.transfer, |_, live| live.owned & bit != 0);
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
            let bit = 1u8 << self.endpoint.port();
            let controlled = self.endpoint.locked(&mut self.transfer, |_, live| {
                (live.owned | live.monitor) & bit != 0
            });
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
            if !self.perform(SERVICE) {
                break;
            }
            self.perform(SAMPLE);
        }
        self.perform(SAMPLE);
    }

    fn finish(mut self) {
        self.perform(FINAL);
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
