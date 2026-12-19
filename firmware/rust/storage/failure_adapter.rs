//! Only the storage worker publishes these records. The workspace copies
//! the pair under the same lock, independently of routine status reads.
use crate::snapshots::StorageFailures;
use core::{cell::UnsafeCell, mem::MaybeUninit};

unsafe extern "C" {
    fn coffee_slot_lock(enter: bool);
    safe fn coffee_slot_clock() -> u64;
    #[cfg(not(any(target_arch = "xtensa", feature = "history-host")))]
    safe fn coffee_uart_storage_queue_snapshot(depth: &mut u32, high: &mut u32, dropped: &mut u32);
    safe fn coffee_failure_shots(depth: &mut u32, high: &mut u32, dropped: &mut u32);
    safe fn coffee_failure_volume(total: &mut u64, free: &mut u64) -> bool;
}

struct Shared(UnsafeCell<StorageFailures>);
// SAFETY: the data-plane lock excludes every other reader or writer.
// No loans escape the critical section. I/O runs outside it.
unsafe impl Sync for Shared {}
static FIRST: Shared = Shared(UnsafeCell::new(StorageFailures::EMPTY));
#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut StorageFailures) -> T) -> T {
    unsafe { coffee_slot_lock(true) };
    let result = f(unsafe { &mut *FIRST.0.get() });
    unsafe { coffee_slot_lock(false) };
    result
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_storage_failure_diagnostics(
    out: Option<&mut MaybeUninit<StorageFailures>>,
) -> bool {
    let Some(out) = out else {
        return false;
    };
    locked(|first| {
        out.write(*first);
    });
    true
}

#[derive(Default)]
pub(super) struct Queue {
    pub depth: u32,
    pub high: u32,
    pub dropped: u32,
}
#[derive(Default)]
pub(super) struct Context {
    pub occurred: u64,
    pub total: u64,
    pub free: u64,
    pub capture: Queue,
    pub shots: Queue,
    pub valid: bool,
}
const _: () = {
    assert!(size_of::<Context>() <= 56);
    assert!(size_of::<StorageFailures>() <= 256);
};
#[inline(never)]
pub(super) fn sample() -> Context {
    let mut c = Context {
        occurred: coffee_slot_clock(),
        ..Default::default()
    };
    #[cfg(any(target_arch = "xtensa", feature = "history-host"))]
    {
        (c.capture.depth, c.capture.high, c.capture.dropped) =
            crate::transport::capture::history::snapshot();
    }
    #[cfg(not(any(target_arch = "xtensa", feature = "history-host")))]
    coffee_uart_storage_queue_snapshot(
        &mut c.capture.depth,
        &mut c.capture.high,
        &mut c.capture.dropped,
    );
    coffee_failure_shots(&mut c.shots.depth, &mut c.shots.high, &mut c.shots.dropped);
    c.valid = coffee_failure_volume(&mut c.total, &mut c.free);
    c
}

#[cfg(any(
    target_arch = "xtensa",
    feature = "delivery-host",
    all(feature = "logs-host", feature = "sqlite-host")
))]
pub(super) fn vfs_error(out: &mut [u8; 48]) -> bool {
    unsafe extern "C" {
        fn coffee_sqlite_vfs_copy_last_error(destination: *mut u8, capacity: usize) -> i32;
    }
    // SAFETY: the VFS copies at most capacity bytes during this call.
    unsafe { coffee_sqlite_vfs_copy_last_error(out.as_mut_ptr(), out.len()) > 0 }
}

#[cfg(all(
    not(target_arch = "xtensa"),
    feature = "logs-host",
    feature = "sqlite-host"
))]
#[unsafe(no_mangle)]
extern "C" fn coffee_test_storage_failure(owner: super::database::Handle, result: i32) {
    super::failures::database(&super::sqlite_adapter::Store::attach(owner), result)
}
