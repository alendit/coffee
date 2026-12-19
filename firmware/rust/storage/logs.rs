//! Storage owns the only open capture writer. A reader gets a detached
//! receipt, never a borrow of the writer or of a directory entry.
#![forbid(unsafe_code)]
use super::{
    file_adapter::{Directory, File},
    log_adapter::{self as io, Arena, Line, locked},
};
use crate::{
    job_adapter::payload::{self, now},
    snapshots::{
        DataPlaneStatus, JobDelivery, LOG_CAPTURE_MAX_FILES, LOG_PAGE_MAX, LOG_RESOURCE_MAX_FILES,
        LogFile, LogRequest,
    },
};
use core::ffi::{CStr, c_long};

const ROOT: &CStr = c"/sd/coffee-logs";
const FILE_LIMIT: u64 = 8 * 1024 * 1024;
const TOTAL_LIMIT: u64 = 100 * 1024 * 1024;
type Name = [u8; 48];
const MAX: usize = LOG_CAPTURE_MAX_FILES + LOG_RESOURCE_MAX_FILES;

fn name(bytes: &[u8]) -> Option<Name> {
    let mut name = [0; 48];
    if bytes.len() >= name.len() {
        return None;
    }
    for (dst, src) in name.iter_mut().zip(bytes) {
        *dst = *src;
    }
    Some(name)
}
// The two resource names share the catalog but have their own retention policy.
#[derive(PartialEq, Eq)]
enum Kind {
    Capture,
    Resource,
}
fn classify(bytes: &[u8]) -> Option<Kind> {
    if matches!(
        bytes,
        b"resource-history.jsonl" | b"resource-history-previous.jsonl"
    ) {
        return Some(Kind::Resource);
    }
    ((17..48).contains(&bytes.len())
        && bytes.starts_with(b"capture-")
        && bytes.ends_with(b".jsonl")
        && bytes
            .iter()
            .all(|b| matches!(b,b'a'..=b'z'|b'0'..=b'9'|b'-'|b'.'|b'T'|b'Z')))
    .then_some(Kind::Capture)
}
fn path<'a>(buf: &'a mut [u8; 64], file: &Name) -> Option<&'a CStr> {
    for (dst, src) in buf
        .iter_mut()
        .zip(ROOT.to_bytes().iter().chain(b"/").chain(file))
    {
        *dst = *src;
    }
    CStr::from_bytes_until_nul(buf).ok()
}

#[derive(Copy, Clone)]
pub(super) struct Catalog {
    pub(super) files: [LogFile; MAX],
    pub(super) count: usize,
    total: u64,
    resources: u64,
    resource_count: u32,
}
impl Catalog {
    const EMPTY: Self = Self {
        files: [LogFile::EMPTY; MAX],
        count: 0,
        total: 0,
        resources: 0,
        resource_count: 0,
    };
    fn insert(&mut self, mut file: LogFile, kind: Kind) {
        if kind == Kind::Capture {
            self.total = self.total.saturating_add(file.size_bytes)
        } else {
            self.resources = self.resources.saturating_add(file.size_bytes);
            self.resource_count += 1;
        }
        // Keep only the newest names, in ascending order. Resource history
        // sorts after every capture. Totals include even the omitted files.
        if self.count < MAX {
            // Shift the sorted prefix one place right, leaving a zero
            // sentinel for the incoming item to displace.
            let mut carry = LogFile::EMPTY;
            self.count += 1;
            for slot in self.files.iter_mut().take(self.count) {
                core::mem::swap(slot, &mut carry);
            }
        }
        for slot in self.files.iter_mut().take(self.count).rev() {
            if slot.name >= file.name {
                continue;
            }
            core::mem::swap(slot, &mut file);
        }
    }
}

pub(super) struct Published {
    pub(super) catalog: Catalog,
    active: Name,
    pruned: u32,
    last_write: u64,
    max_write: u64,
    last_flush: u64,
    max_flush: u64,
}
impl Published {
    pub(super) const EMPTY: Self = Self {
        catalog: Catalog::EMPTY,
        active: [0; 48],
        pruned: 0,
        last_write: 0,
        max_write: 0,
        last_flush: 0,
        max_flush: 0,
    };
    pub(super) fn snapshot(&self, s: &mut DataPlaneStatus) {
        s.active_path = self.active;
        s.log_total_bytes = self.catalog.total;
        s.log_files = self.catalog.count as u32;
        s.log_pruned_files = self.pruned;
        s.resource_history_total_bytes = self.catalog.resources;
        s.resource_history_files = self.catalog.resource_count;
        s.last_write_us = self.last_write;
        s.max_write_us = self.max_write;
        s.last_flush_us = self.last_flush;
        s.max_flush_us = self.max_flush;
    }
}

