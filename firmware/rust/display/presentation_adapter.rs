//! Called only under the data-plane lock. No mutable loan escapes the call.
use super::{
    Input, Reason,
    presentation::{self, Metrics},
};
use crate::snapshots::{DataPlaneStatus as Status, DisplayProfile};
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct State(UnsafeCell<Metrics>);
// SAFETY: panel and client access is serialized by the same lock.
unsafe impl Sync for State {}
static STATE: State = State(UnsafeCell::new(Metrics::NEW));

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_cycle_locked(now: u64) {
    unsafe { &mut *STATE.0.get() }.begin(now);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_finish_locked(rendered: u64, now: u64) -> bool {
    unsafe { &mut *STATE.0.get() }.finish(rendered, now)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_profile_locked(out: &mut MaybeUninit<DisplayProfile>, now: u64) {
    // Copy directly into caller storage, without a profile-sized local.
    let p = unsafe { &*STATE.0.get() };
    unsafe {
        out.as_mut_ptr().copy_from_nonoverlapping(&p.profile, 1);
        out.assume_init_mut().at_us = now;
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_plan_locked(reason: Reason, manual: bool) {
    presentation::plan(unsafe { &mut (*STATE.0.get()).counters }, reason, manual);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_sleep_locked(input: &Input, now: u64) {
    presentation::sleep(unsafe { &mut (*STATE.0.get()).counters }, input, now);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_wake_locked(now: u64) {
    presentation::wake(unsafe { &mut (*STATE.0.get()).counters }, now);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_skip_locked(asleep: bool) {
    unsafe { &mut *STATE.0.get() }.counters.skip(asleep);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_canvas_error_locked() {
    unsafe { &mut *STATE.0.get() }.counters.canvas_error();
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

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_inputs_locked(input: &mut Input, now: u64) {
    // All three owners use the data-plane lock. Consume a wake exactly
    // once, even when layout acquisition must wait for another cycle.
    let wake = unsafe { crate::identity_adapter::take_locked() };
    let uart = unsafe { crate::inbox_adapter::coffee_uart_activity_locked() };
    unsafe { &(*STATE.0.get()).ui }.inputs(input, now, uart, wake);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_panel_stale_locked() -> bool {
    super::coffee_display_ui_stale(unsafe { (*STATE.0.get()).ui.available })
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
fn with_ui(f: impl FnOnce(&mut presentation::Ui)) {
    unsafe extern "C" {
        fn coffee_slot_lock(enter: bool);
    }
    // SAFETY: this is the same lock used by the panel and status readers.
    // Only bounded field updates run inside the critical section.
    unsafe {
        coffee_slot_lock(true);
        f(&mut (*STATE.0.get()).ui);
        coffee_slot_lock(false);
    }
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn storage(available: bool) {
    with_ui(|ui| ui.storage(available));
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) fn published(generation: u32, count: u16) {
    unsafe extern "C" {
        safe fn coffee_slot_clock() -> u64;
    }
    let now = coffee_slot_clock();
    with_ui(|ui| ui.publish(generation, count, now));
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[unsafe(no_mangle)]
#[inline(never)]
pub(crate) extern "C" fn coffee_data_plane_display_ui_error() {
    with_ui(presentation::Ui::error);
}
