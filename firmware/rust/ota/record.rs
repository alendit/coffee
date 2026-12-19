//! SD journal version 1. The CRC covers the wire bytes, including reserved
//! bytes. There is no implicit alignment or host-endian integer on disk.
use super::{
    BACKUP_VERIFIED, MAIN_CONFIRMING, MAIN_SELECTED, RESTORE_SELECTED, ROLLBACK_CONFIRMING, STAGED,
};
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;
use core::mem::offset_of;

const MAGIC: [u8; 8] = *b"COFOTA1\0";
const VERSION: [u8; 2] = 1u16.to_le_bytes();
pub(super) const MAX_IMAGE: u32 = 0xe00000;
pub(super) type Id = [u8; 65];

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Record {
    magic: [u8; 8],
    version: [u8; 2],
    length: [u8; 2],
    generation: [u8; 4],
    pub(super) phase: u8,
    reserved: [u8; 3],
    pub(super) candidate_bytes: [u8; 4],
    backup_bytes: [u8; 4],
    pub(super) transaction: Id,
    pub(super) previous: Id,
    pub(super) candidate: Id,
    pub(super) candidate_digest: Id,
    pub(super) backup_digest: Id,
    crc: [u8; 4],
}

const LENGTH: [u8; 2] = (size_of::<Record>() as u16).to_le_bytes();
const _: () = {
    assert!(align_of::<Record>() == 1);
    assert!(size_of::<Record>() == 357);
    assert!(offset_of!(Record, crc) == 353);
};

pub(super) fn hex(byte: u8) -> bool {
    byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte)
}

pub(super) fn valid_id(id: &Id) -> bool {
    id[64] == 0 && id[..64].iter().copied().all(hex)
}

// An ID supplied by the platform can be a short C string. Inspect only
// through the first terminator. All 65 bytes must be present on success.
pub(super) unsafe fn read_id<'a>(src: *const u8) -> Option<&'a Id> {
    unsafe { read_hex::<false>(src) }
}

// The USB format allows both hex cases. SD documents require lowercase.
pub(super) unsafe fn read_hex<'a, const UPPER: bool>(src: *const u8) -> Option<&'a Id> {
    if src.is_null() {
        return None;
    }
    for i in 0..64 {
        let b = unsafe { *src.add(i) };
        if !(hex(b) || UPPER && (b'A'..=b'F').contains(&b)) {
            return None;
        }
    }
    if unsafe { *src.add(64) } != 0 {
        return None;
    }
    Some(unsafe { &*src.cast::<Id>() })
}

impl Record {
    #[cfg(any(feature = "update-host", feature = "sd-host", target_arch = "xtensa"))]
    pub(super) fn backup_size(&self) -> u32 {
        u32::from_le_bytes(self.backup_bytes)
    }

    pub(super) fn start(
        &mut self,
        generation: u32,
        transaction: &Id,
        previous: &Id,
        candidate: &Id,
        bytes: u32,
        digest: &Id,
    ) -> bool {
        self.generation = generation.to_le_bytes();
        self.phase = STAGED;
        self.candidate_bytes = bytes.to_le_bytes();
        self.transaction = *transaction;
        self.previous = *previous;
        self.candidate = *candidate;
        self.candidate_digest = *digest;
        self.backup_digest = [0; 65];
        self.backup_bytes = [0; 4];
        self.seal();
        coffee_ota_record_valid(Some(self))
    }

    pub(super) fn backup(&mut self, bytes: u32, digest: &Id) -> bool {
        self.backup_bytes = bytes.to_le_bytes();
        self.backup_digest = *digest;
        self.advance_to(BACKUP_VERIFIED);
        coffee_ota_record_valid(Some(self))
    }

    pub(super) fn bytes(&self) -> &[u8; 357] {
        // Every field contains initialized bytes, and the layout has no padding.
        unsafe { &*core::ptr::from_ref(self).cast() }
    }

    pub(super) fn generation(&self) -> u32 {
        u32::from_le_bytes(self.generation)
    }

    fn seal(&mut self) {
        self.magic = MAGIC;
        self.version = VERSION;
        self.length = LENGTH;
        self.reserved = [0; 3];
        self.crc = coffee_ota_record_crc32(Some(self)).to_le_bytes();
    }

    fn advance_to(&mut self, phase: u8) {
        self.generation = self.generation().wrapping_add(1).max(1).to_le_bytes();
        self.phase = phase;
        self.seal();
    }

