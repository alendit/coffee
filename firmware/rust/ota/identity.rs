//! Streaming release ID matching across file, partition and upload chunks.
//! The marker starts with an uppercase C. Neither its remaining bytes nor
//! the lowercase hexadecimal suffix can contain another uppercase C.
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
    fn feed(&mut self, data: &[u8]) {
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
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_release_scanner_init(dest: Option<&mut MaybeUninit<Scanner>>) {
    if let Some(dest) = dest {
        dest.write(Scanner {
            digits: [0; DIGITS],
            matched: 0,
        });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_ota_release_scanner_update(
    scanner: Option<&mut Scanner>,
    bytes: *const u8,
    count: usize,
) -> bool {
    let Some(scanner) = scanner else {
        return false;
    };
    if count == 0 {
        return true;
    }
    if bytes.is_null() || count > isize::MAX as usize {
        return false;
    }
    // The adapter provides one readable chunk for the duration of this call.
    scanner.feed(unsafe { core::slice::from_raw_parts(bytes, count) });
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_release_scanner_finish(
    scanner: Option<&Scanner>,
    out: Option<&mut MaybeUninit<[u8; DIGITS + 1]>>,
) -> bool {
    let (Some(scanner), Some(out)) = (scanner, out) else {
        return false;
    };
    if usize::from(scanner.matched) != COMPLETE {
        return false;
    }
    let id = out.write([0; DIGITS + 1]);
    // A fixed-width copy avoids linking the generic length-mismatch panic.
    for (dst, digit) in id.iter_mut().zip(scanner.digits.iter()) {
        *dst = *digit;
    }
    true
}
