//! One bounded pass over the ESP image. The inner digest ends after
//! the segment checksum. The journal digest includes the appended hash.
//! Both the release marker and the checksum can straddle read boundaries.
#![forbid(unsafe_code)]
use super::{
    identity::Scanner,
    image_adapter::{self as io, Context, File, Hash, Path},
    record::Id,
    usb::hex,
};
use core::{ffi::CStr, mem::MaybeUninit};

type Result = core::result::Result<(), &'static CStr>;
const STAT: &CStr = c"file size/stat";
const SEGMENT: &CStr = c"segment bounds/read";
const HEADER: &CStr = c"image header";
const CHECKSUM: &CStr = c"image checksum";
const APPENDED: &CStr = c"appended image hash";
const INTERVAL: u32 = 64 * 1024;

pub(super) struct Checks {
    pub(super) contexts: [Context; 2],
    pub(super) scanner: Scanner,
}
impl Checks {
    pub(super) const EMPTY: Self = Self {
        contexts: [Context::new(), Context::new()],
        scanner: Scanner::EMPTY,
    };
}

struct Integrity<'a> {
    record: Hash<'a>,
    appended: Option<Hash<'a>>,
    scanner: &'a mut Scanner,
}
impl Integrity<'_> {
    #[inline(never)]
    fn update(&mut self, data: &[u8]) -> Result {
        if !self.record.update(data) || self.appended.as_mut().is_some_and(|h| !h.update(data)) {
            return Err(c"image integrity update");
        }
        self.scanner.feed(data);
        Ok(())
    }

    #[inline(never)]
    fn finish(self, digest: Option<&Id>, release: Option<&Id>) -> Result {
        let hash = self.record.finish().ok_or(c"file digest")?;
        if digest != Some(&hex(&hash)) {
            return Err(c"file digest mismatch");
        }
        if !release.is_some_and(|id| self.scanner.matches(id)) {
            return Err(c"release identity");
        }
        Ok(())
    }
}

#[inline(never)]
fn segments<'a>(
    file: &mut File,
    scratch: &mut [MaybeUninit<u8>],
    mut left: u32,
    integrity: &mut Integrity<'a>,
    inner: &'a mut Context,
) -> core::result::Result<u32, &'static CStr> {
    let mut header = [0; 24];
    if !file.exact(&mut header) || header[0] != 0xe9 || !(1..=16).contains(&header[1]) {
        return Err(HEADER);
    }
    left -= 24;
    if header[23] != 0 {
        integrity.appended = Some(inner.start().ok_or(c"appended image hash initialization")?);
    }
    integrity.update(&header)?;
    let mut processed = 0u32;
    let mut next = INTERVAL;
    let mut checksum = 0xef;
    for _ in 0..header[1] {
        let mut segment = [0; 8];
        if left < 8 || !file.exact(&mut segment) {
            return Err(SEGMENT);
        }
        left -= 8;
        integrity.update(&segment)?;
        let mut remaining = u32::from_le_bytes([segment[4], segment[5], segment[6], segment[7]]);
        if remaining == 0 || remaining > left {
            return Err(SEGMENT);
        }
        left -= remaining;
        while remaining != 0 {
            let count = scratch.len().min(remaining as usize);
            let block = file
                .read(scratch.get_mut(..count).ok_or(SEGMENT)?)
                .ok_or(SEGMENT)?;
            integrity.update(block)?;
            for byte in block {
                checksum ^= byte;
            }
            remaining -= count as u32;
            processed += count as u32;
            if next != 0 && processed >= next {
                io::yield_image();
                next = (processed & !(INTERVAL - 1)).wrapping_add(INTERVAL);
            }
        }
    }
    // ESP adds 1..16 bytes including the XOR byte. Alignment is
    // relative to the start of the image, including all headers.
    let consumed = 24 + 8 * u32::from(header[1]) + processed;
    let count = 16 - (consumed & 15);
    if left < count {
        return Err(CHECKSUM);
    }
    let pad = file
        .read(scratch.get_mut(..count as usize).ok_or(CHECKSUM)?)
        .ok_or(CHECKSUM)?;
    if pad.last() != Some(&checksum) {
        return Err(CHECKSUM);
    }
    integrity.update(pad)?;
    Ok(left - count)
}

// Finish the optional digest after returning the segment parser's frame.
// The journal digest still covers the trailer itself.
#[inline(never)]
fn trailer(file: &mut File, mut left: u32, integrity: &mut Integrity<'_>) -> Result {
    if let Some(inner) = integrity.appended.take() {
        let mut trailer = [0; 32];
        if left < 32 || !file.exact(&mut trailer) || inner.finish() != Some(trailer) {
            return Err(APPENDED);
        }
        integrity.update(&trailer)?;
        left -= 32;
    }
    if left != 0 {
        return Err(c"image extent");
    }
    Ok(())
}

#[inline(never)]
fn scan(
    file: &mut File,
    scratch: &mut [MaybeUninit<u8>],
    checks: &mut Checks,
    size: u32,
    digest: Option<&Id>,
    release: Option<&Id>,
) -> Result {
    let [record, inner] = &mut checks.contexts;
    checks.scanner = Scanner::EMPTY;
    let mut integrity = Integrity {
        record: record.start().ok_or(c"file hash initialization")?,
        appended: None,
        scanner: &mut checks.scanner,
    };
    let left = segments(file, scratch, size, &mut integrity, inner)?;
    trailer(file, left, &mut integrity)?;
    integrity.finish(digest, release)
}

#[inline(never)]
pub(super) fn verify(
    path: Path,
    size: u32,
    digest: Option<&Id>,
    release: Option<&Id>,
    scratch: &mut [MaybeUninit<u8>],
    checks: &mut Checks,
) -> Result {
    if scratch.len() < 16 {
        return Err(c"scratch buffer too small");
    }
    if size < 24 || path.size() != size {
        return Err(STAT);
    }
    let mut file = path.open().ok_or(c"file open")?;
    let result = scan(&mut file, scratch, checks, size, digest, release);
    let closed = file.close();
    result?;
    if !closed {
        return Err(c"file close");
    }
    Ok(())
}
