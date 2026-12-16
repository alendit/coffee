//! Fixed-size decimal conversion for the panel's %f fields and three
//! significant digit shot targets. No variadic calls, heap or formatter
//! callbacks. Convert the binary fraction exactly before rounding once.
use super::text::{Buffer, Format, Text};

// A finite double is m * 2^e with m < 2^53 and -1074 <= e <= 971.
// At worst the integer coefficient m * 5^1074 has 767 decimal digits.
// Positive exponents need at most 309. Store four digits per word.
struct Decimal<'a> {
    words: &'a mut [u16],
    used: usize,
    bottom: i32,
    top: i32,
    carry: i32,
}

impl Decimal<'_> {
    fn multiply(&mut self, factor: u32, mut carry: u32) {
        // factor <= 5^7, carry < factor. Each product fits in u32.
        let used = self.used;
        for (i, word) in self.words.iter_mut().enumerate() {
            if i >= used && carry == 0 {
                break;
            }
            let product = u32::from(*word) * factor + carry;
            *word = (product % 10000) as u16;
            carry = product / 10000;
            self.used = i + 1;
        }
    }

    fn set(&mut self, value: f64) {
        let bits = value.to_bits();
        let exp = ((bits >> 52) & 2047) as i32;
        let mut m = bits & ((1 << 52) - 1);
        if exp != 0 {
            m |= 1 << 52;
        }
        if m == 0 {
            return;
        }
        let mut shift = exp.max(1) - 1075;
        while shift < 0 && m & 1 == 0 {
            m >>= 1;
            shift += 1;
        }
        for part in [48, 32, 16, 0] {
            self.multiply(65536, u32::from((m >> part) as u16));
        }
        self.bottom = shift.min(0);
        while shift > 0 {
            let places = shift.min(16);
            self.multiply(1 << places, 0);
            shift -= places;
        }
        while shift <= -7 {
            self.multiply(78125, 0);
            shift += 7;
        }
        while shift < 0 {
            self.multiply(5, 0);
            shift += 1;
        }
        self.top = self.bottom + 4 * (self.used as i32) - 1;
        while self.top > self.bottom && self.digit(self.top) == 0 {
            self.top -= 1;
        }
    }

    fn digit(&self, power: i32) -> u8 {
        let index = (power - self.bottom) as usize;
        let Some(&v) = self.words.get(index / 4) else {
            return 0;
        };
        let shifted = match index & 3 {
            0 => v,
            1 => v / 10,
            2 => v / 100,
            _ => v / 1000,
        };
        (shifted % 10) as u8
    }

    fn round(&mut self, power: i32) {
        let half = self.digit(power - 1);
        if half < 5
            || (half == 5
                && self.digit(power) & 1 == 0
                && !(self.bottom..power - 1).any(|p| self.digit(p) != 0))
        {
            return;
        }
        // Carry only into the first non-nine. Lower printed places
        // become zero without another buffer or a backwards copy.
        self.carry = power;
        while self.digit(self.carry) == 9 {
            self.carry += 1;
        }
        self.top = self.top.max(self.carry);
    }

    fn rounded(&self, power: i32) -> u8 {
        if power < self.carry {
            0
        } else {
            self.digit(power) + u8::from(power == self.carry)
        }
    }
}

impl Text<'_> {
    #[inline(never)]
    pub(super) fn number(&mut self, value: f64, format: Format, significant: bool) {
        decimal(
            &mut self.buffer,
            self.words,
            value,
            format,
            if significant { 3 } else { 0 },
        );
    }
}

// Storage and display use the same binary-to-decimal rounding. The largest
// f32 coefficient has 112 decimal digits (24 bits times 5^149), so the
// storage task needs 28 base-10000 words, not the full panel workspace.
#[unsafe(no_mangle)]
extern "C" fn coffee_json_real(out: &mut core::mem::MaybeUninit<[u8; 24]>, value: f32) {
    let mut buf = Buffer::default();
    if value.is_finite() {
        decimal(
            &mut buf,
            &mut [0; 28],
            f64::from(value),
            Format::default(),
            6,
        );
    } else {
        buf.append(b"null");
    }
    out.write(buf.bytes);
}

