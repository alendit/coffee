//! Copy the authority and diagnostic snapshots under the data-plane lock.
use super::locked;
use crate::ota::usb::{Authority, Upload};
use core::mem::MaybeUninit;

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_diagnostics(
    out: &mut MaybeUninit<crate::snapshots::UpdateDiagnostics>,
) {
    unsafe {
        locked(|owner| {
            out.write(owner.slots.diagnostics);
        })
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_loaded(state: i32, record: Option<&Authority>) {
    unsafe { locked(|owner| owner.slots.load(state, record)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_slots(out: Option<&mut MaybeUninit<Authority>>) -> i32 {
    unsafe { locked(|owner| owner.slots.snapshot(out)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_receive_snapshot(
    upload: &mut Upload,
    durable: &mut u32,
    failed: &mut bool,
) -> bool {
    unsafe { locked(|owner| owner.usb.snapshot(upload, durable, failed)) }
}
