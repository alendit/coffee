//! Synchronous host driver bindings for the transport replay.
use super::{Check, Context, Notify, coffee_validate_egress_bytes, forward::*};

type Write = extern "C" fn(Context, *const u8, usize) -> i32;
type Lock = extern "C" fn(Context, u32) -> bool;
type Finish = extern "C" fn(Context, u32, usize);

#[inline(never)]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_forward_chunk(
    bytes: *const u8,
    len: usize,
    waits: u32,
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
    let (result, offset) = write(
        len,
        waits,
        || abort(ctx),
        |offset, remaining| writer(ctx, bytes.wrapping_add(offset), remaining),
        || pause(ctx),
    );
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
    if writer.is_none() || abort.is_none() || pause.is_none() {
        return INVALID;
    }
    if !coffee_validate_egress_bytes(direction, bytes, len) {
        return INVALID;
    }
    serialized(
        &mut (),
        |_| acquire(ctx, lock_waits),
        |_| {
            // SAFETY: all host callbacks borrow the buffer and context
            // synchronously, including the final capture callback.
            let result = unsafe {
                coffee_forward_chunk(bytes, len, tx_waits, writer, abort, pause, ctx, enqueued)
            };
            let count = if enqueued.is_null() {
                0
            } else {
                unsafe { enqueued.read() }
            };
            done(ctx, result, count);
            result
        },
        |_| unlock(ctx),
    )
    .unwrap_or(LOCK_TIMEOUT)
}
