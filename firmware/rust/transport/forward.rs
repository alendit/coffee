//! A single retry budget covers the whole chunk, including partial writes.
#[cfg(not(target_arch = "xtensa"))]
use super::{Check, Notify};
use super::{Context, coffee_validate_egress_bytes};

pub(super) const COMPLETE: u32 = 0;
pub(super) const IO_ERROR: u32 = 1;
pub(super) const STALLED: u32 = 2;
pub(super) const CANCELLED: u32 = 3;
const INVALID: u32 = 4;
pub(super) const LOCK_TIMEOUT: u32 = 5;
pub(super) const CONTROL_OWNED: u32 = 6;

// These are fixed synchronous operations in the IDF image. Only the host
// harness can substitute an I/O implementation to inject failures.
#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_uart_lock_target_port(ctx: Context, waits: u32) -> bool;
    fn coffee_uart_unlock_target_port(ctx: Context);
    fn coffee_uart_abort_tx_on_fault(ctx: Context) -> bool;
    fn coffee_uart_write_fifo_some(ctx: Context, bytes: *const u8, len: usize) -> i32;
    fn coffee_uart_pause_one_tick(ctx: Context);
    fn coffee_uart_finish_target_write(ctx: Context, result: u32, count: usize);
}

#[cfg(not(target_arch = "xtensa"))]
type Write = extern "C" fn(Context, *const u8, usize) -> i32;
#[cfg(not(target_arch = "xtensa"))]
type Lock = extern "C" fn(Context, u32) -> bool;
#[cfg(not(target_arch = "xtensa"))]
type Finish = extern "C" fn(Context, u32, usize);

#[inline(never)]
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub unsafe extern "C" fn coffee_forward_chunk(
    bytes: *const u8,
    len: usize,
    mut waits: u32,
    #[cfg(not(target_arch = "xtensa"))] writer: Option<Write>,
    #[cfg(not(target_arch = "xtensa"))] abort: Option<Check>,
    #[cfg(not(target_arch = "xtensa"))] pause: Option<Notify>,
    ctx: Context,
    enqueued: *mut usize,
) -> u32 {
    if !enqueued.is_null() {
        unsafe { enqueued.write(0) };
    }
    #[cfg(not(target_arch = "xtensa"))]
    let (Some(writer), Some(abort), Some(pause)) = (writer, abort, pause) else {
        return INVALID;
    };
    #[cfg(target_arch = "xtensa")]
    let (writer, abort, pause) = (
        |ctx, ptr, len| unsafe { coffee_uart_write_fifo_some(ctx, ptr, len) },
        |ctx| unsafe { coffee_uart_abort_tx_on_fault(ctx) },
        |ctx| unsafe { coffee_uart_pause_one_tick(ctx) },
    );
    if len != 0 && bytes.is_null() {
        return INVALID;
    }
    let mut offset = 0;
    let result = loop {
        if offset == len {
            break COMPLETE;
        }
        if abort(ctx) {
            break CANCELLED;
        }
        let remaining = len - offset;
        match writer(ctx, bytes.wrapping_add(offset), remaining) {
            n if n < 0 => break IO_ERROR,
            n if n as usize > remaining => break INVALID,
            0 if waits == 0 => break STALLED,
            0 => {
                waits -= 1;
                pause(ctx);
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
    #[cfg(not(target_arch = "xtensa"))] acquire: Option<Lock>,
    #[cfg(not(target_arch = "xtensa"))] unlock: Option<Notify>,
    #[cfg(not(target_arch = "xtensa"))] writer: Option<Write>,
    #[cfg(not(target_arch = "xtensa"))] abort: Option<Check>,
    #[cfg(not(target_arch = "xtensa"))] pause: Option<Notify>,
    #[cfg(not(target_arch = "xtensa"))] done: Option<Finish>,
    ctx: Context,
    enqueued: *mut usize,
) -> u32 {
    if !enqueued.is_null() {
        unsafe { enqueued.write(0) };
    }
    #[cfg(not(target_arch = "xtensa"))]
    let (Some(acquire), Some(unlock), Some(done)) = (acquire, unlock, done) else {
        return INVALID;
    };
    #[cfg(not(target_arch = "xtensa"))]
    if writer.is_none() || abort.is_none() || pause.is_none() {
        return INVALID;
    }
    #[cfg(target_arch = "xtensa")]
    let (acquire, unlock, done) = (
        |ctx, waits| unsafe { coffee_uart_lock_target_port(ctx, waits) },
        |ctx| unsafe { coffee_uart_unlock_target_port(ctx) },
        |ctx, result, count| unsafe { coffee_uart_finish_target_write(ctx, result, count) },
    );
    if !coffee_validate_egress_bytes(direction, bytes, len) {
        return INVALID;
    }
    if !acquire(ctx, lock_waits) {
        return LOCK_TIMEOUT;
    }

    // The adapter lent us the context and the bytes until this call returns.
    let result = unsafe {
        coffee_forward_chunk(
            bytes,
            len,
            tx_waits,
            #[cfg(not(target_arch = "xtensa"))]
            writer,
            #[cfg(not(target_arch = "xtensa"))]
            abort,
            #[cfg(not(target_arch = "xtensa"))]
            pause,
            ctx,
            enqueued,
        )
    };
    // Finish, including capture and fault handling, belongs to this write.
    // No other writer may enter until that operation has returned.
    let count = if enqueued.is_null() {
        0
    } else {
        unsafe { enqueued.read() }
    };
    done(ctx, result, count);
    unlock(ctx);
    result
}
