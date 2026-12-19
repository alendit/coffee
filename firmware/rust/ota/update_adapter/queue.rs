//! Synchronous queue operations and ID decoding. Only copied values
//! cross the queue. The caller lends a prefix just through admission.
pub(in crate::ota) use super::view::locked;
use super::{Update, view::critical};
use crate::{
    job_adapter,
    ota::{dispatch, record::read_id, update::*},
    snapshots::UpdateRequest as Request,
};
use core::{ffi::CStr, ptr::NonNull};
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
mod receive;

unsafe extern "C" {
    safe fn coffee_slot_clock() -> u64;
    fn coffee_slot_free(block: NonNull<u8>);
    safe fn coffee_queue_available() -> bool;
    fn coffee_queue_send(req: &Request, ms: u32) -> bool;
    #[cfg(any(feature = "update-host", target_arch = "xtensa"))]
    safe fn coffee_queue_pause();
}

pub(in crate::ota) fn with_activity<T>(f: impl FnOnce(&mut Update, u64) -> T) -> T {
    // The update authority and UART observation use the same lock.
    locked(|owner| {
        f(owner, unsafe {
            crate::inbox_adapter::coffee_uart_activity_locked()
        })
    })
}
pub(in crate::ota) fn clock() -> u64 {
    coffee_slot_clock()
}
pub(in crate::ota) fn job(kind: u8) -> u32 {
    let (id, old) = critical(|| unsafe { job_adapter::reserve(kind, 1) });
    if let Some(block) = old {
        unsafe { coffee_slot_free(block) }
    }
    id
}
pub(in crate::ota) fn publish_job(id: u32, state: u8, error: Option<&CStr>) {
    critical(|| unsafe { job_adapter::publish(id, state, error.map(CStr::to_bytes)) });
}
pub(in crate::ota) fn available() -> bool {
    coffee_queue_available()
}
pub(in crate::ota) fn send(req: &Request, ms: u32) -> bool {
    unsafe { coffee_queue_send(req, ms) }
}
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(in crate::ota) fn pause() {
    coffee_queue_pause()
}

// Fill the caller's single descriptor in place. A retry may borrow
// another descriptor while the outer admission frame remains live.
unsafe fn image(
    req: &mut Request,
    kind: u8,
    size: u32,
    sha: *const u8,
    release: *const u8,
) -> Option<()> {
    req.kind = kind;
    req.size_bytes = size;
    req.sha256 = *unsafe { read_id(sha) }?;
    req.release_id = *unsafe { read_id(release) }?;
    Some(())
}
unsafe fn stage(kind: u8, id: *const u8, size: u32, sha: *const u8, release: *const u8) -> u32 {
    let Some(tx) = (unsafe { read_id(id) }) else {
        return 0;
    };
    let mut req = Request::EMPTY;
    let Some(()) = (unsafe { image(&mut req, kind, size, sha, release) }) else {
        return 0;
    };
    req.transaction_id = *tx;
    dispatch::submit(&mut req, &[])
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_upload_begin(
    id: *const u8,
    size: u32,
    sha: *const u8,
    release: *const u8,
) -> u32 {
    unsafe { stage(BEGIN, id, size, sha, release) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_candidate_restore(
    id: *const u8,
    size: u32,
    sha: *const u8,
    release: *const u8,
) -> u32 {
    unsafe { stage(RESTORE, id, size, sha, release) }
}

unsafe fn stream(
    kind: u8,
    id: *const u8,
    offset: u32,
    socket: i32,
    data: *const u8,
    len: u16,
    length: u32,
) -> u32 {
    let Some(tx) = (unsafe { read_id(id) }) else {
        return 0;
    };
    let prefix = if len == 0 {
        &[][..]
    } else if len > 512 || data.is_null() {
        return 0;
    } else {
        unsafe { core::slice::from_raw_parts(data, usize::from(len)) }
    };
    let mut req = Request::EMPTY;
    req.kind = kind;
    req.transaction_id = *tx;
    req.offset = offset;
    req.length = length;
    req.socket_fd = socket;
    req.prefix_length = len;
    req.poc_http = u8::from(kind == RECEIVE_STREAM);
    dispatch::submit(&mut req, prefix)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_upload_stream(
    id: *const u8,
    offset: u32,
    socket: i32,
    data: *const u8,
    len: u16,
    length: u32,
) -> u32 {
    unsafe { stream(STREAM, id, offset, socket, data, len, length) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_http_receive_stream(
    id: *const u8,
    offset: u32,
    socket: i32,
    data: *const u8,
    len: u16,
    length: u32,
) -> u32 {
    unsafe { stream(RECEIVE_STREAM, id, offset, socket, data, len, length) }
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_upload_complete(id: *const u8) -> u32 {
    let Some(tx) = (unsafe { read_id(id) }) else {
        return 0;
    };
    let mut req = Request::EMPTY;
    req.kind = COMPLETE;
    req.transaction_id = *tx;
    dispatch::submit(&mut req, &[])
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_activate(id: *const u8, off: bool) -> u32 {
    let Some(tx) = (unsafe { read_id(id) }) else {
        return 0;
    };
    let mut req = Request::EMPTY;
    req.kind = ACTIVATE;
    req.machine_off = off.into();
    req.transaction_id = *tx;
    dispatch::submit(&mut req, &[])
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_confirm_boot(release: *const u8) -> u32 {
    let Some(id) = (unsafe { read_id(release) }) else {
        return 0;
    };
    let mut req = Request::EMPTY;
    req.kind = CONFIRM;
    req.release_id = *id;
    dispatch::submit(&mut req, &[])
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_provision(
    off: bool,
    size: u32,
    sha: *const u8,
    release: *const u8,
) -> u32 {
    let mut req = Request::EMPTY;
    let Some(()) = (unsafe { image(&mut req, SLOT_PROVISION, size, sha, release) }) else {
        return 0;
    };
    req.machine_off = off.into();
    dispatch::control(&mut req)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_activate_expected(
    off: bool,
    generation: u32,
    slot: u8,
    size: u32,
    sha: *const u8,
    release: *const u8,
) -> u32 {
    let mut req = Request::EMPTY;
    let Some(()) = (unsafe { image(&mut req, SLOT_ACTIVATE, size, sha, release) }) else {
        return 0;
    };
    req.machine_off = off.into();
    req.expected_generation = generation;
    req.poc_target_slot = slot;
    dispatch::control(&mut req)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_usb_ota_poc_activate(off: bool) -> u32 {
    let mut req = Request::EMPTY;
    req.machine_off = off.into();
    if !locked(|s| s.slots.present().is_some_and(|r| r.activation(&mut req))) {
        return 0;
    }
    dispatch::control(&mut req)
}
