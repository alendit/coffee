//! Only the binding exposes a PSRAM address. A nonzero lease on a
//! failed begin lets USB explicitly cancel an acknowledged late open.
use super::{RECEIVE_BEGIN, image, read_id};
use crate::{
    ota::usb::{Authority, sender},
    snapshots::ReceiveStats,
};
use core::{mem::MaybeUninit, ptr};

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_receive_begin(
    size: u32,
    sha: *const u8,
    release: *const u8,
    off: bool,
    fail: bool,
    buffer: Option<&mut MaybeUninit<*mut u8>>,
    lease: Option<&mut MaybeUninit<u32>>,
    slot: Option<&mut MaybeUninit<u8>>,
    generation: Option<&mut MaybeUninit<u32>>,
) -> bool {
    let (Some(buffer), Some(lease), Some(slot), Some(generation)) =
        (buffer, lease, slot, generation)
    else {
        return false;
    };
    let Some(mut req) = (unsafe { image(RECEIVE_BEGIN, size, sha, release) }) else {
        return false;
    };
    req.machine_off = off.into();
    req.fail_candidate_boot = fail.into();
    buffer.write(ptr::null_mut());
    let loan = sender::begin(&mut req);
    lease.write(req.poc_lease);
    let Some(loan) = loan else { return false };
    buffer.write(loan.address());
    slot.write(req.poc_target_slot);
    generation.write(req.expected_generation);
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_http_receive_begin(
    off: bool,
    size: u32,
    sha: *const u8,
    release: *const u8,
) -> bool {
    let Some(mut req) = (unsafe { image(RECEIVE_BEGIN, size, sha, release) }) else {
        return false;
    };
    req.machine_off = off.into();
    req.poc_http = 1;
    sender::begin(&mut req).is_some()
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_receive_write(
    lease: u32,
    length: u32,
    out: Option<&mut MaybeUninit<u32>>,
) -> bool {
    let Some(out) = out else { return false };
    let Some(offset) = sender::write(lease, length) else {
        return false;
    };
    out.write(offset);
    true
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_receive_finish(
    lease: u32,
    stats: Option<&mut MaybeUninit<ReceiveStats>>,
    out: Option<&mut MaybeUninit<Authority>>,
) -> bool {
    let (Some(stats), Some(out)) = (stats, out) else {
        return false;
    };
    sender::close(lease, false, Some(stats), Some(out))
}
#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_usb_ota_poc_receive_abort(lease: u32) -> bool {
    sender::close(lease, true, None, None)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_http_receive_complete(id: *const u8) -> bool {
    unsafe { read_id(id) }.is_some_and(|id| sender::http(id, false))
}
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_http_receive_abort(id: *const u8) -> bool {
    unsafe { read_id(id) }.is_some_and(|id| sender::http(id, true))
}
