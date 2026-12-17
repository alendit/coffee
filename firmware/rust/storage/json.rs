//! Write complete, NUL-terminated workspace responses directly to the
//! storage task's PSRAM. On a short page, publish only whole records.
#![forbid(unsafe_code)]
use crate::snapshots::*;
use core::mem::MaybeUninit;

mod events;
mod records;

pub(super) type Output = [MaybeUninit<u8>];

struct Writer<'a> {
    rest: &'a mut Output,
    comma: bool,
    columns: bool,
}

impl<'a> Writer<'a> {
    fn new(rest: &'a mut Output) -> Self {
        Self {
            rest,
            comma: false,
            columns: false,
        }
    }

    #[inline(never)]
    fn raw(&mut self, data: &[u8]) {
        let Some((bytes, rest)) = core::mem::take(&mut self.rest).split_at_mut_checked(data.len())
        else {
            return;
        };
        for (byte, value) in bytes.iter_mut().zip(data) {
            byte.write(*value);
        }
        self.rest = rest;
    }

    fn byte(&mut self, b: u8) {
        if let Some((p, rest)) = core::mem::take(&mut self.rest).split_first_mut() {
            p.write(b);
            self.rest = rest;
        }
    }

    fn finish(self, capacity: usize) -> Option<usize> {
        self.rest.first_mut()?.write(0);
        Some(capacity - self.rest.len())
    }

    #[inline(never)]
    fn unsigned(&mut self, mut value: u64) {
        let mut digits = [0; 20];
        let mut n = 0;
        for digit in digits.iter_mut().rev() {
            let q = value / 10;
            *digit = b'0' + (value - q * 10) as u8;
            n += 1;
            value = q;
            if value == 0 {
                break;
            }
        }
        if let Some(bytes) = digits.get(20 - n..) {
            self.raw(bytes);
        }
    }

    #[inline(never)]
    fn string(&mut self, data: &[u8]) {
        self.byte(b'"');
        for &b in data {
            if b == 0 {
                break;
            }
            match b {
                b'"' | b'\\' => {
                    self.byte(b'\\');
                    self.byte(b);
                }
                1..=31 => {
                    self.raw(b"\\u00");
                    self.hex(b);
                }
                _ => self.byte(b),
            }
        }
        self.byte(b'"');
    }

    fn hex(&mut self, byte: u8) {
        let digits = b"0123456789abcdef";
        self.byte(digits[(byte >> 4) as usize]);
        self.byte(digits[(byte & 15) as usize]);
    }

    fn begin(&mut self, columns: bool) {
        self.columns = columns;
        self.comma = false;
        self.byte(if columns { b'[' } else { b'{' });
    }

    fn end(&mut self) {
        self.byte(if self.columns { b']' } else { b'}' });
        // Only object properties can contain nested values.
        self.columns = false;
        self.comma = true;
    }

    #[inline(never)]
    fn key(&mut self, key: &str) {
        if self.comma {
            self.byte(b',');
        }
        self.comma = true;
        if !self.columns {
            self.byte(b'"');
            self.raw(key.as_bytes());
            self.raw(b"\":");
        }
    }

    #[inline(always)]
    fn field(&mut self, key: &str, v: impl Value) {
        self.key(key);
        v.write(self);
    }

    fn page(&mut self, offset: u32, next: u32, eof: bool) {
        self.begin(false);
        self.field("offset", offset);
        self.field("next_offset", next);
        self.field("eof", eof);
        self.key("items");
        self.byte(b'[');
    }
}

trait Value {
    fn write(self, w: &mut Writer);
}
impl<T: Value> Value for Option<T> {
    fn write(self, w: &mut Writer) {
        if let Some(value) = self {
            value.write(w)
        } else {
            w.raw(b"null")
        }
    }
}
impl Value for &str {
    fn write(self, w: &mut Writer) {
        w.string(self.as_bytes());
    }
}
impl<const N: usize> Value for &[u8; N] {
    fn write(self, w: &mut Writer) {
        w.string(self);
    }
}
impl Value for bool {
    fn write(self, w: &mut Writer) {
        w.raw(if self { b"true" } else { b"false" });
    }
}
impl Value for f32 {
    #[inline(never)]
    fn write(self, w: &mut Writer) {
        let number = crate::display::json_real(self);
        for &b in &number {
            if b == 0 {
                break;
            }
            w.byte(b);
        }
    }
}
macro_rules! numbers {
    ($($ty:ty),*) => { $(impl Value for $ty {
        fn write(self,w:&mut Writer){ w.unsigned(self.into()); }
    })* };
}
numbers!(u8, u16, u32, u64);
impl Value for i64 {
    fn write(self, w: &mut Writer) {
        if self < 0 {
            w.byte(b'-')
        }
        w.unsigned(self.unsigned_abs());
    }
}
impl Value for i32 {
    fn write(self, w: &mut Writer) {
        i64::from(self).write(w);
    }
}
impl Value for i16 {
    fn write(self, w: &mut Writer) {
        i64::from(self).write(w);
    }
}

