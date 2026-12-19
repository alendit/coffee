//! A single retry budget covers the whole chunk, including partial writes.
#![forbid(unsafe_code)]

pub(super) const COMPLETE: u32 = 0;
pub(super) const IO_ERROR: u32 = 1;
pub(super) const STALLED: u32 = 2;
pub(super) const CANCELLED: u32 = 3;
pub(super) const INVALID: u32 = 4;
pub(super) const LOCK_TIMEOUT: u32 = 5;
pub(super) const CONTROL_OWNED: u32 = 6;

pub(super) fn write(
    len: usize,
    mut waits: u32,
    mut abort: impl FnMut() -> bool,
    mut writer: impl FnMut(usize, usize) -> i32,
    mut pause: impl FnMut(),
) -> (u32, usize) {
    let mut offset = 0;
    let result = loop {
        if offset == len {
            break COMPLETE;
        }
        if abort() {
            break CANCELLED;
        }
        let remaining = len - offset;
        match writer(offset, remaining) {
            n if n < 0 => break IO_ERROR,
            n if n as usize > remaining => break INVALID,
            0 if waits == 0 => break STALLED,
            0 => {
                waits -= 1;
                pause();
            }
            n => offset += n as usize,
        }
    };
    (result, offset)
}

// The caller records the result before the next writer can enter.
// Failed acquisition has no matching unlock or FIFO operation.
#[inline(always)]
pub(super) fn serialized<T>(
    state: &mut T,
    take: impl FnOnce(&mut T) -> bool,
    locked: impl FnOnce(&mut T) -> u32,
    unlock: impl FnOnce(&T),
) -> Option<u32> {
    if !take(state) {
        return None;
    }
    let code = locked(state);
    unlock(state);
    Some(code)
}
