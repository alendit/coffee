//! One NVS authority for the main and recovery images. Only absence
//! of the namespace or key before a read permits journal fallback.
#![forbid(unsafe_code)]
use super::{Authority, coffee_usb_ota_poc_record_valid, nvs_adapter::Namespace};
#[cfg(any(
    feature = "watch-host",
    feature = "boot-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
use super::{authority::Lookup, nvs_adapter::Error};
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
use crate::snapshots::RecoveryProfile;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
use crate::snapshots::UpdateDiagnostics;
use core::ffi::CStr;
const STORE: &CStr = c"coffee_usb_poc";
const RECORD: &CStr = c"slots";
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
const DIAG: &CStr = c"usb_poc_diag";
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
const PROFILE: &CStr = c"copy_profile";

#[inline(never)]
#[cfg(any(
    feature = "watch-host",
    feature = "boot-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
pub(in crate::ota) fn load(out: &mut Authority) -> Lookup {
    let source = match Namespace::<false>::open(STORE) {
        Ok(source) => source,
        Err(Error::Missing) => return Lookup::Absent,
        Err(_) => return Lookup::Error,
    };
    match source.size(RECORD) {
        Err(Error::Missing) => return Lookup::Absent,
        Err(Error::WrongType) => return Lookup::Corrupt,
        Err(Error::Io) => return Lookup::Error,
        Ok(n) if n != size_of::<Authority>() => return Lookup::Corrupt,
        _ => {}
    }
    let count = source.authority(RECORD, out);
    drop(source);
    // Disappearance after the successful probe is an I/O failure.
    match count {
        Err(_) => Lookup::Error,
        Ok(n) if n == size_of::<Authority>() && coffee_usb_ota_poc_record_valid(Some(out)) => {
            Lookup::Present
        }
        _ => {
            *out = Authority::EMPTY;
            Lookup::Corrupt
        }
    }
}
#[inline(never)]
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
pub(in crate::ota) fn persist(next: &Authority) -> bool {
    if !coffee_usb_ota_poc_record_valid(Some(next)) {
        return false;
    }
    let Ok(mut dest) = Namespace::<true>::open(STORE) else {
        return false;
    };
    dest.authority(RECORD, next) && dest.commit()
}

#[inline(never)]
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
pub(in crate::ota) fn measure(name: &'static CStr, time: u64) {
    if name.to_bytes().len() > 15 {
        return;
    }
    let Ok(mut dest) = Namespace::<true>::open(DIAG) else {
        return;
    };
    if dest.counter(name, time) {
        dest.commit();
    }
}
#[cfg(any(
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
fn valid(profile: &RecoveryProfile) -> bool {
    profile.version == 1
        && usize::from(profile.record_bytes) == size_of::<RecoveryProfile>()
        && profile.valid == 1
        && profile.reserved == 0
        && profile.source_slot < 2
}
#[inline(never)]
#[cfg(any(feature = "recovery-host", target_arch = "xtensa"))]
pub(super) fn profile(report: &RecoveryProfile) {
    if !valid(report) {
        return;
    }
    let Ok(mut dest) = Namespace::<true>::open(DIAG) else {
        return;
    };
    if dest.profile(PROFILE, report) {
        dest.commit();
    }
}

#[inline(never)]
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) fn diagnostics(out: &mut UpdateDiagnostics) {
    *out = UpdateDiagnostics::EMPTY;
    let Ok(source) = Namespace::<false>::open(DIAG) else {
        return;
    };
    let fields = [
        (c"rec_entry_us", &mut out.recovery_entry_us),
        (c"rec_mount_us", &mut out.recovery_mount_us),
        (c"rec_copy_us", &mut out.recovery_copy_us),
        (c"rec_select_us", &mut out.recovery_select_us),
        (c"main_health_us", &mut out.main_health_us),
    ];
    for (index, (key, field)) in fields.into_iter().enumerate() {
        if let Some(value) = source.counter(key) {
            out.present_mask |= 1 << index;
            *field = value;
        }
    }
    let profile = &mut out.recovery_profile;
    if source.profile(PROFILE, profile) != Some(size_of::<RecoveryProfile>()) || !valid(profile) {
        *profile = RecoveryProfile::EMPTY;
    }
}
