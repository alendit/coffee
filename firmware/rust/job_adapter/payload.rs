//! The adapter lends the task's JSON prefix and transfers an owned
//! copy to the directory. All allocation and release happens unlocked.
use super::{Block, Jobs, NonNull, ptr};
use crate::snapshots::JobDelivery;

unsafe extern "C" {
    fn coffee_slot_alloc(length: u32) -> Option<NonNull<u8>>;
    fn coffee_slot_free(block: NonNull<u8>);
    fn coffee_slot_lock(enter: bool);
    safe fn coffee_slot_clock() -> u64;
}

pub(crate) fn now() -> u64 {
    coffee_slot_clock()
}

pub(crate) fn locked<T>(f: impl FnOnce(&mut Jobs) -> T) -> T {
    // SAFETY: this is the same lock as the binding readers. Only
    // synchronous directory operations run within these closures.
    unsafe { coffee_slot_lock(true) }
    let result = unsafe { super::locked(f) };
    unsafe { coffee_slot_lock(false) }
    result
}

pub(crate) fn fail(id: u32, too_large: bool) {
    locked(|jobs| jobs.failed_copy(id, too_large))
}

pub(crate) fn publish(id: u32, receipt: &JobDelivery, block: Block) -> Option<Block> {
    match locked(|jobs| jobs.complete(id, receipt, Some(block))) {
        Ok(retired) | Err(retired) => retired,
    }
}

#[cfg(any(feature = "logs-host", target_arch = "xtensa"))]
pub(crate) unsafe fn initialized(data: NonNull<u8>, len: usize) -> Block {
    Block { data, len }
}

pub(crate) fn allocate(len: usize) -> Option<NonNull<u8>> {
    unsafe { coffee_slot_alloc(u32::try_from(len).ok()?) }
}

pub(crate) fn copy(bytes: &[u8]) -> Option<Block> {
    let len = bytes.len();
    let data = allocate(len)?;
    // SAFETY: the allocator returned a fresh, disjoint allocation of len bytes.
    unsafe { ptr::copy_nonoverlapping(bytes.as_ptr(), data.as_ptr(), len) }
    Some(Block { data, len })
}

pub(crate) fn release(block: Option<Block>) {
    if let Some(block) = block {
        // SAFETY: the caller holds the sole retired or rejected block.
        unsafe { coffee_slot_free(block.data) }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_job_fixture(kind: u8, state: u8) -> u32 {
    let (id, old) = locked(|jobs| jobs.pending(kind, state));
    release(old);
    id
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_json(id: u32, json: *const u8, reply: &JobDelivery, limit: u32) {
    let len = reply.length as usize;
    let input = if json.is_null() || !Jobs::accepts(len, limit as usize) {
        None
    } else {
        // SAFETY: the host fixture lends its initialized response for this copy.
        Some(unsafe { super::slice::from_raw_parts(json, len) })
    };
    crate::jobs::deliver(id, input, *reply);
}

#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(crate) fn begin(kind: u8) -> u32 {
    let (id, old) = locked(|jobs| jobs.pending(kind, 1));
    release(old);
    id
}

#[cfg(any(feature = "logs-host", target_arch = "xtensa"))]
pub(crate) fn error(id: u32, message: &[u8]) {
    locked(|jobs| jobs.failed_query(id, message))
}
