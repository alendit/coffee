//! Synchronous loans from the scale manager. Both guards use owner_mux.
//! A borrow cannot leave the closure or survive release of the lock.
use super::{Live, tare::Tare};
use core::ptr::NonNull;

unsafe extern "C" {
    fn coffee_scale_enter(state: &mut u32, pending: &mut bool) -> NonNull<Live>;
    fn coffee_scale_tare_enter(timeout: &mut i32) -> NonNull<Tare>;
    fn coffee_scale_leave();
}

pub(super) fn live<T>(f: impl FnOnce(&mut Live, u32, bool) -> T) -> T {
    let (mut state, mut pending) = (0, false);
    // SAFETY: the adapter returns the initialized static live slot with
    // exclusive access until leave, including against GAP callbacks.
    unsafe {
        let mut slot = coffee_scale_enter(&mut state, &mut pending);
        let value = f(slot.as_mut(), state, pending);
        coffee_scale_leave();
        value
    }
}

pub(super) fn tare<T>(f: impl FnOnce(&mut Tare, i32) -> T) -> T {
    let mut timeout = 0;
    // SAFETY: only Rust writes the initially zeroed, aligned tare slot.
    // UI and radio receipts share this lock with the observing manager.
    unsafe {
        let mut slot = coffee_scale_tare_enter(&mut timeout);
        let value = f(slot.as_mut(), timeout);
        coffee_scale_leave();
        value
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_publish(
    sample: &super::Snapshot,
    out: &mut core::mem::MaybeUninit<super::Snapshot>,
) {
    out.write(super::publication::publish(sample));
}

// Replay detached observations at each receipt boundary on the host.
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_scale_observe_tare(
    sample: &super::Snapshot,
    now_us: u64,
    out: &mut core::mem::MaybeUninit<super::Event>,
) -> bool {
    let Some(event) = super::publication::observe_tare(sample, now_us) else {
        return false;
    };
    out.write(event);
    true
}
