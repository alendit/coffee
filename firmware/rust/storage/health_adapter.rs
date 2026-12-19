//! One shared snapshot under the data-plane lock. No driver operation
//! or notification takes place while the mutable borrow is live.
use super::health::Health;
use crate::snapshots::DataPlaneStatus;
use core::cell::UnsafeCell;
#[cfg(any(target_arch = "xtensa", feature = "update-host"))]
use core::ffi::{CStr, c_char};

struct Shared(UnsafeCell<Health>);
// SAFETY: the boot and status bindings already hold the same lock as
// the worker. No reference into this value escapes the critical section.
unsafe impl Sync for Shared {}
static STATUS: Shared = Shared(UnsafeCell::new(Health::EMPTY));

unsafe extern "C" {
    fn coffee_slot_lock(enter: bool);
    #[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
    #[link_name = "coffee_data_plane_control_owner_wake_ui"]
    pub(super) safe fn wake();
    #[cfg(any(target_arch = "xtensa", feature = "update-host"))]
    #[link_name = "coffee_storage_stack_free"]
    pub(super) safe fn stack_free() -> u32;
    #[cfg(any(target_arch = "xtensa", feature = "update-host"))]
    #[link_name = "coffee_storage_warning"]
    pub(super) safe fn warning(reserve: u32);
    #[cfg(any(target_arch = "xtensa", feature = "update-host"))]
    fn coffee_storage_transition(operation: *const c_char);
}

#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut Health) -> T) -> T {
    unsafe { coffee_slot_lock(true) };
    let value = f(unsafe { &mut *STATUS.0.get() });
    unsafe { coffee_slot_lock(false) };
    value
}

#[cfg_attr(
    not(target_arch = "xtensa"),
    unsafe(export_name = "coffee_storage_snapshot_locked")
)]
pub(super) unsafe extern "C" fn snapshot_locked(out: &mut DataPlaneStatus) {
    // SAFETY: caller holds the lock for the entire snapshot.
    unsafe { &*STATUS.0.get() }.snapshot(out)
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_storage_bind_locked() {
    // SAFETY: boot holds the lock while binding the worker queues.
    unsafe { &mut *STATUS.0.get() }.bind();
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_storage_start_failed(message: *const c_char) {
    // SAFETY: startup owns the terminated stage diagnostic during this call.
    super::health::error(unsafe { CStr::from_ptr(message) });
}

#[cfg(any(target_arch = "xtensa", feature = "update-host"))]
pub(super) fn transition(name: &'static CStr) {
    unsafe { coffee_storage_transition(name.as_ptr()) }
}
