//! Synchronous loans of the storage task's PSRAM. Between pages the
//! session holds only a reservation, never a reference into a C object.
use super::{database::Handle, fit::Calibration, sqlite_adapter::Store};
use crate::{recorder::constants::THERMAL_CLOSE, snapshots::ShotEvent};
const _: () = {
    assert!(size_of::<Calibration>() <= super::learning::QUERY_BYTES);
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

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_fit_pending(owner: Handle) -> bool {
    Store::client(owner).and_then(|db| db.fit_slot()).is_some()
}

// 0 publishes the committed receipt. A negative result means that
// nothing should be published. Positive values are SQLite errors.
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_db_fit_next(
    owner: Handle,
    slot: *mut Calibration,
    reset_pending: bool,
) -> i32 {
    let Some(mut db) = Store::client(owner) else {
        return -1;
    };
    if db.fit_slot() != Some(slot.addr()) {
        return -1;
    }
    let result = if reset_pending {
        -1
    } else {
        // SAFETY: same task and reservation as begin. No query may enter
        // while the slot is reserved. The borrow ends before publication.
        match unsafe { &mut *slot }.advance(&mut db) {
            Ok(false) => return -1,
            Ok(true) => 0,
            Err(rc) => rc,
        }
    };
    db.finish_fit();
    result
}