    pub(super) fn successor(&self, phase: u8, next: &mut Self) {
        *next = *self;
        next.advance_to(phase);
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_record_crc32(record: Option<&Record>) -> u32 {
    let Some(record) = record else {
        return 0;
    };
    crc32(&record.bytes()[..offset_of!(Record, crc)])
}

pub(super) fn crc32(bytes: &[u8]) -> u32 {
    let mut crc = u32::MAX;
    for &byte in bytes {
        crc ^= u32::from(byte);
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb88320 & (0u32.wrapping_sub(crc & 1)));
        }
    }
    !crc
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_record_seal(record: Option<&mut Record>) {
    if let Some(record) = record {
        record.seal();
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_record_valid(record: Option<&Record>) -> bool {
    let Some(r) = record else {
        return false;
    };
    if r.magic != MAGIC
        || r.version != VERSION
        || r.length != LENGTH
        || r.generation() == 0
        || !(STAGED..=ROLLBACK_CONFIRMING).contains(&r.phase)
        || !valid_id(&r.transaction)
        || !valid_id(&r.previous)
        || !valid_id(&r.candidate)
        || !valid_id(&r.candidate_digest)
        || !(1..=MAX_IMAGE).contains(&u32::from_le_bytes(r.candidate_bytes))
        || coffee_ota_record_crc32(Some(r)).to_le_bytes() != r.crc
    {
        return false;
    }
    let bytes = u32::from_le_bytes(r.backup_bytes);
    if r.phase == STAGED {
        bytes == 0 && r.backup_digest[0] == 0
    } else {
        (1..=MAX_IMAGE).contains(&bytes) && valid_id(&r.backup_digest)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_classify_state_lookup(result: i32, success: i32, missing: i32) -> i32 {
    if result == success {
        1
    } else if result == missing {
        0
    } else {
        -1
    }
}

// Both activation and health checks must reach this same fail-closed
// decision as a separately verifiable vertex in the linked image.
#[inline(never)]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_ota_untracked_boot_decision(
    present: bool,
    record: Option<&Record>,
) -> i32 {
    match (present, record) {
        (false, None) => 0,
        (true, Some(r))
            if coffee_ota_record_valid(Some(r))
                && !matches!(
                    r.phase,
                    MAIN_SELECTED | RESTORE_SELECTED | MAIN_CONFIRMING | ROLLBACK_CONFIRMING
                ) =>
        {
            0
        }
        _ => -1,
    }
}

// Only completely read records participate, even if a failed read
// happened to fill a valid record before a trailing-byte or close error.
#[inline(never)]
pub(super) fn select(first: Option<&Record>, second: Option<&Record>) -> Option<u8> {
    let a = first.filter(|r| coffee_ota_record_valid(Some(r)));
    let b = second.filter(|r| coffee_ota_record_valid(Some(r)));
    let choose_second = match (a, b) {
        (None, None) => return None,
        (None, _) => true,
        (_, None) => false,
        (Some(a), Some(b)) if a.generation() == b.generation() => {
            if a.bytes() != b.bytes() {
                return None;
            }
            false
        }
        // Serial number arithmetic, including wrap through generation one.
        (Some(a), Some(b)) => (b.generation().wrapping_sub(a.generation()) as i32) > 0,
    };
    Some(choose_second.into())
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_ota_record_select(
    first: *const Record,
    second: *const Record,
    selected: *mut Record,
    slot: Option<&mut MaybeUninit<u32>>,
) -> bool {
    let Some(index) = select(unsafe { first.as_ref() }, unsafe { second.as_ref() }) else {
        return false;
    };
    let choose_second = index == 1;
    if !selected.is_null() {
        let source = if choose_second { second } else { first };
        // The output may be one of the slots.
        unsafe { core::ptr::copy(source, selected, 1) };
    }
    if let Some(slot) = slot {
        slot.write(choose_second.into());
    }
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_ota_record_init(
    out: Option<&mut MaybeUninit<Record>>,
    transaction: *const u8,
    previous: *const u8,
    candidate: *const u8,
    bytes: u32,
    digest: *const u8,
) -> bool {
    let Some(out) = out else {
        return false;
    };
    if !(1..=MAX_IMAGE).contains(&bytes) {
        return false;
    }
    let (Some(transaction), Some(previous), Some(candidate), Some(digest)) = (unsafe {
        (
            read_id(transaction),
            read_id(previous),
            read_id(candidate),
            read_id(digest),
        )
    }) else {
        return false;
    };
    // All-zero is a valid bit pattern for every field.
    let r = out.write(unsafe { core::mem::zeroed() });
    r.start(1, transaction, previous, candidate, bytes, digest)
}

#[cfg(not(target_arch = "xtensa"))]
pub(super) unsafe fn prepare_backup(
    record: Option<&Record>,
    bytes: u32,
    digest: *const u8,
    out: &mut MaybeUninit<Record>,
) -> bool {
    let Some(r) = record else {
        return false;
    };
    if r.phase != STAGED || !coffee_ota_record_valid(Some(r)) || !(1..=MAX_IMAGE).contains(&bytes) {
        return false;
    }
    let Some(digest) = (unsafe { read_id(digest) }) else {
        return false;
    };
    let next = out.write(*r);
    next.backup(bytes, digest)
}
