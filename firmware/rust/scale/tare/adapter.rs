//! One tare state for both radio command receipts and sample verification.
use super::{Input, MaybeUninit, Tare, View};
use core::cell::UnsafeCell;

struct Slot(UnsafeCell<Tare>);
// SAFETY: owner_mux serializes the manager, UI and callback paths.
// No pointer to a pending command is ever returned to the driver.
unsafe impl Sync for Slot {}
static STATE: Slot = Slot(UnsafeCell::new(Tare::IDLE));

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(in crate::scale) unsafe fn locked<T>(f: impl FnOnce(&mut Tare) -> T) -> T {
    // SAFETY: caller holds owner_mux for the synchronous command receipt.
    f(unsafe { &mut *STATE.0.get() })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_tare_step(
    op: u8,
    input: Option<&Input>,
    out: Option<&mut MaybeUninit<View>>,
) -> bool {
    // SAFETY: callers already hold owner_mux across queue admission or
    // a single receipt. step performs no driver operations or callbacks.
    super::step(unsafe { &mut *STATE.0.get() }, op, input, out)
}

#[cfg(any(target_arch = "xtensa", feature = "scale-host"))]
pub(in crate::scale) fn observe<T>(f: impl FnOnce(&mut Tare, i32) -> T) -> T {
    unsafe extern "C" {
        fn coffee_scale_tare_enter() -> i32;
        fn coffee_scale_leave();
    }
    // SAFETY: no borrow escapes this critical section. The caller only
    // advances verification and copies the detached view while locked.
    unsafe {
        let timeout = coffee_scale_tare_enter();
        let value = f(&mut *STATE.0.get(), timeout);
        coffee_scale_leave();
        value
    }
}
