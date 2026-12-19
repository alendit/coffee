//! One NVS byte per capture mode. Neither owner calls the driver under
//! its critical section. A missing namespace or key means opt-out.
use core::ffi::{CStr, c_char};

const MISSING: i32 = 0x1102;
const INVALID: i32 = 0x102;
pub(crate) const NO_MEM: i32 = 0x101;

unsafe extern "C" {
    fn coffee_capture_read_pref(space: *const c_char, enabled: &mut u8) -> i32;
    fn coffee_capture_write_pref(space: *const c_char, enabled: u8) -> i32;
}

pub(crate) struct Preference(&'static CStr);

impl Preference {
    pub(crate) const fn new(namespace: &'static CStr) -> Self {
        assert!(namespace.to_bytes_with_nul().len() <= 16);
        Self(namespace)
    }

    pub(crate) fn read(&self) -> Result<bool, i32> {
        let mut value = 0;
        // SAFETY: the name is static, the synchronous read borrows one byte.
        match unsafe { coffee_capture_read_pref(self.0.as_ptr(), &mut value) } {
            MISSING => Ok(false),
            0 => match value {
                0 => Ok(false),
                1 => Ok(true),
                _ => Err(INVALID),
            },
            error => Err(error),
        }
    }

    pub(crate) fn write(&self, enabled: bool) -> Result<(), i32> {
        // SAFETY: the name is a permanent, NUL-terminated string.
        match unsafe { coffee_capture_write_pref(self.0.as_ptr(), enabled.into()) } {
            0 => Ok(()),
            error => Err(error),
        }
    }
}
