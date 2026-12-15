//! A single retry budget covers the whole chunk, including partial writes.
use super::{Check, Context, Notify, check, coffee_validate_egress_bytes, notify};

const COMPLETE: u32 = 0;
const IO_ERROR: u32 = 1;
const STALLED: u32 = 2;
const CANCELLED: u32 = 3;
const INVALID: u32 = 4;
const LOCK_TIMEOUT: u32 = 5;

callback!(write, Write, (bytes: *const u8, len: usize) -> i32);
callback!(lock, Lock, (wait: u32) -> bool);
callback!(finish, Finish, (result: u32, count: usize) -> ());

#[inline(never)]
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub unsafe extern "C" fn coffee_forward_chunk(
    bytes: *const u8,
    len: usize,
    mut waits: u32,
    writer: Option<Write>,
    abort: Option<Check>,
    pause: Option<Notify>,
    ctx: Context,
    enqueued: *mut usize,
) -> u32 {
    if !enqueued.is_null() {
        unsafe { enqueued.write(0) };
    }
    let (Some(writer), Some(abort), Some(pause)) = (writer, abort, pause) else {
        return INVALID;
    };
    if len != 0 && bytes.is_null() {
        return INVALID;
    }
    let mut offset = 0;
    let result = loop {
        if offset == len {
            break COMPLETE;
        }
        if check(abort, ctx) {
            break CANCELLED;
        }
        let remaining = len - offset;
        match write(writer, ctx, bytes.wrapping_add(offset), remaining) {
            n if n < 0 => break IO_ERROR,
            n if n as usize > remaining => break INVALID,
            0 if waits == 0 => break STALLED,
            0 => {
                waits -= 1;
                notify(pause, ctx);
            }
            n => offset += n as usize,
        }
    };
    if !enqueued.is_null() {
        unsafe { enqueued.write(offset) };
    }
    result
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_forward_serialized_chunk(
    direction: u32,
    bytes: *const u8,
    len: usize,
    lock_waits: u32,
    tx_waits: u32,
    acquire: Option<Lock>,
    unlock: Option<Notify>,
    writer: Option<Write>,
    abort: Option<Check>,
    pause: Option<Notify>,
    done: Option<Finish>,
    ctx: Context,
    enqueued: *mut usize,
) -> u32 {
    if !enqueued.is_null() {
        unsafe { enqueued.write(0) };
    }
    let (Some(acquire), Some(unlock), Some(done)) = (acquire, unlock, done) else {
        return INVALID;
    };
    if !coffee_validate_egress_bytes(direction, bytes, len)
        || writer.is_none()
        || abort.is_none()
        || pause.is_none()
    {
        return INVALID;
    }
    if !lock(acquire, ctx, lock_waits) {
        return LOCK_TIMEOUT;
    }

    let result =
        unsafe { coffee_forward_chunk(bytes, len, tx_waits, writer, abort, pause, ctx, enqueued) };
    // Finish, including capture and fault handling, belongs to this write.
    // No other writer may enter until that callback has returned.
    let count = if enqueued.is_null() {
        0
    } else {
        unsafe { enqueued.read() }
    };
    finish(done, ctx, result, count);
    notify(unlock, ctx);
    result
}
