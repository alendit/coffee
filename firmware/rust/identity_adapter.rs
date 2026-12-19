//! The binding and the brew guard use the same data-plane lock.
//! C strings are borrowed for one call. Only fixed-size copies persist.
use crate::{identity::Identity, pump::state::Owner};
use core::{
    cell::UnsafeCell,
    ffi::{CStr, c_char},
};

struct Shared(UnsafeCell<Identity>);
// SAFETY: all mutations require the data-plane lock. Reads occur under
// that lock and cannot escape except as a copy or a loan from Access.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Identity::EMPTY));

#[cfg(any(target_arch = "xtensa", feature = "record-host", feature = "pump-host"))]
pub(crate) fn for_brew(_guard: &crate::pump::state::Access) -> &Identity {
    unsafe { &*STATE.0.get() }
}

#[cfg(any(target_arch = "xtensa", feature = "logs-host"))]
pub(crate) unsafe fn with_locked<T>(read: impl FnOnce(&Identity) -> T) -> T {
    read(unsafe { &*STATE.0.get() })
}

// SAFETY: caller provides either a null pointer or a terminated string
// valid for the duration of this synchronous binding.
unsafe fn bytes<'a>(ptr: *const c_char) -> &'a [u8] {
    if ptr.is_null() {
        &[]
    } else {
        unsafe { CStr::from_ptr(ptr) }.to_bytes()
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_identity_bind_locked(
    pump: Option<&mut Owner>,
    runtime: *const c_char,
    profile: *const c_char,
    firmware: *const c_char,
    transport: *const c_char,
) -> bool {
    // SAFETY: the initialized pump, learning records and identity are
    // disjoint. The caller holds the lock until the entire change returns.
    unsafe {
        let input = [
            bytes(runtime),
            bytes(profile),
            bytes(firmware),
            bytes(transport),
        ];
        crate::storage::with_corrections_locked(|learning| {
            (&mut *STATE.0.get()).bind(pump, learning, input)
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_identity_copy_locked(out: &mut [u8; 65]) {
    *out = unsafe { *(&*STATE.0.get()).runtime() };
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_identity_matches_locked(expected: *const c_char) -> bool {
    unsafe { (&*STATE.0.get()).matches(bytes(expected)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_wake_request_locked(
    expected: *const c_char,
    seconds: u8,
    now: u64,
    started: bool,
) -> bool {
    unsafe {
        (&mut *STATE.0.get()).request(
            bytes(expected),
            seconds,
            now,
            started,
            crate::display::panel_ready(),
        )
    }
}

pub(crate) unsafe fn take_locked() -> Option<u64> {
    unsafe { &mut *STATE.0.get() }.take()
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_wake_take_locked(out: &mut u64) -> bool {
    let wake = unsafe { take_locked() };
    *out = wake.unwrap_or(0);
    wake.is_some()
}
