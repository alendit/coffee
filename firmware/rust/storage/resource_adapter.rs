//! The queue moves PSRAM allocations, never a borrowed VM string. The
//! worker is the sole file client. All FILE pointers close on every exit.
use super::resources::{self, Pool, ROW_BYTES};
use crate::snapshots::DataPlaneStatus;
use core::{cell::UnsafeCell, ptr::NonNull, slice};

unsafe extern "C" {
    fn coffee_slot_alloc(len: u32) -> Option<NonNull<u8>>;
    fn coffee_slot_free(block: NonNull<u8>);
    fn coffee_slot_lock(enter: bool);
}

struct Shared(UnsafeCell<Pool>);
// SAFETY: all access is under the data-plane lock. No reference into
// the pool survives unlocking. Row contents belong to their holder.
unsafe impl Sync for Shared {}
static SHARED: Shared = Shared(UnsafeCell::new(Pool::EMPTY));

#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut Pool) -> T) -> T {
    unsafe {
        coffee_slot_lock(true);
        let value = f(&mut *SHARED.0.get());
        coffee_slot_lock(false);
        value
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_resource_snapshot_locked(out: &mut DataPlaneStatus) {
    // The status binding already holds s_lock and initialized its output.
    unsafe { &*SHARED.0.get() }.snapshot(out);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_resource_submit(data: *const u8, length: usize) -> u8 {
    if data.is_null() || length > isize::MAX as usize {
        return 2;
    }
    // The binding holds the VM object for the duration of this call.
    let bytes = unsafe { slice::from_raw_parts(data, length) };
    resources::submit(bytes)
}

pub(super) struct Row {
    block: NonNull<u8>,
    len: usize,
}
impl Row {
    pub(super) fn allocate() -> Option<Self> {
        unsafe { coffee_slot_alloc(ROW_BYTES as u32) }.map(|block| Self { block, len: 0 })
    }
    pub(super) fn free(self) {
        unsafe { coffee_slot_free(self.block) }
    }
    pub(super) fn copy(&mut self, data: &[u8]) {
        let n = data.len().min(ROW_BYTES);
        // Only a checked-out row can be written. Its initialized prefix
        // is the only memory a downstream consumer is allowed to see.
        unsafe {
            self.block
                .as_ptr()
                .copy_from_nonoverlapping(data.as_ptr(), n)
        };
        self.len = n;
    }
    pub(super) fn bytes(&self) -> &[u8] {
        unsafe { slice::from_raw_parts(self.block.as_ptr(), self.len) }
    }
}
