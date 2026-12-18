//! Streaming release ID matching across file, partition and upload chunks.
//! The marker starts with an uppercase C. Neither its remaining bytes nor
//! the lowercase hexadecimal suffix can contain another uppercase C.
#![forbid(unsafe_code)]
use super::record::hex;
use core::mem::MaybeUninit;

const MARKER: &[u8] = b"COFFEE_RELEASE_ID:";
const DIGITS: usize = 64;
const COMPLETE: usize = MARKER.len() + DIGITS;

#[repr(C)]
pub struct Scanner {
    digits: [u8; DIGITS],
    matched: u8,
}

const _: () = {
    assert!(size_of::<Scanner>() == 65);
    assert!(COMPLETE <= u8::MAX as usize);
};

impl Scanner {
    pub(super) const EMPTY: Self = Self {
        digits: [0; DIGITS],
        matched: 0,
    };
    #[cfg(any(
        feature = "update-host",
        feature = "image-host",
        target_arch = "xtensa"
    ))]
    pub(super) fn found(&self) -> bool {
        usize::from(self.matched) == COMPLETE
    }
    #[cfg(any(
        feature = "update-host",
        feature = "image-host",
        target_arch = "xtensa"
    ))]
    pub(super) fn matches(&self, id: &super::record::Id) -> bool {
        self.found() && self.digits == id[..DIGITS] && id[DIGITS] == 0
    }
    #[inline(never)]
    pub(super) fn feed(&mut self, data: &[u8]) {
        for &byte in data {
            let at = usize::from(self.matched);
            if at == COMPLETE {
                return;
            }
            if byte == MARKER[0] {
                self.matched = 1;
            } else if let Some(expected) = MARKER.get(at) {
                if byte == *expected {
                    self.matched += 1;
                } else {
                    self.matched = 0;
                }
            } else if let Some(dst) = self.digits.get_mut(at - MARKER.len()) {
                if hex(byte) {
                    *dst = byte;
                    self.matched += 1;
                } else {
                    self.matched = 0;
                }
            }
        }
    }
    pub(super) fn copy_id(&self, out: &mut MaybeUninit<super::record::Id>) -> bool {
        if usize::from(self.matched) != COMPLETE {
            return false;
        }
        let id = out.write([0; DIGITS + 1]);
        // A fixed-width copy avoids linking the generic length-mismatch panic.
        for (dst, digit) in id.iter_mut().zip(self.digits.iter()) {
            *dst = *digit;
        }
        true
    }
}
