//! One detached event per direction. A pending injection reuses its
//! triggering frame's scratch only after completion has been published.
#![forbid(unsafe_code)]
use super::*;

const RULE_PROCESSED: u8 = 0x04;

impl Lease<'_> {
    #[inline(never)]
    pub(super) fn input(&mut self, length: usize, scratch: &mut Scratch) -> bool {
        let direction = self.endpoint.port() as u32;
        let time_us = self.transfer.time_us;
        let Scratch { event: slot, raw } = scratch;
        let mut used = 0;
        for offset in 0..length {
            let Some(&byte) = self.transfer.bytes.get(offset) else {
                return false;
            };
            loop {
                let Some((consumed, event)) = self.endpoint.borrow(false, |core, ledger| {
                    let (consumed, mut output) = core.receive(direction, byte, time_us, slot);
                    if let Some(frame) = output.as_mut().filter(|e| e.control_action) {
                        frame.rule_processed_us = self.endpoint.now();
                        frame.timing_flags |= RULE_PROCESSED;
                    }
                    control::sync_receipt(core, ledger, direction);
                    (consumed, output)
                }) else {
                    return false;
                };
                if let Some(event) = event {
                    if event.control_action {
                        if !self.flush_raw(raw, &mut used, time_us) || !self.controlled(event) {
                            return false;
                        }
                        let boundary = event.frame_id;
                        if boundary != 0 && !self.inject(boundary, slot) {
                            return false;
                        }
                    } else {
                        let Some(bytes) = event.output.get(..usize::from(event.output_length))
                        else {
                            return false;
                        };
                        for &b in bytes {
                            let Some(next) = raw.get_mut(used) else {
                                return false;
                            };
                            *next = b;
                            used += 1;
                            if used == raw.len() && !self.flush_raw(raw, &mut used, time_us) {
                                return false;
                            }
                        }
                    }
                }
                self.perform(REFRESH);
                // A service event or rescan does not consume this byte.
                if consumed {
                    break;
                }
            }
        }
        self.flush_raw(raw, &mut used, time_us)
    }

    fn flush_raw(&mut self, raw: &[u8], used: &mut usize, time_us: u64) -> bool {
        let n = core::mem::take(used);
        n == 0
            || raw
                .get(..n)
                .is_some_and(|data| self.write_raw(data, time_us))
    }

    #[inline(never)]
    fn controlled(&mut self, event: &mut control::Event) -> bool {
        let generation = event.steam_water_generation;
        if generation != 0 && !self.perform(STEAM) {
            self.endpoint.borrow(true, |core, _| {
                if core.steam_water.generation == generation {
                    control::update_water(Some(core), false, self.endpoint.now());
                }
            });
        }
        let Some(authorized) = self.endpoint.borrow(false, |core, _| {
            control::authorize(Some(core), Some(event), self.endpoint.now())
        }) else {
            return false;
        };
        if event.dropped {
            if !authorized {
                return false;
            }
            self.endpoint.send(DROPPED, event);
            self.complete(event);
            return true;
        }

        // Revocation can restore an unchanged stock frame. The final TX
        // lock checks authority again before touching the FIFO.
        let sent = self.endpoint.send(FRAME, event);
        event.tx_succeeded = sent.0 == forward::COMPLETE;
        if event.preinfusion_stop && !matches!(sent.0, forward::COMPLETE | forward::CANCELLED) {
            self.endpoint.send(STOP_FAILED, event);
        }
        self.complete(event);
        self.check_write(sent, usize::from(event.output_length))
    }

    // Only completed boundaries can inject. Borrowing and finishing
    // the queued command never overlap the call to Core::feed.
    #[inline(never)]
    fn inject(&mut self, boundary: u32, slot: &mut MaybeUninit<control::Event>) -> bool {
        let direction = self.endpoint.port() as u32;
        let Some(queued) = self.endpoint.borrow(false, |core, ledger| {
            let event = core.take_injection(direction, boundary, self.endpoint.now(), slot)?;
            control::sync_receipt(core, ledger, direction);
            let authorized = control::authorize(Some(core), Some(event), self.endpoint.now());
            Some((event, authorized))
        }) else {
            return false;
        };
        let Some((event, authorized)) = queued else {
            return true;
        };
        let sent = if authorized {
            self.endpoint.send(FRAME, event)
        } else {
            (forward::CANCELLED, 0)
        };
        self.endpoint.borrow(false, |core, ledger| {
            control::finish_injection(
                Some(core),
                direction,
                event.request_id,
                sent.1,
                sent.0 == forward::COMPLETE,
                sent.0 == forward::CANCELLED,
            );
            control::sync_receipt(core, ledger, direction);
        });
        sent.0 == forward::CANCELLED || self.check_write(sent, usize::from(event.output_length))
    }
}
