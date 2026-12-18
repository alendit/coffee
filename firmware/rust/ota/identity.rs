//! Streaming release ID matching across file, partition and upload chunks.
//! The marker starts with an uppercase C. Neither its remaining bytes nor
//! the lowercase hexadecimal suffix can contain another uppercase C.
#![forbid(unsafe_code)]
use super::record::hex;

const MARKER: &[u8] = b"COFFEE_RELEASE_ID:";
const DIGITS: usize = 64;
const COMPLETE: usize = MARKER.len() + DIGITS;

pub(super) struct Scanner {
    digits: [u8; DIGITS],
    matched: u8,
}

const _: () = {
    assert!(COMPLETE <= u8::MAX as usize);
};

impl Scanner {
    pub(super) const EMPTY: Self = Self {
        digits: [0; DIGITS],
        matched: 0,
    };
    pub(super) fn found(&self) -> bool {
        usize::from(self.matched) == COMPLETE
    }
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
}

#[cfg(test)]
mod tests {
    use super::*;
    const ID: &[u8; 65] = b"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\0";
    const VALID: &[u8; 82] =
        b"COFFEE_RELEASE_ID:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    #[test]
    fn release_survives_each_split_and_an_earlier_linked_literal() {
        for split in 0..=VALID.len() {
            let mut scan = Scanner::EMPTY;
            // A linked firmware image can contain the scanner literal
            // and malformed hexadecimal text before the true identity.
            scan.feed(b"COFFEE_RELEASE_ID:\0COFFEE_RELEASE_ID:01234g");
            assert!(!scan.found());
            scan.feed(&VALID[..split]);
            assert_eq!(scan.found(), split == VALID.len());
            scan.feed(&VALID[split..]);
            assert!(scan.matches(ID));
        }
        let mut scan = Scanner::EMPTY;
        for byte in VALID.chunks(1) {
            scan.feed(byte);
        }
        assert!(scan.matches(ID));
    }

    #[test]
    fn rejects_missing_or_invalid_digits_and_keeps_first_match() {
        for n in 0..64 {
            let mut scan = Scanner::EMPTY;
            scan.feed(MARKER);
            scan.feed(&ID[..n]);
            scan.feed(b"g");
            scan.feed(&ID[n + 1..64]);
            assert!(!scan.found());
        }
        let mut scan = Scanner::EMPTY;
        scan.feed(VALID);
        scan.feed(MARKER);
        scan.feed(&[b'a'; 64]);
        assert!(scan.matches(ID));
    }
}