#[inline(never)]
pub(super) fn refresh(scratch: &mut Arena) {
    let Some(mut dir) = Directory::open(ROOT) else {
        return;
    };
    let catalog = scratch.catalog();
    while let Some(bytes) = dir.next() {
        let Some(kind) = classify(bytes) else {
            continue;
        };
        let Some(file) = name(bytes) else { continue };
        let mut buf = [0; 64];
        let Some(path) = path(&mut buf, &file) else {
            continue;
        };
        if let Ok(Some(size)) = File::stat(path) {
            let mut item = LogFile::EMPTY;
            item.name = file;
            item.size_bytes = size;
            catalog.insert(item, kind);
        }
    }
    drop(dir);
    locked(|p| p.catalog = *catalog);
}

// Scan the whole directory: the oldest capture may not be in the published
// window. A resource history file can never be selected for pruning.
fn edge(newest: bool) -> Option<Option<Name>> {
    let mut dir = Directory::open(ROOT)?;
    let mut selected = None;
    while let Some(bytes) = dir.next() {
        if classify(bytes) != Some(Kind::Capture) {
            continue;
        }
        let Some(file) = name(bytes) else { continue };
        if selected.is_none_or(|old| if newest { file > old } else { file < old }) {
            selected = Some(file);
        }
    }
    Some(selected)
}
#[inline(never)]
pub(super) fn prune() -> bool {
    let Some(Some(oldest)) = edge(false) else {
        return false;
    };
    let mut buf = [0; 64];
    let Some(path) = path(&mut buf, &oldest) else {
        return false;
    };
    let Ok(Some(n)) = File::stat(path) else {
        return false;
    };
    if File::remove(path) != 1 {
        return false;
    }
    locked(|p| {
        p.catalog.total = p.catalog.total.saturating_sub(n);
        p.pruned = p.pruned.wrapping_add(1)
    });
    true
}
fn over_limit(incoming: u64) -> bool {
    locked(|p| p.catalog.total > TOTAL_LIMIT.saturating_sub(incoming))
}
#[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
#[inline(always)]
pub(super) fn mount(scratch: &mut Arena) {
    refresh(scratch);
    while over_limit(0) && prune() {}
    refresh(scratch)
}

fn padded<const N: usize>(mut n: u64) -> [u8; N] {
    let mut digits = [b'0'; N];
    for d in digits.iter_mut().rev() {
        *d += (n % 10) as u8;
        n /= 10;
    }
    digits
}

