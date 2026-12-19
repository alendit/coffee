//! Two-slot USB update authority. Persist a known-good descriptor before
//! truncating the other slot and persist Pending before erasing the main app.
//! No receipt from the device can promote an unverified upload.
#[cfg(not(target_arch = "xtensa"))]
use super::record::read_hex;
use super::record::{Id, MAX_IMAGE, crc32};
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;
use core::mem::offset_of;
#[cfg_attr(
    not(any(feature = "update-host", target_arch = "xtensa")),
    allow(dead_code)
)]
pub(super) mod authority;
#[cfg_attr(
    not(any(feature = "update-host", target_arch = "xtensa")),
    allow(dead_code)
)]
mod install;
#[cfg(any(
    feature = "watch-host",
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
pub(super) mod nvs;
#[cfg(any(
    feature = "watch-host",
    feature = "recovery-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
mod nvs_adapter;
#[cfg_attr(
    not(any(feature = "update-host", target_arch = "xtensa")),
    allow(dead_code)
)]
pub(super) mod receive;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) mod sender;
#[cfg(any(feature = "status-host", target_arch = "xtensa"))]
pub(super) mod status;
pub(super) mod trial;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) mod wire;
#[cfg(any(feature = "update-host", target_arch = "xtensa"))]
pub(super) mod worker;

const GOOD: u8 = 1;
const READY: u8 = 2;
const PENDING: u8 = 3;
const ROLLBACK: u8 = 4;
const MAGIC: [u8; 8] = *b"CFSLOT01";
const VERSION: [u8; 2] = 1u16.to_le_bytes();
const LENGTH: [u8; 2] = (size_of::<Authority>() as u16).to_le_bytes();

