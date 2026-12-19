//! A durable pending generation precedes the first candidate erase.
//! A failed candidate write or selection and a reset while pending all
//! take the same path through durable rollback before restoring good.
#![forbid(unsafe_code)]
use super::{Authority, GOOD, PENDING, READY, ROLLBACK, Slot};

#[repr(i32)]
pub(in crate::ota) enum Outcome {
    Error = -1,
    Reboot = 1,
    Restored = 2,
}

pub(super) trait Storage {
    fn persist(&mut self, next: &Authority) -> bool;
    fn copy(&mut self, slot: u8, image: &Slot) -> bool;
    fn select(&mut self) -> bool;
}

#[inline(never)]
fn commit(s: &mut impl Storage, record: &mut Authority, state: u8) -> bool {
    let mut next = *record;
    if !next.advance(state) || !s.persist(&next) {
        return false;
    }
    *record = next;
    true
}

pub(super) fn restore(s: &mut impl Storage, record: &mut Authority) -> Outcome {
    if !record.valid() {
        return Outcome::Error;
    }
    if record.state == READY {
        if !commit(s, record, PENDING) {
            return Outcome::Error;
        }
        let alternate = record.alternate();
        if s.copy(alternate as u8, &record.slots[alternate]) && s.select() {
            return Outcome::Reboot;
        }
    }
    if record.state == PENDING && !commit(s, record, ROLLBACK) {
        return Outcome::Error;
    }
    if matches!(record.state, GOOD | ROLLBACK)
        && s.copy(record.good, &record.slots[record.good_index()])
        && s.select()
    {
        Outcome::Restored
    } else {
        Outcome::Error
    }
}
