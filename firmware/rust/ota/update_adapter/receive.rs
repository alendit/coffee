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
use core::{mem::MaybeUninit, ptr::NonNull};

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_loaded(state: i32, record: Option<&Authority>) {
    unsafe { locked(|owner| owner.slots.load(state, record)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_slots(out: Option<&mut MaybeUninit<Authority>>) -> i32 {
    unsafe { locked(|owner| owner.slots.snapshot(out)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_claim(req: &mut Request, block: *mut u8) -> bool {
    unsafe { locked(|owner| owner.claim(req, NonNull::new(block).map(Buffer))) }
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
    out: Option<&mut MaybeUninit<Authority>>,
) -> u8 {
    unsafe { locked(|owner| owner.poll(req, wait, stats, out)) }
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
unsafe extern "C" fn coffee_receive_reserve(req: &Request) -> bool {
    unsafe { locked(|owner| owner.reserve_control(req)) }
}
