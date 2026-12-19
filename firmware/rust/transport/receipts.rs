//! Bounded generated-command history. Dequeue and completion can both
//! occur while the producer is outside the lock handing off the command.
#![forbid(unsafe_code)]
use super::forward;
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
    pub cleanup: bool,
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

pub(super) fn tx_fault(result: u32) -> u8 {
    if matches!(result, forward::STALLED | forward::LOCK_TIMEOUT) {
        STALLED
    } else {
        IO
    }
}

// Claims belong to callers, not the current run. Each direction has one
// worker and one active ticket. A sender may still be returning from
// xQueueSend when the worker or the next client arrives.
pub(crate) struct Commands {
    owned: u8,
    inspected: u8,
    claims: [u8; 2],
    pending: [u8; 2],
    active: [u32; 2],
    submitting: [u16; 2],
    slots: [Receipt; 16],
    sequence: u32,
    cursor: u8,
}

pub(super) enum Drain {
    Wait,
    Cancel,
    Done,
}

impl Commands {
    pub(super) const EMPTY: Self = Self {
        owned: 0,
        inspected: 0,
        claims: [0; 2],
        pending: [0; 2],
        active: [0; 2],
        submitting: [0; 2],
        slots: [Receipt::EMPTY; 16],
        sequence: 0,
        cursor: 0,
    };

    // Refresh both directions together before releasing control. A VM
    // detach may leave an incomplete frame pinned to its original owner.
    pub(super) fn publish(&mut self, routes: (u8, u8)) {
        (self.owned, self.inspected) = routes;
    }

    pub(super) fn owned(&self) -> u8 {
        self.owned
    }

    pub(super) fn inspect(&self, port: usize) -> bool {
        self.inspected & (1 << port) != 0
    }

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

    pub(super) fn begin(&mut self, request: Request) -> Dispatch {
        let Request {
            port,
            length,
            now,
            worker,
            cleanup,
        } = request;
        let Some(&claims) = self.claims.get(usize::from(port)) else {
            return Dispatch::Unavailable;
        };
        if !worker {
            return Dispatch::Unavailable;
        }
        if claims != 0 || (!cleanup && self.owned & (1 << port) != 0) {
            return Dispatch::Owned;
        }
        let Some(index) = self.issue(port, length, now) else {
            return Dispatch::Full;
        };
        let queue = usize::from(port);
        if self.pending[0] + self.pending[1] >= super::command::LIMIT {
            let r = &mut self.slots[index];
            r.state = FAILED;
            r.error = BUSY;
            return Dispatch::Busy(*r);
        }
        self.pending[queue] += 1;
        self.submitting[queue] |= 1 << index;
        Dispatch::Send(self.slots[index].id)
    }

    pub(super) fn pending(&self, port: usize) -> u8 {
        self.pending.get(port).copied().unwrap_or(0)
    }

    pub(super) fn drain(&self, port: usize) -> Drain {
        if port >= 2 || self.submitting[port] != 0 || self.active[port] != 0 {
            Drain::Wait
        } else if self.pending[port] != 0 {
            Drain::Cancel
        } else {
            Drain::Done
        }
    }

    pub(super) fn settled(&self, mask: u8) -> bool {
        (0..2).all(|p| mask & (1 << p) == 0 || (self.pending[p] == 0 && self.active[p] == 0))
    }

    #[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
    pub(crate) fn detach(&mut self) -> bool {
        if !self.settled(3) {
            return false;
        }
        // Detach follows settlement. Retain the identity of a producer
        // returning after its terminal receipt so it can release its slot.
        let protected = self.submitting[0] | self.submitting[1];
        for (index, r) in self.slots.iter_mut().enumerate() {
            let id = if protected & (1 << index) != 0 {
                r.id
            } else {
                0
            };
            *r = Receipt {
                id,
                ..Receipt::EMPTY
            };
        }
        // Never restart the sequence at detach.
        true
    }

    fn issue(&mut self, direction: u8, length: u8, now: u64) -> Option<usize> {
        if !(1..=64).contains(&length) {
            return None;
        }
        for step in 0..16 {
            let index = (self.cursor.wrapping_add(step) & 15) as usize;
            if self.slots[index].state == QUEUED
                || (self.submitting[0] | self.submitting[1]) & (1 << index) != 0
            {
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
            self.slots[index] = Receipt {
                id: self.sequence,
                direction,
                requested: length as u16,
                state: QUEUED,
                queued_at_us: now,
                ..Receipt::EMPTY
            };
            return Some(index);
        }
        None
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
            if r.id != id {
                continue;
            }
            for port in 0..2 {
                let bit = 1 << index;
                if self.submitting[port] & bit == 0 {
                    continue;
                }
                self.submitting[port] &= !bit;
                if !sent && r.state == QUEUED && self.active[port] != id {
                    self.pending[port] -= 1;
                    r.state = FAILED;
                    r.error = BUSY;
                }
                break;
            }
            *out = *r;
            return;
        }
        *out = Receipt {
            id,
            ..Receipt::EMPTY
        };
    }

    // One lock covers removal and acquisition. No claimant can see an
    // empty queue between a dequeue and its first write to the FIFO.
    pub(super) fn take(&mut self, port: usize, id: u32) -> bool {
        if port >= 2
            || id == 0
            || self.active[port] != 0
            || self.pending[port] == 0
            || !self
                .slots
                .iter()
                .any(|r| r.id == id && r.state == QUEUED && usize::from(r.direction) == port)
        {
            return false;
        }
        self.pending[port] -= 1;
        self.active[port] = id;
        true
    }

    pub(super) fn cancel(&mut self, port: usize, id: u32) {
        if self.take(port, id) {
            self.finish(port, id, forward::CANCELLED, 0, 0);
        }
    }

    // A duplicate or delayed result cannot retire the next worker ticket.
    pub(super) fn finish(
        &mut self,
        port: usize,
        id: u32,
        result: u32,
        enqueued: u16,
        at: u64,
    ) -> u8 {
        if id == 0 || self.active.get(port) != Some(&id) {
            return 0;
        }
        self.active[port] = 0;
        let error = match result {
            forward::COMPLETE => 0,
            forward::STALLED => STALLED,
            forward::CANCELLED => CANCELLED,
            forward::LOCK_TIMEOUT => BUSY,
            forward::CONTROL_OWNED => OWNED,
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
