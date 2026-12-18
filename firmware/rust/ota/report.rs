//! One diagnostic session across startup, mount and the selected recovery
//! path. Preserve the last phase on failure, even if NVS is unavailable.
#![forbid(unsafe_code)]
use super::report_adapter as io;
use core::ffi::CStr;

const STACK_RESERVE: u32 = 2048;
pub(super) struct Report {
    handle: Option<u32>,
    current: &'static CStr,
    warned: bool,
}
impl Report {
    pub(super) const fn new(handle: Option<u32>) -> Self {
        Self {
            handle,
            current: c"startup",
            warned: false,
        }
    }
    fn save(&self, message: &CStr) {
        if let Some(handle) = self.handle {
            io::save(handle, self.current, message);
        }
    }
    #[inline(never)]
    pub(super) fn phase(&mut self, phase: &'static CStr) {
        self.current = phase;
        self.save(c"");
        let remaining = io::trace(phase);
        if remaining < STACK_RESERVE && !self.warned {
            self.warned = true;
            io::warning(phase, STACK_RESERVE);
        }
    }
}

#[cfg(any(feature = "boot-host", target_arch = "xtensa"))]
impl Report {
    pub(super) fn startup(&mut self) {
        self.handle = io::open();
        self.warned = false;
        self.current = c"startup";
        self.save(c"");
        self.current = c"usb-console-init";
    }
    pub(super) fn failure(&self, why: &CStr) {
        self.save(why);
        io::error(self.current, why);
    }
    #[inline(never)]
    pub(super) fn transaction(&self, code: i32, detail: Option<&'static CStr>) {
        let mut message = [0u8; 64];
        let mut digits = [b'0'; 10];
        let mut value = code as u32;
        for digit in digits.iter_mut().rev() {
            *digit += (value % 10) as u8;
            value /= 10;
        }
        let number = digits[..9]
            .iter()
            .skip_while(|d| **d == b'0')
            .chain(&digits[9..]);
        let suffix: &[u8] = if detail.is_some() { b"): " } else { b")" };
        let text = b"transaction step failed ("
            .iter()
            .chain(number)
            .chain(suffix)
            .chain(detail.unwrap_or(c"").to_bytes());
        // This is the persisted 64-byte, NUL-terminated recovery message.
        for (out, byte) in message[..63].iter_mut().zip(text) {
            *out = *byte;
        }
        self.failure(io::terminated(&mut message));
    }
}
