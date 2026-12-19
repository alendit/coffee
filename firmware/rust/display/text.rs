//! The layout language admits exactly one %s or %f with literal %% escapes.
//! Bound output by the wire record even for very large widths or precisions.
use crate::snapshots::UiPayload;

#[derive(Default, Clone, Copy)]
pub(super) struct Format {
    pub width: usize,
    pub precision: Option<usize>,
    pub sign: u8,
    pub left: bool,
    pub zero: bool,
}

impl Format {
    pub fn places(precision: usize) -> Self {
        Self {
            precision: Some(precision),
            ..Self::default()
        }
    }

    fn count(input: &mut &[u8]) -> usize {
        let mut n = 0_usize;
        while let Some((&c, rest)) = input.split_first() {
            if !c.is_ascii_digit() {
                break;
            }
            n = n.saturating_mul(10).saturating_add(usize::from(c - b'0'));
            *input = rest;
        }
        // Keep enough range for every valid positive int in the legacy
        // width and precision grammar. A larger run cannot fit a label.
        n.min(i32::MAX as usize)
    }

    fn parse(input: &mut &[u8], specifier: u8) -> Option<Self> {
        let mut fmt = Self::default();
        while let Some((&c, rest)) = input.split_first() {
            match c {
                b'-' => fmt.left = true,
                b'+' => fmt.sign = b'+',
                b' ' => {
                    if fmt.sign == 0 {
                        fmt.sign = b' ';
                    }
                }
                b'0' => fmt.zero = true,
                _ => break,
            }
            *input = rest;
        }
        fmt.width = Self::count(input);
        if let Some(rest) = input.strip_prefix(b".") {
            *input = rest;
            fmt.precision = Some(Self::count(input));
        }
        let (&c, rest) = input.split_first()?;
        if c != specifier {
            return None;
        }
        *input = rest;
        Some(fmt)
    }
}

pub(super) struct Template<'a> {
    prefix: &'a [u8],
    fmt: Format,
    suffix: &'a [u8],
}

impl<'a> Template<'a> {
    pub fn read(bytes: &'a UiPayload, text: bool) -> Option<Self> {
        let mut input = &bytes[..];
        let mut conversion = None;
        while let Some((&c, rest)) = input.split_first() {
            let at = bytes.len() - input.len();
            input = rest;
            if c == 0 {
                return conversion;
            }
            if c != b'%' {
                continue;
            }
            if let Some(rest) = input.strip_prefix(b"%") {
                input = rest;
                continue;
            }
            if conversion.is_some() {
                return None;
            }
            let fmt = Format::parse(&mut input, if text { b's' } else { b'f' })?;
            conversion = Some(Self {
                prefix: bytes.get(..at)?,
                fmt,
                suffix: input,
            });
        }
        None
    }

    pub fn render(&self, out: &mut Text, value: f64, source: Option<(&UiPayload, usize)>) {
        out.literal(self.prefix);
        if let Some((bytes, len)) = source {
            let n = len.min(self.fmt.precision.unwrap_or(len));
            let pad = self.fmt.width.saturating_sub(n);
            if !self.fmt.left {
                out.repeat(b' ', pad);
            }
            for &c in bytes.iter().take(n) {
                out.push(c);
            }
            if self.fmt.left {
                out.repeat(b' ', pad);
            }
        } else {
            out.number(value, self.fmt, false);
        }
        out.literal(self.suffix);
    }
}

pub(super) type Words = [u16; 192];

// Only a formatted number needs the large coefficient. All labels and
// commands reuse the same storage borrowed from the display owner.
pub(super) struct Text<'a> {
    pub words: &'a mut Words,
    pub buffer: Buffer,
}

pub(super) type Buffer = FixedText<{ size_of::<UiPayload>() }>;
pub(super) struct FixedText<const N: usize> {
    pub bytes: [u8; N],
    pub len: usize,
}

impl core::ops::Deref for Text<'_> {
    type Target = Buffer;

    fn deref(&self) -> &Buffer {
        &self.buffer
    }
}

impl core::ops::DerefMut for Text<'_> {
    fn deref_mut(&mut self) -> &mut Buffer {
        &mut self.buffer
    }
}

impl<'a> Text<'a> {
    pub fn new(words: &'a mut Words) -> Self {
        Self {
            words,
            buffer: Buffer::default(),
        }
    }

    pub fn fixed(&mut self, n: f64, places: usize) {
        self.number(n, Format::places(places), false);
    }
}

impl<const N: usize> Default for FixedText<N> {
    fn default() -> Self {
        Self {
            bytes: [0; N],
            len: 0,
        }
    }
}

impl<const N: usize> FixedText<N> {
    pub fn clear(&mut self) {
        self.bytes.fill(0);
        self.len = 0;
    }

    pub fn full(&self) -> bool {
        self.len >= self.bytes.len().saturating_sub(1)
    }

    pub fn push(&mut self, c: u8) {
        if !self.full() {
            self.bytes[self.len] = c;
            self.len += 1;
        }
    }

    pub fn repeat(&mut self, c: u8, count: usize) {
        for _ in 0..count.min(self.bytes.len()) {
            self.push(c);
        }
    }

    pub fn append(&mut self, bytes: &[u8]) {
        for &c in bytes {
            if c == 0 || self.full() {
                break;
            }
            self.push(c);
        }
    }

    fn literal(&mut self, bytes: &[u8]) {
        let mut iter = bytes.iter();
        while let Some(&c) = iter.next() {
            if c == 0 {
                break;
            }
            self.push(c);
            if c == b'%' {
                iter.next();
            }
        }
    }

    pub fn unsigned(&mut self, mut n: u32) {
        let mut digits = [0; 10];
        for digit in digits.iter_mut().rev() {
            *digit = b'0' + (n % 10) as u8;
            n /= 10;
            if n == 0 {
                break;
            }
        }
        // Borrow the digits. Moving the array pulls an extra iterator
        // frame into the storage task's deepest JSON trace path on Xtensa.
        for &digit in &digits {
            if digit != 0 {
                self.push(digit);
            }
        }
    }
}
