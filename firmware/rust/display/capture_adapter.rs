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
    fn coffee_display_capture_lock(wait: bool) -> bool;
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

fn locked<T>(wait: bool, action: impl FnOnce(&mut Capture) -> T) -> Option<T> {
    if !unsafe { coffee_display_capture_lock(wait) } {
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
    locked(false, |s| action(s, &id)).unwrap_or(Result::Busy)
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

// These three short publications run under the capture mutex in the panel
// adapter, preserving its original wait budget on rotation.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_capture_open_locked(ready: bool) {
    unsafe { (&mut *STATE.0.get()).open(ready) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_capture_present_locked(time: u64) {
    unsafe { (&mut *STATE.0.get()).present(time) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_capture_rotate_locked(generation: u32) {
    unsafe { (&mut *STATE.0.get()).rotate(generation) }
}

fn allocate() -> Option<Pixels> {
    // The PSRAM driver returns a fresh, zeroed permanent RGB buffer.
    unsafe { coffee_display_capture_alloc().as_mut() }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_display_capture_service(canvas: *mut c_void, awake: bool) {
    let Some(Some(mut job)) = locked(false, Capture::begin) else {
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
    locked(true, |s| s.finish(job, current, copied, time, awake));
}