pub(crate) struct Writer {
    file: Option<File>,
    active: Name,
    bytes: u64,
    last_catalog: u64,
}
impl Writer {
    pub(super) const EMPTY: Self = Self {
        file: None,
        active: [0; 48],
        bytes: 0,
        last_catalog: 0,
    };
    fn open(&mut self, name: Name, path: &CStr, bytes: u64) -> bool {
        let Ok(Some(file)) = File::open(path, c"ab") else {
            return false;
        };
        self.file = Some(file);
        self.bytes = bytes;
        self.active = name;
        locked(|p| p.active = name);
        true
    }
    #[inline(never)]
    fn create(&mut self) -> bool {
        let fallback;
        let stamp = io::wall().and_then(crate::display::calendar::capture_stamp);
        let date: &[u8] = if let Some(date) = stamp.as_ref() {
            date
        } else {
            fallback = padded::<20>(now());
            &fallback
        };
        for suffix in 0..1000 {
            let digits = padded::<3>(suffix);
            let mut name = [0; 48];
            let tail = b"-"
                .iter()
                .chain(&digits)
                .take(if suffix == 0 { 0 } else { 4 });
            for (dst, src) in name
                .iter_mut()
                .zip(b"capture-".iter().chain(date).chain(tail).chain(b".jsonl"))
            {
                *dst = *src;
            }
            let mut buf = [0; 64];
            let Some(path) = path(&mut buf, &name) else {
                return false;
            };
            if File::exists(path) {
                continue;
            }
            if self.open(name, path, 0) {
                return true;
            }
            super::health::error(c"cannot open capture log");
            return false;
        }
        super::health::error(c"capture filename space exhausted");
        false
    }
    #[inline(never)]
    pub(super) fn open_current(&mut self) -> bool {
        if self.file.is_some() {
            return true;
        }
        let Some(newest) = edge(true) else {
            return false;
        };
        if let Some(name) = newest {
            let mut buf = [0; 64];
            let Some(path) = path(&mut buf, &name) else {
                return false;
            };
            if let Ok(Some(n)) = File::stat(path) {
                if n < FILE_LIMIT && self.open(name, path, n) {
                    return true;
                }
            }
        }
        self.create()
    }
    #[inline(never)]
    pub(super) fn flush(&self, durable: bool) -> bool {
        let Some(file) = &self.file else { return true };
        let start = now();
        let ok = file.flush() && (!durable || file.durable());
        let elapsed = now().wrapping_sub(start);
        locked(|p| {
            p.last_flush = elapsed;
            p.max_flush = p.max_flush.max(elapsed)
        });
        if !ok {
            super::health::error(if durable {
                c"SD sync failed"
            } else {
                c"SD flush failed"
            })
        }
        ok
    }
    pub(super) fn close(&mut self) {
        self.flush(false);
        self.file = None;
    }
    #[cfg(any(feature = "machine-host", target_arch = "xtensa"))]
    pub(crate) fn set(&mut self, open: bool) {
        if open {
            self.open_current();
        } else {
            self.close()
        }
    }
    fn reserve(&mut self, n: u64) -> Option<&mut File> {
        if n > FILE_LIMIT {
            return None;
        }
        if self.bytes > FILE_LIMIT - n {
            self.close()
        }
        while over_limit(n) {
            self.close();
            if !prune() {
                return None;
            }
        }
        if self.file.is_none() && !self.create() {
            return None;
        }
        self.file.as_mut()
    }
    #[inline(never)]
    pub(super) fn capture(&mut self, scratch: &mut Arena, json: &mut Line, mounted: bool) -> bool {
        let Some(record) = scratch.pop() else {
            return false;
        };
        if !mounted {
            return true;
        }
        super::health::operation(c"capture-write");
        let Some((line, file)) = record
            .encode(json)
            .and_then(|line| Some((line, self.reserve(line.len() as u64)?)))
        else {
            super::health::error(c"capture log limit or encoder error");
            return true;
        };
        let start = now();
        let result = file.append(line);
        let elapsed = now().wrapping_sub(start);
        if let Err((n, errno, stream)) = result {
            super::failures::capture(&self.active, errno, stream, n, line.len(), elapsed);
            super::health::error(c"capture log write failed");
            return true;
        }
        self.bytes += line.len() as u64;
        locked(|p| {
            p.last_write = elapsed;
            p.max_write = p.max_write.max(elapsed);
            p.catalog.total = p.catalog.total.saturating_add(line.len() as u64);
        });
        let after = now();
        if after.wrapping_sub(self.last_catalog) >= 1_000_000 {
            refresh(scratch);
            self.last_catalog = after;
        }
        true
    }
    #[inline(never)]
    pub(super) fn range(&self, scratch: &mut Arena, mounted: bool) -> bool {
        let Some(request) = io::receive() else {
            return false;
        };
        super::health::operation(c"log-range");
        if !mounted {
            payload::error(request.job_id, b"storage is unavailable")
        } else if let Err(error) = self.read(scratch, &request) {
            payload::error(request.job_id, error.to_bytes())
        }
        true
    }
    #[inline(always)]
    fn read(&self, scratch: &mut Arena, request: &LogRequest) -> Result<(), &'static CStr> {
        let active = self.file.is_some() && self.active == request.name;
        if !self.flush(active) {
            return Err(if active {
                c"log sync failed"
            } else {
                c"log flush failed"
            });
        }
        if active {
            refresh(scratch)
        }
        let unavailable = c"log file unavailable";
        let seek = c"log range seek failed";
        let mut buf = [0; 64];
        let path = path(&mut buf, &request.name).ok_or(unavailable)?;
        let mut file = File::open(path, c"rb").ok().flatten().ok_or(unavailable)?;
        let size = File::stat(path).ok().flatten().ok_or(seek)?;
        if !file.seek(c_long::try_from(u64::from(request.offset)).map_err(|_| seek)?) {
            return Err(seek);
        }
        let n = size
            .saturating_sub(request.offset as u64)
            .min(request.length as u64);
        let data = file.read(n as usize)?;
        drop(file);
        let mut reply = JobDelivery::EMPTY;
        reply.length = data.as_ref().map_or(0, |b| b.bytes().len() as u32);
        reply.next_offset = request.offset.wrapping_add(reply.length);
        reply.eof = (reply.next_offset as u64 >= size) as u8;
        match payload::locked(|j| j.complete(request.job_id, &reply, data)) {
            Ok(old) | Err(old) => payload::release(old),
        }
        Ok(())
    }
}

pub(super) fn request(bytes: &[u8], offset: u32, length: u16) -> u32 {
    if length == 0
        || length as usize > LOG_PAGE_MAX
        || classify(bytes).is_none()
        || !io::available()
    {
        return 0;
    }
    let Some(name) = name(bytes) else { return 0 };
    if !locked(|p| {
        p.catalog
            .files
            .iter()
            .take(p.catalog.count)
            .any(|f| f.name == name)
    }) {
        return 0;
    }
    let (id, old) = payload::locked(|jobs| {
        let (id, old) = jobs.pending(2, 1);
        jobs.file(id, bytes);
        (id, old)
    });
    payload::release(old);
    let request = LogRequest {
        job_id: id,
        name,
        offset,
        length,
    };
    if !io::send(&request) {
        payload::error(id, b"log request queue is full")
    }
    id
}
