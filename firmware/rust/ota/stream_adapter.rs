use super::stream::{Body, Read};
use core::ffi::c_char;

static BODY: Body = Body::new();

#[unsafe(no_mangle)]
extern "C" fn coffee_body_begin(prefix: usize, total: u32) -> bool {
    BODY.begin(prefix, total)
}
unsafe extern "C" {
    safe fn coffee_body_io(op: u8, read: &mut Read, now: &mut u64) -> i32;
}

#[unsafe(no_mangle)]
extern "C" fn coffee_body_task(_: *mut core::ffi::c_void) {
    BODY.receive(|op, read, now| coffee_body_io(op, read, now))
}

#[unsafe(no_mangle)]
extern "C" fn coffee_body_wait() -> bool {
    BODY.wait()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_body_hold(slot: i32) -> bool {
    BODY.hold(slot)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_body_release() -> i32 {
    BODY.release()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_body_stop() -> i32 {
    BODY.stop()
}
#[unsafe(no_mangle)]
extern "C" fn coffee_body_finish() -> *const c_char {
    BODY.finish()
        .map_or(core::ptr::null(), |error| error.as_ptr())
}