pub(super) enum Response<'a> {
    Recipe(&'a Recipe),
    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    Archived(&'a [u8; 33]),
    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    Learning(u32, Option<i32>),
    Detail(&'a ShotRecord),
    Review(&'a ShotReview),
    Statistics(&'a StatisticsPage),
    Shots(&'a ShotPage, u32),
    #[cfg(not(target_arch = "xtensa"))]
    Recipes(&'a RecipePage, u32),
    #[cfg(not(target_arch = "xtensa"))]
    Samples(&'a SamplePage, u32),
}
impl Response<'_> {
    pub(super) fn write(self, output: &mut Output) -> Option<usize> {
        let capacity = output.len();
        let mut w = Writer::new(output);
        match self {
            Self::Recipe(r) => w.recipe(r),
            #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
            Self::Archived(id) => {
                w.begin(false);
                w.field("id", id);
                w.field("archived", true);
                w.end();
            }
            #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
            Self::Learning(revision, correction) => {
                w.begin(false);
                w.field(
                    "state",
                    if correction.is_some() {
                        "saved"
                    } else {
                        "reset"
                    },
                );
                if let Some(value) = correction {
                    w.field("correction_cg", value);
                }
                w.field("revision", revision);
                w.end();
            }
            Self::Detail(r) => w.shot(r, true),
            Self::Review(r) => w.review(r),
            Self::Statistics(p) => w.statistics(p)?,
            Self::Shots(p, offset) => {
                w.page(offset, p.next_offset, p.eof != 0);
                for (i, s) in p.shots.get(..p.count as usize)?.iter().enumerate() {
                    if i != 0 {
                        w.byte(b',');
                    }
                    w.shot(s, false);
                }
                w.byte(b']');
                w.field("total_count", p.total_count);
                w.end();
            }
            #[cfg(not(target_arch = "xtensa"))]
            Self::Recipes(p, offset) => {
                w.page(offset, p.next_offset, p.eof != 0);
                for (i, r) in p.recipes.get(..p.count as usize)?.iter().enumerate() {
                    if i != 0 {
                        w.byte(b',');
                    }
                    w.recipe(r);
                }
                w.raw(b"]}");
            }
            #[cfg(not(target_arch = "xtensa"))]
            Self::Samples(p, offset) => {
                w.page(offset, p.next_offset, p.eof != 0);
                for (i, s) in p.samples.get(..p.count as usize)?.iter().enumerate() {
                    if i != 0 {
                        w.byte(b',');
                    }
                    w.sample(s, false);
                }
                w.raw(b"]}");
            }
        }
        w.finish(capacity)
    }
}

pub(super) enum Page<'a> {
    Recipes(&'a RecipePage),
    Samples(&'a SamplePage, bool),
    Thermal(&'a SamplePage),
    Scales(&'a ScalePage, bool),
    Pressures(&'a PressurePage, bool),
}
impl Page<'_> {
    fn item(&self, w: &mut Writer, i: usize) -> Option<()> {
        match self {
            Self::Recipes(p) => w.recipe(p.recipes.get(i)?),
            Self::Samples(p, c) => w.sample(p.samples.get(i)?, *c),
            Self::Thermal(p) => w.thermal(p.thermal_samples.get(i)?),
            Self::Scales(p, c) => w.scale(p.events.get(i)?, *c),
            Self::Pressures(p, c) => w.pressure(p.events.get(i)?, *c),
        }
        Some(())
    }

    // Keep page retries and their per-record temporaries off the object path.
    #[inline(never)]
    pub(super) fn write(self, offset: u32, output: &mut Output) -> Option<(usize, u32, bool)> {
        let (total, last) = match self {
            Self::Recipes(p) => (p.count, p.eof),
            Self::Samples(p, _) => (p.count, p.eof),
            Self::Thermal(p) => (p.thermal_count, p.thermal_eof),
            Self::Scales(p, _) => (p.count, p.eof),
            Self::Pressures(p, _) => (p.count, p.eof),
        };
        let capacity = output.len();
        let mut count = total;
        loop {
            let next = offset.checked_add(count.into())?;
            let eof = count == total && last != 0;
            let mut w = Writer::new(output);
            w.page(offset, next, eof);
            let mut complete = 0;
            for i in 0..count {
                // A valid prefix must still have room for "]}" and the NUL.
                if w.rest.len() < 3 {
                    break;
                }
                complete = i;
                if i != 0 {
                    w.byte(b',');
                }
                self.item(&mut w, i.into())?;
            }
            w.raw(b"]}");
            if let Some(length) = w.finish(capacity) {
                return Some((length, next, eof));
            }
            if count == 0 {
                return None;
            }
            // The shorter next_offset can lose a decimal digit on retry.
            count = if count == total && complete + 1 < count {
                complete + 1
            } else {
                complete
            };
        }
    }
}