#[inline(never)]
fn decimal(out: &mut Buffer, words: &mut [u16], value: f64, format: Format, significant: i32) {
    if out.full() {
        return;
    }
    let sign = if value.is_sign_negative() {
        b'-'
    } else {
        format.sign
    };
    if !value.is_finite() {
        if sign != 0 {
            out.push(sign);
        }
        out.append(if value.is_nan() { b"nan" } else { b"inf" });
        return;
    }
    words.fill(0);
    let mut d = Decimal {
        words,
        used: 0,
        bottom: 0,
        top: 0,
        carry: i32::MIN,
    };
    d.set(value);
    let mut places = format.precision.unwrap_or(6);
    let mut exponent = 0;
    if significant != 0 {
        d.round(d.top - (significant - 1));
        if !(-4..significant).contains(&d.top) {
            exponent = d.top;
        }
        places = (significant - 1 + exponent - d.top) as usize;
        while places > 0 && d.rounded(exponent - places as i32) == 0 {
            places -= 1;
        }
    } else {
        // Deeper requested precision can only add trailing zeroes.
        d.round(-(places.min(1074) as i32));
    }
    let high = d.top.max(exponent);
    let len =
        (high - exponent + 1) as usize + usize::from(sign != 0) + usize::from(places != 0) + places;
    let padding = format.width.saturating_sub(len);
    if !format.left && !format.zero {
        out.repeat(b' ', padding);
    }
    if sign != 0 {
        out.push(sign);
    }
    if !format.left && format.zero {
        out.repeat(b'0', padding);
    }
    for power in (exponent..=high).rev() {
        if out.full() {
            return;
        }
        out.push(b'0' + d.rounded(power));
    }
    if places != 0 {
        out.push(b'.');
    }
    for i in 1..=places {
        if out.full() {
            return;
        }
        out.push(b'0' + d.rounded(exponent - i as i32));
    }
    if exponent != 0 {
        out.push(b'e');
        out.push(if exponent < 0 { b'-' } else { b'+' });
        let absolute = exponent.unsigned_abs();
        if absolute < 10 {
            out.push(b'0');
        }
        out.unsigned(absolute);
    }
    if format.left {
        out.repeat(b' ', padding);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::ffi::{c_char, c_int};

    unsafe extern "C" {
        fn snprintf(dst: *mut c_char, size: usize, fmt: *const c_char, ...) -> c_int;
    }

    #[test]
    fn stored_json_matches_six_significant_digit_numbers() {
        let mut seed = 0x76a309ab_u32;
        for value in [
            0.0,
            -0.0,
            0.00009999996,
            999999.5,
            123456.5,
            f32::from_bits(1),
            f32::MAX,
            f32::MIN_POSITIVE,
            f32::NAN,
            f32::NEG_INFINITY,
        ]
        .into_iter()
        .chain((0..65536).map(|_| {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            f32::from_bits(seed)
        })) {
            let mut expected = [0u8; 24];
            if value.is_finite() {
                unsafe {
                    snprintf(
                        expected.as_mut_ptr().cast(),
                        expected.len(),
                        c"%.6g".as_ptr(),
                        f64::from(value),
                    );
                }
            } else {
                expected[..4].copy_from_slice(b"null");
            }
            let mut result = core::mem::MaybeUninit::uninit();
            coffee_json_real(&mut result, value);
            let actual = unsafe { result.assume_init() };
            // Darwin's printf can retain a trailing fractional zero on
            // exact halfway cases (9642105 becomes 9.64210e+06). Require
            // identical digits, signs and exponents modulo that padding.
            fn parts(bytes: &[u8]) -> (&str, &str) {
                let text = core::ffi::CStr::from_bytes_until_nul(bytes)
                    .unwrap()
                    .to_str()
                    .unwrap();
                let (m, e) = text.split_once('e').unwrap_or((text, ""));
                let digits = if m.contains('.') {
                    m.trim_end_matches('0').trim_end_matches('.')
                } else {
                    m
                };
                (digits, e)
            }
            assert_eq!(parts(&actual), parts(&expected), "{value:e}");
        }
    }

    #[test]
    fn panel_decimals_match_c_including_ties_carries_and_subnormals() {
        let mut seed = 0x9e3779b97f4a7c15_u64;
        for value in [
            0.0,
            -0.0,
            0.5,
            1.5,
            2.5,
            1.25,
            1.75,
            -9.95,
            999.5,
            0.0000999999,
            9.9999,
            f64::MAX,
            f64::MIN_POSITIVE,
            f64::from_bits(1),
        ]
        .into_iter()
        .chain((0..256).map(|_| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            f64::from_bits(seed)
        })) {
            if !value.is_finite() {
                continue;
            }
            for precision in [-1, 0, 1, 2, 6, 21, 33] {
                let mut expected = [0_u8; 24];
                let mut words = [u16::MAX; 192];
                let mut actual = Text::new(&mut words);
                let size = expected.len();
                let p = expected.as_mut_ptr().cast();
                if precision < 0 {
                    unsafe {
                        snprintf(p, size, c"%.3g".as_ptr(), value);
                    }
                    actual.number(value, Format::default(), true);
                } else {
                    unsafe {
                        snprintf(p, size, c"%.*f".as_ptr(), precision, value);
                    }
                    actual.fixed(value, precision as usize);
                }
                assert_eq!(
                    actual.bytes, expected,
                    "value {value:e} at precision {precision}"
                );
            }
        }
    }
}
