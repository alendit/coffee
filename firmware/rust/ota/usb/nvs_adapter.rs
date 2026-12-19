//! A namespace closes on every return. Only byte records with checked
//! layout can be lent to the synchronous blob operations.
use super::Authority;
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
use crate::snapshots::RecoveryProfile;
use core::ffi::{CStr, c_char, c_void};

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Error {
    Missing,
    WrongType,
    Io,
}
fn mapped(code: i32) -> Result<(), Error> {
    match code {
        0 => Ok(()),
        1 => Err(Error::Missing),
        -2 => Err(Error::WrongType),
        _ => Err(Error::Io),
    }
}
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
const _: () = {
    assert!(size_of::<Authority>() == 292 && align_of::<Authority>() == 1);
    // V1 has an explicit, initialized 4-byte alignment field.
    assert!(size_of::<RecoveryProfile>() == 80);
    assert!(core::mem::offset_of!(RecoveryProfile, copy_total_us) == 32);
};

unsafe extern "C" {
    fn coffee_kv_open(name: *const c_char, write: bool, handle: &mut u32) -> i32;
    #[cfg(any(
        feature = "watch-host",
        feature = "boot-host",
        feature = "update-host",
        target_arch = "xtensa"
    ))]
    fn coffee_kv_blob(handle: u32, key: *const c_char, out: *mut c_void, len: &mut usize) -> i32;
    fn nvs_close(handle: u32);
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    fn nvs_get_u64(handle: u32, key: *const c_char, out: &mut u64) -> i32;
    #[cfg(any(
        feature = "recovery-host",
        feature = "update-host",
        target_arch = "xtensa"
    ))]
    fn nvs_set_blob(handle: u32, key: *const c_char, bytes: *const c_void, len: usize) -> i32;
    #[cfg(any(
        feature = "recovery-host",
        feature = "update-host",
        target_arch = "xtensa"
    ))]
    fn nvs_set_u64(handle: u32, key: *const c_char, value: u64) -> i32;
    #[cfg(any(
        feature = "recovery-host",
        feature = "update-host",
        target_arch = "xtensa"
    ))]
    fn nvs_commit(handle: u32) -> i32;
}
pub(super) struct Namespace<const WRITE: bool>(u32);
impl<const WRITE: bool> Namespace<WRITE> {
    pub(super) fn open(name: &CStr) -> Result<Self, Error> {
        let mut handle = 0;
        mapped(unsafe { coffee_kv_open(name.as_ptr(), WRITE, &mut handle) })?;
        Ok(Self(handle))
    }
}
impl<const WRITE: bool> Drop for Namespace<WRITE> {
    fn drop(&mut self) {
        unsafe {
            nvs_close(self.0);
        }
    }
}

#[cfg(any(
    feature = "watch-host",
    feature = "boot-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
impl Namespace<false> {
    pub(super) fn size(&self, key: &CStr) -> Result<usize, Error> {
        let mut length = 0;
        mapped(unsafe {
            coffee_kv_blob(self.0, key.as_ptr(), core::ptr::null_mut(), &mut length)
        })?;
        Ok(length)
    }
    pub(super) fn authority(&self, key: &CStr, out: &mut Authority) -> Result<usize, Error> {
        let mut n = size_of::<Authority>();
        mapped(unsafe {
            coffee_kv_blob(
                self.0,
                key.as_ptr(),
                core::ptr::from_mut(out).cast(),
                &mut n,
            )
        })?;
        Ok(n)
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn counter(&self, key: &CStr) -> Option<u64> {
        let mut value = 0;
        (unsafe { nvs_get_u64(self.0, key.as_ptr(), &mut value) } == 0).then_some(value)
    }
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    pub(super) fn profile(&self, key: &CStr, out: &mut RecoveryProfile) -> Option<usize> {
        let mut n = size_of::<RecoveryProfile>();
        (unsafe {
            coffee_kv_blob(
                self.0,
                key.as_ptr(),
                core::ptr::from_mut(out).cast(),
                &mut n,
            )
        } == 0)
            .then_some(n)
    }
}
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
impl Namespace<true> {
    pub(super) fn authority(&mut self, key: &CStr, record: &Authority) -> bool {
        unsafe {
            nvs_set_blob(
                self.0,
                key.as_ptr(),
                core::ptr::from_ref(record).cast(),
                size_of::<Authority>(),
            ) == 0
        }
    }
    #[cfg(any(feature = "recovery-host", target_arch = "xtensa"))]
    pub(super) fn profile(&mut self, key: &CStr, profile: &RecoveryProfile) -> bool {
        unsafe {
            nvs_set_blob(
                self.0,
                key.as_ptr(),
                core::ptr::from_ref(profile).cast(),
                size_of::<RecoveryProfile>(),
            ) == 0
        }
    }
    pub(super) fn counter(&mut self, key: &CStr, value: u64) -> bool {
        unsafe { nvs_set_u64(self.0, key.as_ptr(), value) == 0 }
    }
    pub(super) fn commit(self) -> bool {
        unsafe { nvs_commit(self.0) == 0 }
    }
}