#[repr(C)]
#[derive(Clone, Copy)]
struct Slot {
    size: [u8; 4],
    digest: Id,
    release: Id,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Authority {
    magic: [u8; 8],
    version: [u8; 2],
    length: [u8; 2],
    generation: [u8; 4],
    state: u8,
    good: u8,
    fail_boot: u8,
    reserved: u8,
    slots: [Slot; 2],
    crc: [u8; 4],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Upload {
    size: u32,
    digest: Id,
    release: Id,
    target: u8,
    fail_boot: u8,
}

const _: () = {
    assert!(size_of::<Upload>() == 136);
    assert!(align_of::<Authority>() == 1);
    assert!(size_of::<Authority>() == 292);
    assert!(offset_of!(Authority, crc) == 288);
};

fn valid_id(id: &Id) -> bool {
    id[64] == 0 && id[..64].iter().all(u8::is_ascii_hexdigit)
}

impl Slot {
    const EMPTY: Self = Self {
        size: [0; 4],
        digest: [0; 65],
        release: [0; 65],
    };

    fn empty(&self) -> bool {
        self.size == [0; 4] && self.digest[0] == 0 && self.release[0] == 0
    }

    fn valid(&self) -> bool {
        (1..=MAX_IMAGE).contains(&u32::from_le_bytes(self.size))
            && valid_id(&self.digest)
            && valid_id(&self.release)
    }
}

impl Authority {
    fn crc(&self) -> u32 {
        // Wire record has initialized bytes only and no padding.
        let bytes: &[u8; 292] = unsafe { &*core::ptr::from_ref(self).cast() };
        crc32(&bytes[..offset_of!(Authority, crc)])
    }

    fn seal(&mut self) {
        self.magic = MAGIC;
        self.version = VERSION;
        self.length = LENGTH;
        self.reserved = 0;
        self.crc = self.crc().to_le_bytes();
    }

    fn generation(&self) -> u32 {
        u32::from_le_bytes(self.generation)
    }
    fn good_index(&self) -> usize {
        usize::from(self.good & 1)
    }
    fn alternate(&self) -> usize {
        self.good_index() ^ 1
    }

    fn valid(&self) -> bool {
        if self.magic != MAGIC
            || self.version != VERSION
            || self.length != LENGTH
            || self.generation() == 0
            || self.good > 1
            || self.fail_boot > 1
            || self.reserved != 0
            || self.crc != self.crc().to_le_bytes()
            || !self.slots[self.good_index()].valid()
        {
            return false;
        }
        let other = &self.slots[self.alternate()];
        match self.state {
            GOOD => self.fail_boot == 0 && (other.empty() || other.valid()),
            READY | PENDING => other.valid(),
            ROLLBACK => self.fail_boot == 0 && other.valid(),
            _ => false,
        }
    }

    fn advance(&mut self, state: u8) -> bool {
        let Some(next) = self.generation().checked_add(1) else {
            return false;
        };
        self.state = state;
        self.generation = next.to_le_bytes();
        if matches!(state, GOOD | ROLLBACK) {
            self.fail_boot = 0;
        }
        self.seal();
        true
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_usb_ota_poc_record_valid(record: Option<&Authority>) -> bool {
    record.is_some_and(Authority::valid)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_record_init(
    out: Option<&mut MaybeUninit<Authority>>,
    size: u32,
    digest: *const u8,
    release: *const u8,
) -> bool {
    let Some(out) = out else {
        return false;
    };
    let record = out.write(Authority::EMPTY);
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    record.initial(size, digest, release)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_begin_upload(
    record: Option<&mut Authority>,
    size: u32,
    digest: *const u8,
    release: *const u8,
    fail: bool,
    out: Option<&mut MaybeUninit<Upload>>,
) -> bool {
    let (Some(r), Some(out)) = (record, out) else {
        return false;
    };
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    let Some(value) = r.begin(size, digest, release, fail) else {
        return false;
    };
    out.write(value);
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_finish_upload(
    record: Option<&mut Authority>,
    upload: Option<&Upload>,
    size: u32,
    digest: *const u8,
    release: *const u8,
) -> bool {
    let (Some(r), Some(up)) = (record, upload) else {
        return false;
    };
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    r.finish(up, size, digest, release)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_candidate_matches(
    record: Option<&Authority>,
    generation: u32,
    slot: u8,
    size: u32,
    digest: *const u8,
    release: *const u8,
) -> bool {
    let Some(r) = record else {
        return false;
    };
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    r.candidate(generation, slot, size, digest, release)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_trial_slot(
    record: Option<&Authority>,
    main: bool,
    release: *const u8,
) -> i32 {
    let Some(record) = record else {
        return -1;
    };
    trial::candidate(record, main, unsafe { read_hex::<true>(release) })
        .map_or(-1, |(slot, _)| slot as i32)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_runtime_release_matches(
    command: *const u8,
    embedded: *const u8,
) -> bool {
    unsafe { read_hex::<true>(command).is_some_and(|id| Some(id) == read_hex::<true>(embedded)) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_usb_ota_poc_should_hold_candidate_boot(
    record: Option<&Authority>,
    main: bool,
    pending: bool,
) -> bool {
    record.is_some_and(|r| trial::hold(r, main, pending))
}

#[repr(i32)]
pub enum Confirmation {
    Reject = 0,
    Valid = 1,
    Promote = 2,
    Rollback = 3,
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_confirm(
    record: Option<&Authority>,
    embedded: *const u8,
    out: Option<&mut MaybeUninit<Authority>>,
) -> Confirmation {
    use Confirmation::*;
    let (Some(r), Some(out)) = (record, out) else {
        return Reject;
    };
    if !r.valid() {
        return Reject;
    }
    let Some(release) = (unsafe { read_hex::<true>(embedded) }) else {
        return Reject;
    };
    out.write(*r).confirm(release)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_confirm_for_command(
    record: Option<&Authority>,
    command: *const u8,
    embedded: *const u8,
    out: Option<&mut MaybeUninit<Authority>>,
) -> Confirmation {
    if !unsafe { coffee_usb_ota_poc_runtime_release_matches(command, embedded) } {
        return Confirmation::Reject;
    }
    unsafe { coffee_usb_ota_poc_confirm(record, embedded, out) }
}

#[cfg(not(target_arch = "xtensa"))]
mod witness {
    use super::*;
    #[unsafe(no_mangle)]
    pub extern "C" fn coffee_usb_ota_poc_crc32(record: Option<&Authority>) -> u32 {
        record.map_or(0, Authority::crc)
    }
    #[unsafe(no_mangle)]
    pub extern "C" fn coffee_usb_ota_poc_seal(record: Option<&mut Authority>) {
        if let Some(r) = record {
            r.seal();
        }
    }
    #[unsafe(no_mangle)]
    pub extern "C" fn coffee_usb_ota_poc_prepare_activation(
        record: Option<&mut Authority>,
    ) -> bool {
        record.is_some_and(|r| r.valid() && r.state == READY && r.advance(PENDING))
    }
}

#[cfg(any(feature = "recovery-host", target_arch = "xtensa"))]
mod flash;
pub(super) mod recover;
pub(super) mod recover_adapter;

#[cfg(any(
    feature = "recovery-host",
    feature = "image-host",
    feature = "update-host",
    target_arch = "xtensa"
))]
pub(in crate::ota) fn hex(digest: &[u8; 32]) -> Id {
    let digits = b"0123456789abcdef";
    let mut out = [0; 65];
    for (i, &byte) in digest.iter().enumerate() {
        out[i * 2] = digits[usize::from(byte >> 4)];
        out[i * 2 + 1] = digits[usize::from(byte & 15)];
    }
    out
}
