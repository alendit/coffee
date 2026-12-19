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
unsafe extern "C" fn coffee_panel_finish_locked(
    s: &mut Status,
    rendered: u64,
    now: u64,
    stale: bool,
) -> bool {
    unsafe { &mut *STATE.0.get() }.finish(s, rendered, now, stale)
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
extern "C" fn coffee_panel_plan_locked(s: &mut Status, reason: Reason, manual: bool) {
    presentation::plan(s, reason, manual);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_panel_sleep_locked(s: &mut Status, input: &Input, now: u64) {
    presentation::sleep(s, input, now);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_panel_wake_locked(s: &mut Status, now: u64) {
    presentation::wake(s, now);
}
