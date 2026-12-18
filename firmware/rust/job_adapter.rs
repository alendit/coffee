//! Sole raw boundary for PSRAM job payloads. A successful completion takes
//! the allocation from its producer. A rejected completion returns it to
//! that same caller. No borrowed view can survive the lock.
use super::jobs::Jobs;
use crate::snapshots::{Job, JobDelivery};
use core::{
    cell::UnsafeCell,
    ffi::c_char,
    mem::MaybeUninit,
    ptr::{self, NonNull},
    slice,
};

struct Directory(UnsafeCell<Jobs>);
// SAFETY: all exported operations that touch the directory require the
// caller to hold s_lock. Each borrow ends before returning to that caller.
// No entry calls back, allocates, frees or releases the lock.
unsafe impl Sync for Directory {}
static RECEIPTS: Directory = Directory(UnsafeCell::new(Jobs::EMPTY));

unsafe fn locked<T>(f: impl FnOnce(&mut Jobs) -> T) -> T {
    f(unsafe { &mut *RECEIPTS.0.get() })
}

// The caller lends a C string for this call. Do not scan beyond the
// maximum number of bytes that can be stored in this receipt.
unsafe fn prefix<'a>(p: *const c_char, limit: usize) -> &'a [u8] {
    let mut n = 0;
    while n < limit && unsafe { p.add(n).read() } != 0 {
        n += 1;
    }
    unsafe { slice::from_raw_parts(p.cast(), n) }
}

pub(super) struct Block {
    data: NonNull<u8>,
    len: usize,
}
impl Block {
    pub(super) fn copy_if_fits(&self, out: &mut [u8]) {
        if self.len <= out.len() {
            // The producer relinquished this PSRAM allocation on transfer.
            // The caller's exclusive output cannot overlap it.
            unsafe { ptr::copy_nonoverlapping(self.data.as_ptr(), out.as_mut_ptr(), self.len) }
        }
    }

    pub(super) fn bytes(&self) -> &[u8] {
        // Only a published block is readable. Its producer supplied exactly
        // this initialized prefix, and cannot modify or free it after transfer.
        unsafe { slice::from_raw_parts(self.data.as_ptr(), self.len) }
    }
}
fn release(block: Option<Block>) -> *mut u8 {
    block.map_or(ptr::null_mut(), |b| b.data.as_ptr())
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_counter(next: u32) {
    unsafe { locked(|jobs| jobs.set_counter(next)) }
}

// Update producers hold the same data-plane lock as the bindings. Release
// a replaced payload outside that lock, before entering the platform queue.
#[cfg(any(feature = "queue-host", target_arch = "xtensa"))]
pub(crate) unsafe fn reserve(kind: u8, state: u8) -> (u32, Option<NonNull<u8>>) {
    let (id, old) = unsafe { locked(|jobs| jobs.pending(kind, state)) };
    (id, old.map(|block| block.data))
}
#[cfg(any(feature = "queue-host", target_arch = "xtensa"))]
pub(crate) unsafe fn publish(id: u32, state: u8, error: Option<&[u8]>) {
    unsafe { locked(|jobs| jobs.status(id, state, error)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_begin(kind: u8, state: u8, retired: &mut *mut u8) -> u32 {
    let (id, old) = unsafe { locked(|jobs| jobs.pending(kind, state)) };
    *retired = release(old);
    id
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_status(id: u32, state: u8, error: *const c_char) {
    // Diagnostic strings are valid through this synchronous call.
    let bytes = if error.is_null() {
        None
    } else {
        Some(unsafe { prefix(error, 95) })
    };
    unsafe { locked(|jobs| jobs.status(id, state, bytes)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_file(id: u32, name: *const c_char) {
    if !name.is_null() {
        unsafe { locked(|jobs| jobs.file(id, prefix(name, 47))) }
    }
}
#[unsafe(no_mangle)]
extern "C" fn coffee_job_accepts(size: usize, limit: usize) -> bool {
    Jobs::accepts(size, limit)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_failed_copy(id: u32, too_large: bool) {
    unsafe { locked(|jobs| jobs.failed_copy(id, too_large)) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_complete(
    id: u32,
    r: &JobDelivery,
    data: *mut u8,
    retired: &mut *mut u8,
) -> bool {
    let block = NonNull::new(data).map(|data| Block {
        data,
        len: r.length as usize,
    });
    match unsafe { locked(|jobs| jobs.complete(id, r, block)) } {
        Ok(old) => {
            *retired = release(old);
            true
        }
        Err(_) => false, // unchanged allocation is still held by the producer
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_read(id: u32, out: Option<&mut MaybeUninit<Job>>) -> bool {
    let Some(out) = out else {
        return false;
    };
    unsafe {
        locked(|jobs| {
            jobs.read(id, || {
                // Zero directly into caller-provided output, including padding.
                // Job contains only fixed-width scalars and byte arrays.
                out.as_mut_ptr().write_bytes(0, 1);
                out.assume_init_mut()
            })
        })
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_job_page(
    id: u32,
    offset: u32,
    bytes: *mut u8,
    capacity: u16,
    len: *mut u16,
    total: *mut u16,
) -> bool {
    if id == 0
        || bytes.is_null()
        || len.is_null()
        || total.is_null()
        || capacity == 0
        || usize::from(capacity) > Job::EMPTY.bytes.len()
    {
        return false;
    }
    // The three exclusive outputs may be uninitialized on entry. Only the
    // requested prefix is writable, and the block stays pinned during copy.
    unsafe {
        len.write(0);
        total.write(0);
        locked(|jobs| {
            let Some((page, size)) = jobs.page(id, offset, usize::from(capacity)) else {
                return false;
            };
            ptr::copy_nonoverlapping(page.as_ptr(), bytes, page.len());
            len.write(page.len() as u16);
            total.write(size);
            true
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_target_read(
    brew: Option<&mut MaybeUninit<f32>>,
    steam: Option<&mut MaybeUninit<f32>>,
) -> bool {
    let (b, s, installed) = unsafe { locked(|jobs| jobs.targets.snapshot()) };
    if let Some(brew) = brew {
        brew.write(b);
    }
    if let Some(steam) = steam {
        steam.write(s);
    }
    installed
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_target_fallback(value: i32) -> *const c_char {
    unsafe { locked(|jobs| jobs.targets.fallback(value).as_ptr()) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_target_profile(
    temperature: f32,
    steam: bool,
    mirror: Option<&mut MaybeUninit<f32>>,
) -> bool {
    unsafe {
        locked(|jobs| {
            if jobs.targets.set(temperature, steam).is_none() {
                return false;
            }
            if let Some(mirror) = mirror {
                mirror.write(jobs.targets.snapshot().1);
            }
            true
        })
    }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_target_begin(
    temperature: f32,
    started: bool,
    retired: &mut *mut u8,
) -> u32 {
    let (id, old) = unsafe { locked(|jobs| jobs.set_target(temperature, started)) };
    *retired = release(old);
    id
}
