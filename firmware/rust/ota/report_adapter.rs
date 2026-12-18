//! NVS receives borrowed strings only until the synchronous commit returns.
use core::ffi::{CStr, c_char};

unsafe extern "C" {
    fn coffee_recover_phase(phase: *const c_char) -> u32;
    fn coffee_boot_save(handle: u32, phase: *const c_char, message: *const c_char);
    fn coffee_boot_warning(phase: *const c_char, reserve: u32);
}
pub(super) fn trace(phase: &CStr) -> u32 {
    unsafe { coffee_recover_phase(phase.as_ptr()) }
}
pub(super) fn save(handle: u32, phase: &CStr, message: &CStr) {
    unsafe { coffee_boot_save(handle, phase.as_ptr(), message.as_ptr()) }
}
pub(super) fn warning(phase: &CStr, reserve: u32) {
    unsafe { coffee_boot_warning(phase.as_ptr(), reserve) }
}
#[cfg(any(feature = "boot-host", target_arch = "xtensa"))]
mod boot {
    use super::*;
    unsafe extern "C" {
        fn coffee_boot_startup(handle: &mut u32) -> bool;
        fn coffee_boot_failure(phase: *const c_char, message: *const c_char);
    }
    pub(in crate::ota) fn terminated(message: &mut [u8; 64]) -> &CStr {
        message[63] = 0;
        // A terminator is present in-bounds and the borrow excludes mutation.
        unsafe { CStr::from_ptr(message.as_ptr().cast()) }
    }
    pub(in crate::ota) fn open() -> Option<u32> {
        let mut handle = 0;
        unsafe { coffee_boot_startup(&mut handle) }.then_some(handle)
    }
    pub(in crate::ota) fn error(phase: &CStr, why: &CStr) {
        unsafe { coffee_boot_failure(phase.as_ptr(), why.as_ptr()) }
    }
}
#[cfg(any(feature = "boot-host", target_arch = "xtensa"))]
pub(super) use boot::*;
