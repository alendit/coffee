//! Panel snapshots and updates share the data-plane lock. No mutable loan escapes.
use super::{
    Input,
    presentation::{self, Metrics},
};
use crate::snapshots::{DataPlaneStatus as Status, DisplayProfile};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Metrics>);
// SAFETY: panel and client access is serialized by the same lock.
unsafe impl Sync for State {}
static STATE: State = State(UnsafeCell::new(Metrics::NEW));

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_profile_locked(out: &mut MaybeUninit<DisplayProfile>, now: u64) {
    // Copy directly into caller storage, without a profile-sized local.
    let p = unsafe { &*STATE.0.get() };
    unsafe {
        out.as_mut_ptr().copy_from_nonoverlapping(&p.profile, 1);
        out.assume_init_mut().at_us = now;
    }
}

pub(crate) unsafe fn panel_status_locked(out: &mut Status) {
    unsafe { &*STATE.0.get() }.snapshot(out);
    unsafe { super::rotation_adapter::status_locked(out) };
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_panel_status(out: &mut Status) {
    unsafe { panel_status_locked(out) };
}

pub(super) unsafe fn invalidate_locked() {
    unsafe { &mut (*STATE.0.get()).ui }.invalidate();
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_test_panel_invalidate() {
    unsafe { invalidate_locked() }
}

unsafe fn sample(ui: &presentation::Ui, input: &mut Input, now: u64) {
    // All three owners use the data-plane lock. Consume a wake exactly
    // once, even when layout acquisition must wait for another cycle.
    let wake = unsafe { crate::identity_adapter::take_locked() };
    let uart = unsafe { crate::inbox_adapter::coffee_uart_activity_locked() };
    ui.inputs(input, now, uart, wake);
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_inputs_locked(input: &mut Input, now: u64) {
    unsafe { sample(&(*STATE.0.get()).ui, input, now) }
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn inputs(input: &mut Input) {
    locked(|state| unsafe { sample(&state.ui, input, clock()) });
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn clock() -> u64 {
    unsafe extern "C" {
        safe fn coffee_slot_clock() -> u64;
    }
    coffee_slot_clock()
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
#[inline(always)]
pub(super) fn locked<T>(f: impl FnOnce(&mut Metrics) -> T) -> T {
    unsafe extern "C" {
        fn coffee_slot_lock(enter: bool);
    }
    // SAFETY: this is the same lock used by the panel and status readers.
    // Only bounded field updates run inside the critical section.
    unsafe { coffee_slot_lock(true) };
    let value = f(unsafe { &mut *STATE.0.get() });
    unsafe { coffee_slot_lock(false) };
    value
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn storage(available: bool) {
    locked(|state| state.ui.storage(available));
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn published(generation: u32, count: u16) {
    let now = clock();
    locked(|state| state.ui.publish(generation, count, now));
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[unsafe(no_mangle)]
#[inline(never)]
pub(crate) extern "C" fn coffee_data_plane_display_ui_error() {
    locked(|state| state.ui.error());
}
