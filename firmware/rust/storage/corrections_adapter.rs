//! The binding and storage worker share one read/write fence. The
//! _locked bindings are called under the existing data-plane lock.
//! Inputs are detached C records, never Python objects.
use super::corrections::Corrections;
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
use crate::snapshots::StopLearning;
#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
use crate::snapshots::TemperatureLearning;
use crate::snapshots::{Learning, StopStatus};
#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
use core::ffi::CStr;
use core::{cell::UnsafeCell, mem::MaybeUninit};

struct Shared(UnsafeCell<Corrections>);
// SAFETY: every borrow is contained within s_lock. The closures
// make no calls outside Rust and cannot return borrowed state.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Corrections::EMPTY));

unsafe fn held<T>(f: impl FnOnce(&mut Corrections) -> T) -> T {
    f(unsafe { &mut *STATE.0.get() })
}

#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
fn locked<T>(f: impl FnOnce(&mut Corrections) -> T) -> T {
    unsafe extern "C" {
        fn coffee_slot_lock(enter: bool);
    }
    unsafe { coffee_slot_lock(true) }
    let result = unsafe { held(f) };
    unsafe { coffee_slot_lock(false) }
    result
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_learning_identity_locked() {
    unsafe { held(Corrections::invalidate) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_learning_read_locked(out: &mut MaybeUninit<Learning>) {
    unsafe {
        held(|s| {
            out.write(s.thermal);
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_stop_read_locked(out: &mut MaybeUninit<StopStatus>) {
    unsafe {
        held(|s| {
            out.write(s.stop);
        })
    }
}

#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
pub(super) fn resetting() -> bool {
    locked(|s| s.thermal.reset_pending != 0)
}

#[cfg(any(feature = "delivery-host", target_arch = "xtensa"))]
pub(super) fn fit(result: Result<&TemperatureLearning, &CStr>) {
    locked(|s| s.fit(result))
}

#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(super) fn load_stop(result: Result<&StopLearning, &CStr>) {
    locked(|s| s.stop(result.ok(), result.err(), false))
}
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(super) fn load_temperature(result: Result<&TemperatureLearning, &CStr>) {
    locked(|s| s.temperature(result.ok(), result.err(), None, result.is_ok()))
}

#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(super) fn reserve(kind: super::request::Category, id: u32) -> Result<(), &'static CStr> {
    locked(|s| s.reserve(kind, id))
}
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(super) fn unavailable() {
    locked(Corrections::unavailable)
}
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(super) fn stop(state: Option<&StopLearning>, error: Option<&CStr>) {
    locked(|s| s.stop(state, error, true))
}
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
pub(super) fn temperature(id: u32, state: Option<&TemperatureLearning>, error: Option<&CStr>) {
    locked(|s| s.temperature(state, error, Some(id), state.is_some()))
}
