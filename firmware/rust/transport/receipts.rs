//! Bounded generated-command history. Dequeue and completion can both
//! occur while the producer is outside the lock handing off the command.
#![forbid(unsafe_code)]
use crate::snapshots::CommandReceipt as Receipt;

pub(super) enum Dispatch {
    Unavailable,
    Owned,
    Full,
    Busy(Receipt),
    Send(u32),
}

pub(super) struct Request {
    pub port: u8,
    pub length: u8,
    pub now: u64,
    pub worker: bool,
    pub owned: u8,
    pub cleanup: bool,
    pub limit: u8,
}

const QUEUED: u8 = 1;
const COMPLETED: u8 = 2;
const PARTIAL: u8 = 3;
const FAILED: u8 = 4;
const BUSY: u8 = 1;
const IO: u8 = 7;
const STALLED: u8 = 8;
const CANCELLED: u8 = 9;
const OWNED: u8 = 11;

pub(super) struct Receipts {
    slots: [Receipt; 16],
    sequence: u32,
    submitting: u16,
    cursor: u8,
}

// The UART run may restart while a native or workspace claimant waits.
// Neither a new run nor revocation of the client releases those claims.
pub(super) struct Commands {
    claims: [u8; 2],
    pub(super) receipts: Receipts,
}

impl Commands {
    pub(super) const EMPTY: Self = Self {
        claims: [0; 2],
        receipts: Receipts {
            slots: [Receipt::EMPTY; 16],
            sequence: 0,
            submitting: 0,
            cursor: 0,
        },
    };

    pub(super) fn claim(&mut self, mask: u8, acquire: bool) -> bool {
        let mut next = self.claims;
        for (port, n) in next.iter_mut().enumerate() {
            if mask & (1 << port) != 0 {
                let updated = if acquire {
                    n.checked_add(1)
                } else {
                    n.checked_sub(1)
                };
                let Some(count) = updated else { return false };
                *n = count;
            }
        }
        self.claims = next;
        true
    }

    pub(super) fn begin(&mut self, admission: &mut super::Admission, request: Request) -> Dispatch {
        let Request {
            port,
            length,
            now,
            worker,
            owned,
            cleanup,
            limit,
        } = request;
        let Some(&claims) = self.claims.get(usize::from(port)) else {
            return Dispatch::Unavailable;
        };
        if !worker {
            return Dispatch::Unavailable;
        }
        if claims != 0 || (!cleanup && owned & (1 << port) != 0) {
            return Dispatch::Owned;
        }
        let issued = self.receipts.issue(port, length, now);
        if issued == 0 {
            return Dispatch::Full;
        }
        if admission.reserve(usize::from(port), limit) {
            Dispatch::Send(issued)
        } else {
            let mut receipt = Receipt::EMPTY;
            self.receipts.submitted(issued, false, &mut receipt);
            Dispatch::Busy(receipt)
        }
    }
}

impl super::Admission {
    pub(super) fn reserve(&mut self, port: usize, limit: u8) -> bool {
        if port >= self.pending.len()
            || self.total >= limit
            || self.pending[port] >= limit
            || self.submitters[port] == u8::MAX
            || self.pending[0].checked_add(self.pending[1]) != Some(self.total)
        {
            return false;
        }
        self.total += 1;
        self.pending[port] += 1;
        self.submitters[port] += 1;
        true
    }

    pub(super) fn settled(&self, inflight: u8, mask: u8) -> bool {
        inflight & mask == 0
            && self
                .pending
                .iter()
                .enumerate()
                .all(|(port, &n)| mask & (1 << port) == 0 || n == 0)
    }
}

impl Receipts {
    pub(super) fn clear(&mut self) {
        self.slots.fill(Receipt::EMPTY);
        self.submitting = 0;
        // Never restart the sequence at VM detach. A late receipt from an
        // earlier client must not alias the first command of its successor.
    }

    pub(super) fn issue(&mut self, direction: u8, length: u8, now: u64) -> u32 {
        if direction >= 2 || length == 0 || length > 64 {
            return 0;
        }
        for step in 0..16 {
            let index = (self.cursor.wrapping_add(step) & 15) as usize;
            if self.slots[index].state == QUEUED || self.submitting & (1 << index) != 0 {
                continue;
            }
            // A queued slot can survive wrap. Skip live IDs, including
            // completed ones still visible in the bounded history.
            for _ in 0..=16 {
                self.sequence = self.sequence.wrapping_add(1).max(1);
                if !self.slots.iter().any(|r| r.id == self.sequence) {
                    break;
                }
            }
            self.cursor = (index + 1) as u8;
            self.submitting |= 1 << index;
            self.slots[index] = Receipt {
                id: self.sequence,
                direction,
                requested: length as u16,
                state: QUEUED,
                queued_at_us: now,
                ..Receipt::EMPTY
            };
            return self.sequence;
        }
        0
    }

    pub(super) fn read(&self, id: u32, out: &mut Receipt) {
        *out = self
            .slots
            .iter()
            .find(|r| r.id == id)
            .copied()
            .unwrap_or(Receipt {
                id,
                ..Receipt::EMPTY
            });
    }

    pub(super) fn submitted(&mut self, id: u32, sent: bool, out: &mut Receipt) {
        for (index, r) in self.slots.iter_mut().enumerate() {
            if r.id == id {
                if self.submitting & (1 << index) != 0 && !sent && r.state == QUEUED {
                    r.state = FAILED;
                    r.error = BUSY;
                }
                self.submitting &= !(1 << index);
                *out = *r;
                return;
            }
        }
        *out = Receipt {
            id,
            ..Receipt::EMPTY
        };
    }

    // Only the first terminal result is authoritative. The return value
    // tells the worker whether the underlying transport has faulted.
    pub(super) fn finish(&mut self, id: u32, result: u8, enqueued: u16, at: u64) -> u8 {
        let error = match result {
            0 => 0,
            2 => STALLED,
            3 => CANCELLED,
            5 => BUSY,
            6 => OWNED,
            _ => IO,
        };
        if let Some(r) = self
            .slots
            .iter_mut()
            .find(|r| r.id == id && r.state == QUEUED)
        {
            r.state = if error == 0 {
                COMPLETED
            } else if enqueued != 0 {
                PARTIAL
            } else {
                FAILED
            };
            r.enqueued = enqueued;
            r.error = error;
            if enqueued != 0 && at != 0 && at >= r.queued_at_us {
                r.queue_to_tx_fifo_us = (at - r.queued_at_us).min(u32::MAX as u64) as u32;
                r.queue_to_tx_fifo_valid = 1;
            }
        }
        if matches!(error, STALLED | IO) {
            error
        } else {
            0
        }
    }
}
