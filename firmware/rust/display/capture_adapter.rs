//! Synchronous workspace and panel bindings. Capture state is protected by
//! the existing mutex. Pixels have a single owner, even outside that mutex.
use super::capture::{Capture, Id, Pixels, Result, Status, valid};
use super::rotation::{Geometry, PIXEL_BYTES};
use core::{
    cell::UnsafeCell,
    ffi::{c_char, c_void},
    mem::MaybeUninit,
    ptr,
};

unsafe extern "C" {
    fn coffee_display_capture_lock(wait_ms: u32) -> bool;
    fn coffee_display_capture_unlock();
    fn coffee_display_capture_runtime(expected: *const c_char) -> bool;
    fn coffee_display_geometry_snapshot(out: *mut Geometry);
    fn coffee_display_capture_alloc() -> *mut [u8; PIXEL_BYTES];
    fn coffee_display_capture_rgb(canvas: *mut c_void, g: *const Geometry, pixels: *mut u8)
    -> bool;
    fn coffee_display_capture_clock() -> u64;
}

struct Shared(UnsafeCell<Capture>);
// SAFETY: all accesses hold the capture mutex. The one in-flight job
// takes the buffer out of the slot before unlocking for allocation or I/O.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(Capture::NEW));

const TRY: u32 = 0;
const WAIT: u32 = u32::MAX;
const ROTATION_WAIT_MS: u32 = 20;

fn locked<T>(wait_ms: u32, action: impl FnOnce(&mut Capture) -> T) -> Option<T> {
    if !unsafe { coffee_display_capture_lock(wait_ms) } {
        return None;
    }
    let value = action(unsafe { &mut *STATE.0.get() });
    unsafe { coffee_display_capture_unlock() };
    Some(value)
}

pub(super) fn geometry() -> Geometry {
    let mut out = MaybeUninit::uninit();
    unsafe {
        coffee_display_geometry_snapshot(out.as_mut_ptr());
        out.assume_init()
    }
}

// Read at most a complete identifier and terminator. Short C strings
// stop at their first NUL, even if they end at a page boundary.
unsafe fn identifier(input: *const u8) -> Option<Id> {
    if input.is_null() {
        return None;
    }
    let mut id = [0; 33];
    for (i, dst) in id.iter_mut().enumerate() {
        *dst = unsafe { input.add(i).read() };
        if *dst == 0 {
            break;
        }
    }
    valid(&id).then_some(id)
}

unsafe fn access(
    id: *const u8,
    runtime: *const c_char,
    action: impl FnOnce(&mut Capture, &Id) -> Result,
) -> Result {
    let Some(id) = (unsafe { identifier(id) }) else {
        return Result::InvalidId;
    };
    if runtime.is_null() || !unsafe { coffee_display_capture_runtime(runtime) } {
        return Result::InvalidRuntime;
    }
    locked(TRY, |s| action(s, &id)).unwrap_or(Result::Busy)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_display_capture_request(
    id: *const u8,
    runtime: *const c_char,
    out: Option<&mut MaybeUninit<Status>>,
) -> Result {
    let Some(out) = out else {
        return Result::InvalidId;
    };
    unsafe {
        access(id, runtime, |s, id| {
            let code = s.request(id, geometry());
            if code == Result::Ok {
                out.write(s.status());
            }
            code
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_display_capture_status(
    id: *const u8,
    runtime: *const c_char,
    out: Option<&mut MaybeUninit<Status>>,
) -> Result {
    let Some(out) = out else {
        return Result::InvalidId;
    };
    unsafe {
        access(id, runtime, |s, id| {
            let code = s.inspect(id);
            if code == Result::Ok {
                out.write(s.status());
            }
            code
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_display_capture_read(
    id: *const u8,
    runtime: *const c_char,
    offset: u32,
    length: u16,
    output: *mut u8,
    out: Option<&mut MaybeUninit<Status>>,
) -> Result {
    let Some(out) = out else {
        return Result::InvalidId;
    };
    if output.is_null() {
        return Result::InvalidId;
    }
    unsafe {
        access(id, runtime, |s, id| {
            let bytes = match s.read(id, offset as usize, usize::from(length)) {
                Ok(bytes) => bytes,
                Err(code) => return code,
            };
            // The caller supplies a distinct output buffer of length bytes.
            ptr::copy_nonoverlapping(bytes.as_ptr(), output, bytes.len());
            out.write(s.status());
            Result::Ok
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_display_capture_release(
    id: *const u8,
    runtime: *const c_char,
) -> Result {
    unsafe { access(id, runtime, Capture::release) }
}

#[inline(never)]
pub(super) fn activate() {
    locked(WAIT, |state| state.open(true));
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) fn reset() {
    locked(WAIT, |state| state.open(false));
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_capture_open_locked(ready: bool) {
    unsafe { (&mut *STATE.0.get()).open(ready) }
}

// The panel can wait for an in-flight reader after a presentation. A
// rotation instead has a short deadline. Geometry is rechecked on copy
// even if a contended mutex prevented immediate invalidation.
#[inline(never)]
#[cfg_attr(
    not(target_arch = "xtensa"),
    unsafe(export_name = "coffee_display_capture_present")
)]
pub(super) extern "C" fn present(time: u64) {
    locked(WAIT, |state| state.present(time));
}

#[inline(never)]
#[cfg_attr(
    not(target_arch = "xtensa"),
    unsafe(export_name = "coffee_display_capture_rotate")
)]
pub(super) extern "C" fn rotate(generation: u32) {
    locked(ROTATION_WAIT_MS, |state| state.rotate(generation));
}

fn allocate() -> Option<Pixels> {
    // The PSRAM driver returns a fresh, zeroed permanent RGB buffer.
    unsafe { coffee_display_capture_alloc().as_mut() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_capture_service(canvas: *mut c_void, awake: bool) {
    let Some(Some(mut job)) = locked(TRY, Capture::begin) else {
        return;
    };
    if job.pixels.is_none() {
        job.pixels = allocate();
    }
    let current = geometry();
    let copied = job.target(current).is_some_and(|pixels| {
        // The panel task is the only canvas writer. The synchronous read
        // does not retain either pointer or overlap another buffer loan.
        unsafe { coffee_display_capture_rgb(canvas, &current, pixels.as_mut_ptr()) }
    });
    let time = unsafe { coffee_display_capture_clock() };
    locked(WAIT, |s| s.finish(job, current, copied, time, awake));
}
