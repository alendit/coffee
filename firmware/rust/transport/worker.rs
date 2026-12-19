//! A directional worker sleeps between UART leases. A lease is available
//! only after both queue members are installed. Completion hands them back
//! to the supervisor before the worker waits for another start.
#![forbid(unsafe_code)]
use super::{forward, receipts::Drain, worker_adapter::*};
use crate::{control, snapshots::UartTransfer};
use core::mem::MaybeUninit;
mod input;
mod transmit;
use transmit::Source;

struct Lease<'a> {
    endpoint: &'a mut Endpoint,
    transfer: &'a mut UartTransfer,
}

impl Endpoint {
    fn abandon(&self, count: usize) {
        self.traffic_frame(|state| {
            state.abandoned_bytes = state
                .abandoned_bytes
                .saturating_add(u32::try_from(count).unwrap_or(u32::MAX))
        });
    }

    pub(super) fn work(&mut self, transfer: &mut UartTransfer, scratch: &mut Scratch) {
        loop {
            *transfer = UartTransfer::EMPTY;
            if self.io(TAKE, transfer) == 0 {
                return;
            }
            let mut lease = Lease {
                endpoint: self,
                transfer,
            };
            if lease.start() {
                lease.run(scratch);
            }
            lease.finish(scratch);
        }
    }
}

impl Lease<'_> {
    #[inline(always)]
    fn perform(&mut self, op: u8) -> bool {
        self.endpoint.io(op, self.transfer) != 0
    }

    fn member(&mut self, op: u8) -> u8 {
        u8::try_from(self.endpoint.io(op, self.transfer)).unwrap_or(BAD_MEMBER)
    }

    fn start(&mut self) -> bool {
        loop {
            let state = self.endpoint.io(START, self.transfer);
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
    fn command(&mut self, scratch: &mut Scratch) {
        let port = self.endpoint.port();
        let id = self.transfer.id;
        let generation = self.transfer.run_generation;
        let bit = 1u8 << port;
        let Some(mut owned) = self.endpoint.locked(self.transfer, |commands, _| {
            commands.take(port, id).then(|| commands.owned() & bit != 0)
        }) else {
            self.perform(FAULT);
            return;
        };
        let cleanup = owned && self.perform(CLEANUP);
        let mut count = 0;
        let mut time = 0;
        let result = if cleanup && !self.service(scratch, false) {
            forward::CANCELLED
        } else {
            if cleanup {
                owned = self
                    .endpoint
                    .locked(self.transfer, |commands, _| commands.owned() & bit != 0);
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
                let bytes = self
                    .transfer
                    .bytes
                    .get(..self.transfer.length as usize)
                    .unwrap_or_default();
                let sent = self.endpoint.transmit(Source::Command(bytes));
                count = sent.1 as u16;
                time = sent.2;
                sent.0
            }
        };
        let fault = self.endpoint.locked(self.transfer, |commands, _| {
            commands.finish(port, id, result, count, time)
        });
        if fault != 0 {
            self.transfer.fault = fault;
            self.perform(TX_FAULT);
        }
    }

    // Release the route snapshot and control loan before feeding any
    // bytes. Renew steam mode even if another owner inspects this port.
    #[inline(never)]
    fn inspect(&mut self) -> bool {
        let port = self.endpoint.port();
        let controlled = self
            .endpoint
            .locked(self.transfer, |commands, _| commands.inspect(port));
        let steam = self.perform(STEAM);
        self.endpoint
            .borrow(true, |core, _| {
                control::update_water(Some(core), steam, self.endpoint.now())
            })
            .unwrap_or(false)
            || controlled
    }

    fn drain(&mut self, scratch: &mut Scratch) {
        while !self.perform(STOP) {
            let count = self.endpoint.io(READ, self.transfer);
            if count == 0 {
                break;
            }
            if count < 0 || count as usize > self.transfer.bytes.len() {
                self.perform(READ_ERROR);
                break;
            }
            self.transfer.length = count as u32;
            let intercept = self.inspect();
            let Some(bytes) = self.transfer.bytes.get(..count as usize) else {
                break;
            };
            let ok = if intercept {
                self.input(count as usize, scratch)
            } else {
                let sent = self.endpoint.raw(bytes, self.transfer.time_us);
                self.check_write(sent, count as usize)
            };
            if !ok {
                break;
            }
            // Even a continuously busy RX must give queued commands a turn.
            match self.member(POLL) {
                COMMAND => self.command(scratch),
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

    fn run(&mut self, scratch: &mut Scratch) {
        self.perform(SAMPLE);
        while !self.perform(STOP) {
            match self.member(WAIT) {
                IDLE => {}
                COMMAND => self.command(scratch),
                DATA => self.drain(scratch),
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
            if !self.service(scratch, false) {
                break;
            }
            self.perform(SAMPLE);
        }
        self.perform(SAMPLE);
    }

    // Service never overlaps RX or a pending injection on this worker.
    // Shutdown gives a pinned candidate and its rescan one turn each.
    #[inline(never)]
    fn service(&mut self, scratch: &mut Scratch, closing: bool) -> bool {
        let mut ok = true;
        let turns = if closing { 2 } else { 1 };
        for _ in 0..turns {
            let direction = self.endpoint.port() as u32;
            let Some(due) = self.endpoint.borrow(false, |core, ledger| {
                let event =
                    core.service_direction(direction, self.endpoint.now(), &mut scratch.event);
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
            let sent = self.endpoint.frame(event);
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

    #[inline(always)]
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

    #[inline(never)]
    fn finish(mut self, scratch: &mut Scratch) {
        self.service(scratch, true);
        let port = self.endpoint.port();
        loop {
            let action = self
                .endpoint
                .locked(self.transfer, |commands, _| commands.drain(port));
            match action {
                Drain::Done => break,
                Drain::Wait => {
                    self.perform(PAUSE);
                }
                Drain::Cancel => match self.member(CANCEL) {
                    COMMAND => {
                        self.endpoint.locked(self.transfer, |commands, item| {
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
