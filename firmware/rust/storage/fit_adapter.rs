//! Synchronous loans of the storage task's PSRAM. Between pages the
//! session holds only a reservation, never a reference into a C object.
use super::{database::Handle, fit::Calibration, sqlite_adapter::Store};
use crate::{recorder::constants::THERMAL_CLOSE, snapshots::ShotEvent};
const _: () = {
    assert!(size_of::<Calibration>() <= super::fit::QUERY_BYTES);
    assert!(align_of::<Calibration>() <= align_of::<u64>());
};

#[inline(never)]
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn coffee_db_fit_begin(
    owner: Handle,
    slot: *mut Calibration,
    bytes: usize,
    event: &ShotEvent,
) -> bool {
    let (Some(mut db), Some(close)) = (Store::client(owner), event.thermal_sample()) else {
        return false;
    };
    if close.phase != THERMAL_CLOSE
        || slot.is_null()
        || !slot.is_aligned()
        || bytes < size_of::<Calibration>()
        || !db.reserve_fit(slot.addr())
    {
        return false;
    }
    // SAFETY: the owner supplies the exclusive query arena. Calibration
    // and its trials contain only numbers and arrays. Zero every byte
    // once before constructing the first reference.
    unsafe {
        slot.write_bytes(0, 1);
        (*slot).begin(&event.start, close.close_reason);
    }
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_fit_pending(owner: Handle) -> bool {
    Store::client(owner).and_then(|db| db.fit_slot()).is_some()
}

// Zero means the write committed. A negative result means deferred,
// cancelled or unavailable. Positive values are SQLite errors.
#[inline(never)]
#[unsafe(no_mangle)]
pub(in crate::storage) unsafe extern "C" fn coffee_db_fit_next(
    owner: Handle,
    slot: *mut Calibration,
) -> i32 {
    let Some(mut db) = Store::client(owner) else {
        return -1;
    };
    if db.fit_slot() != Some(slot.addr()) {
        return -1;
    }
    // SAFETY: this is the same task and arena as begin. Competing
    // queries cannot enter until this step releases the reservation.
    unsafe { &mut *slot }.step(&mut db)
}
