//! One bounded borrow per observation. Only copied values leave the
//! lock and no output reference points into the live authority.
use super::Update;
use crate::{
    ota::{
        record::read_hex,
        usb::{Authority, status},
    },
    snapshots::{UpdateDiagnostics, UploadStatus},
};
use core::mem::MaybeUninit;

unsafe extern "C" {
    fn coffee_slot_lock(enter: bool);
}

pub(super) fn critical<T>(f: impl FnOnce() -> T) -> T {
    // Only infallible bounded state changes. No driver or nested lock.
    unsafe { coffee_slot_lock(true) }
    let result = f();
    unsafe { coffee_slot_lock(false) }
    result
}
pub(in crate::ota) fn locked<T>(f: impl FnOnce(&mut Update) -> T) -> T {
    critical(|| unsafe { super::exclusive(f) })
}

pub(crate) fn display_present(id: &super::super::record::Id) {
    if super::super::record::valid_id(id) {
        locked(|s| s.present(id));
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_update_present(id: *const u8) {
    if let Some(id) = unsafe { super::read_id(id) } {
        display_present(id);
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_diagnostics(
    out: Option<&mut MaybeUninit<UpdateDiagnostics>>,
) -> bool {
    let Some(out) = out else { return false };
    locked(|s| {
        out.write(s.slots.diagnostics);
    });
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_usb_ota_poc_status(
    lookup: Option<&mut MaybeUninit<i32>>,
    record: Option<&mut MaybeUninit<Authority>>,
) -> bool {
    let (Some(lookup), Some(record)) = (lookup, record) else {
        return false;
    };
    lookup.write(locked(|s| s.slots.snapshot(Some(record))));
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn coffee_data_plane_ota_status(
    id: *const u8,
    out: Option<&mut MaybeUninit<UploadStatus>>,
) -> bool {
    let Some(out) = out else { return false };
    // An invalid nonempty query must still look up a specific image.
    // It may never silently select the active release.
    let key = if id.is_null() || unsafe { *id } == 0 {
        None
    } else {
        Some(unsafe { read_hex::<true>(id) }.unwrap_or(&[0; 65]))
    };
    status::observe(key, out)
}
