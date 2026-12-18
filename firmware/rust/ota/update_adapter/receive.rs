//! Only the IDF adapter dereferences the PSRAM pointer. The allocation
//! moves into the owner on admission. On send refusal the sender takes it
//! back. Otherwise only the serial storage task can take it out for free.
//! All calls are bounded borrows under the data-plane lock.
use super::{Buffer, UpdateRequest as Request, locked};
use crate::{
    ota::{
        record::read_hex,
        usb::{Authority, Upload},
    },
    snapshots::ReceiveStats,
};
use core::ptr::NonNull;

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_control(claim: bool) -> bool {
    unsafe { locked(|owner| (!claim || !owner.busy()) && owner.usb.control(claim)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_storage(claim: bool) -> bool {
    unsafe { locked(|owner| (!claim || !owner.busy()) && owner.usb.reserve(claim)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_claim(
    req: &mut Request,
    block: *mut u8,
    current: Option<&Authority>,
) -> bool {
    unsafe { locked(|owner| owner.claim(req, NonNull::new(block).map(Buffer), current)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_refused(req: &Request) {
    unsafe { locked(|owner| owner.usb.refused(req)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_poll(
    req: &mut Request,
    wait: u64,
    stats: Option<&mut ReceiveStats>,
) -> u8 {
    unsafe { locked(|owner| owner.usb.poll(req, wait, stats)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_http(id: *const u8, abort: bool) -> u32 {
    unsafe { locked(|owner| read_hex::<true>(id).map_or(0, |id| owner.usb.http_id(id, abort))) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_stream(req: &mut Request) -> bool {
    unsafe { locked(|owner| owner.stream(req)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_synced(lease: u32, failed: bool) {
    unsafe { locked(|owner| owner.synced_usb(lease, failed)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_snapshot(
    upload: &mut Upload,
    durable: &mut u32,
    failed: &mut bool,
) -> bool {
    unsafe { locked(|owner| owner.usb.snapshot(upload, durable, failed)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_reserve(
    req: &Request,
    present: Option<&Authority>,
    absent: bool,
) -> bool {
    unsafe { locked(|owner| owner.reserve_control(req, present, absent)) }
}
