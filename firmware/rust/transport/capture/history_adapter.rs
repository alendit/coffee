//! PSRAM, NVS and the capture critical section. Nothing in this adapter
//! lends the diagnostic ring to a C caller.
use super::{
    Record,
    history::{self, Error, History, Ring},
};
use core::{cell::UnsafeCell, mem, ptr::NonNull, slice};

pub(super) const MISSING: i32 = 0x1102;
pub(super) const NO_MEM: i32 = 0x101;
pub(super) const INVALID: i32 = 0x102;

unsafe extern "C" {
    fn coffee_history_lock(enter: bool);
    fn coffee_history_allocate(size: usize) -> *mut Ring;
    fn coffee_history_free(ring: NonNull<Ring>);
    safe fn coffee_history_read(enabled: &mut u8) -> i32;
    safe fn coffee_history_write(enabled: u8) -> i32;
}

struct Shared(UnsafeCell<History>);
// SAFETY: every access holds the same capture lock, independent of the
// VM and data-plane locks. No reference survives the closure.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(History::EMPTY));

#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut History) -> T) -> T {
    unsafe { coffee_history_lock(true) };
    let value = f(unsafe { &mut *STATE.0.get() });
    unsafe { coffee_history_lock(false) };
    value
}

pub(super) struct Block(NonNull<Ring>);
impl Drop for Block {
    fn drop(&mut self) {
        unsafe { coffee_history_free(self.0) };
    }
}

impl Block {
    pub(super) fn install(self) -> &'static mut Ring {
        let mut ptr = self.0;
        mem::forget(self);
        // SAFETY: the unique, aligned allocation was zeroed by the port.
        // Every field is an integer. It is retained for the whole boot.
        unsafe { ptr.as_mut() }
    }
}

pub(super) fn allocate() -> Option<Block> {
    NonNull::new(unsafe { coffee_history_allocate(size_of::<Ring>()) }).map(Block)
}

pub(super) fn read() -> Result<u8, i32> {
    let mut value = 0;
    match coffee_history_read(&mut value) {
        0 => Ok(value),
        error => Err(error),
    }
}
pub(super) fn write(enabled: bool) -> Result<(), i32> {
    match coffee_history_write(enabled.into()) {
        0 => Ok(()),
        error => Err(error),
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_uart_capture_cutoff() -> u32 {
    history::cutoff()
}

#[unsafe(no_mangle)]
extern "C" fn coffee_uart_storage_queue_snapshot(
    depth: Option<&mut u32>,
    high: Option<&mut u32>,
    dropped: Option<&mut u32>,
) {
    let (count, peak, lost) = history::snapshot();
    if let Some(depth) = depth {
        *depth = count;
    }
    if let Some(high) = high {
        *high = peak;
    }
    if let Some(dropped) = dropped {
        *dropped = lost;
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_history_restore() {
    history::restore();
}

#[unsafe(no_mangle)]
extern "C" fn coffee_history_settings(error: &mut i32) -> bool {
    history::restore();
    let (enabled, status) = history::settings();
    *error = status;
    enabled
}

#[unsafe(no_mangle)]
extern "C" fn coffee_history_set(enabled: bool, error: &mut i32) -> bool {
    history::restore();
    *error = match history::configure(enabled) {
        Ok(()) => 0,
        Err(Error::Allocation) => return false,
        Err(Error::Persistence(code)) => code,
    };
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_uart_record(
    direction: u32,
    origin: u8,
    bytes: *const u8,
    len: usize,
    enqueued: usize,
    rx_us: u64,
    tx_us: u64,
    wait_us: u64,
    wait_measured: bool,
    enqueue_measured: bool,
    flags: u8,
) {
    // All fields are integers. The driver lends at most one UART chunk.
    let mut record: Record = unsafe { mem::zeroed() };
    if len > record.bytes.len() || enqueued > u16::MAX as usize || bytes.is_null() {
        return;
    }
    record.direction = direction as u8;
    record.origin = origin;
    record.flags = flags;
    record.tx_fifo_enqueued = enqueued as u16;
    record.rx_read_us = rx_us;
    record.tx_fifo_enqueued_us = tx_us;
    record.tx_lock_wait_us = wait_us;
    history::raw(
        &mut record,
        unsafe { slice::from_raw_parts(bytes, len) },
        wait_measured,
        enqueue_measured,
    );
}

#[unsafe(no_mangle)]
extern "C" fn coffee_uart_record_control(
    event: &crate::control::Event,
    enqueued: usize,
    tx_us: u64,
    flags: u8,
) {
    let Ok(enqueued) = u16::try_from(enqueued) else {
        return;
    };
    let mut record: Record = unsafe { mem::zeroed() };
    record.flags = flags;
    record.tx_fifo_enqueued = enqueued;
    record.tx_fifo_enqueued_us = tx_us;
    history::control(&mut record, event);
}
