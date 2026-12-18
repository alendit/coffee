//! Two-slot USB update authority. Persist a known-good descriptor before
//! truncating the other slot and persist Pending before erasing the main app.
//! No receipt from the device can promote an unverified upload.
use super::record::{Id, MAX_IMAGE, crc32, read_hex};
use core::mem::{MaybeUninit, offset_of};
pub(super) mod receive;
mod status;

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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_usb_ota_poc_record_valid(record: Option<&Authority>) -> bool {
    record.is_some_and(Authority::valid)
}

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
    // All-zero is a valid bit pattern for every wire field.
    let record = out.write(unsafe { core::mem::zeroed() });
    if !(1..=MAX_IMAGE).contains(&size) {
        return false;
    }
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    record.slots[0] = Slot {
        size: size.to_le_bytes(),
        digest: *digest,
        release: *release,
    };
    record.advance(GOOD)
}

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
    if !r.valid()
        || r.generation() == u32::MAX
        || !matches!(r.state, GOOD | READY)
        || !(1..=MAX_IMAGE).contains(&size)
    {
        return false;
    }
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    out.write(Upload {
        size,
        digest: *digest,
        release: *release,
        target: r.good ^ 1,
        fail_boot: fail.into(),
    });
    r.slots[r.alternate()] = Slot::EMPTY;
    r.advance(GOOD)
}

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
    if !r.valid()
        || r.generation() == u32::MAX
        || r.state != GOOD
        || up.target != r.good ^ 1
        || up.fail_boot > 1
        || size != up.size
        || !(1..=MAX_IMAGE).contains(&size)
        || !r.slots[r.alternate()].empty()
    {
        return false;
    }
    let (Some(digest), Some(release)) =
        (unsafe { (read_hex::<true>(digest), read_hex::<true>(release)) })
    else {
        return false;
    };
    if digest != &up.digest || release != &up.release {
        return false;
    }
    r.slots[r.alternate()] = Slot {
        size: size.to_le_bytes(),
        digest: *digest,
        release: *release,
    };
    r.fail_boot = up.fail_boot;
    r.advance(READY)
}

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
    if !r.valid() || r.state != READY || r.generation() != generation || slot != r.good ^ 1 {
        return false;
    }
    let candidate = &r.slots[r.alternate()];
    size.to_le_bytes() == candidate.size
        && unsafe { read_hex::<true>(digest) } == Some(&candidate.digest)
        && unsafe { read_hex::<true>(release) } == Some(&candidate.release)
}

// Only the pending alternate image may stamp a candidate panic context.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_trial_slot(
    record: Option<&Authority>,
    main: bool,
    release: *const u8,
) -> i32 {
    let Some(record) = record else {
        return -1;
    };
    if !main || !record.valid() || record.state != PENDING {
        return -1;
    }
    let slot = record.alternate();
    if unsafe { read_hex::<true>(release) } == Some(&record.slots[slot].release) {
        slot as i32
    } else {
        -1
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_poc_runtime_release_matches(
    command: *const u8,
    embedded: *const u8,
) -> bool {
    unsafe { read_hex::<true>(command).is_some_and(|id| Some(id) == read_hex::<true>(embedded)) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_usb_ota_can_activate(
    record: Option<&Authority>,
    embedded: *const u8,
) -> bool {
    record.is_some_and(|r| {
        r.valid()
            && r.state == READY
            && unsafe { read_hex::<true>(embedded) } == Some(&r.slots[r.good_index()].release)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_usb_ota_poc_should_hold_candidate_boot(
    record: Option<&Authority>,
    running: bool,
    pending: bool,
) -> bool {
    running
        && pending
        && record.is_some_and(|r| r.valid() && r.state == PENDING && r.fail_boot != 0)
}

#[repr(i32)]
pub enum Confirmation {
    Reject = 0,
    Valid = 1,
    Promote = 2,
    Rollback = 3,
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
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
    let next = out.write(*r);
    let good = release == &r.slots[r.good_index()].release;
    if matches!(r.state, GOOD | READY) && good {
        return Valid;
    }
    if r.generation() == u32::MAX {
        return Reject;
    }
    let action = match r.state {
        PENDING if r.fail_boot == 0 && release == &r.slots[r.alternate()].release => {
            next.good ^= 1;
            Promote
        }
        ROLLBACK if good => {
            next.slots[r.alternate()] = Slot::EMPTY;
            Rollback
        }
        _ => return Reject,
    };
    next.advance(GOOD);
    action
}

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

// The adapter returns one synchronous I/O receipt per call. A failed
// candidate write *or selection* must persist rollback before restoration.
// Reset discards the cursor, so a durable Pending always resumes rollback.
#[repr(i32)]
pub enum Command {
    Error = -1,
    Reboot = 1,
    Restored = 2,
    SavePending = 3,
    SaveRollback = 4,
    WriteCandidate = 5,
    WriteGood = 6,
    SelectCandidate = 7,
    SelectGood = 8,
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_usb_ota_next(
    record: &mut Authority,
    proposed: &mut MaybeUninit<Authority>,
    previous: i32,
    ok: bool,
) -> Command {
    use Command::*;
    let mut persist = |state: u8| {
        if proposed.write(*record).advance(state) {
            if state == PENDING {
                SavePending
            } else {
                SaveRollback
            }
        } else {
            Error
        }
    };
    match previous {
        0 if record.valid() => match record.state {
            READY => persist(PENDING),
            PENDING => persist(ROLLBACK),
            GOOD | ROLLBACK => WriteGood,
            _ => Error,
        },
        3 if ok && record.state == READY => {
            if record.advance(PENDING) {
                WriteCandidate
            } else {
                Error
            }
        }
        4 if ok && record.state == PENDING => {
            if record.advance(ROLLBACK) {
                WriteGood
            } else {
                Error
            }
        }
        5 if ok && record.state == PENDING => SelectCandidate,
        7 if ok && record.state == PENDING => Reboot,
        5 | 7 if !ok && record.state == PENDING => persist(ROLLBACK),
        6 if ok && matches!(record.state, GOOD | ROLLBACK) => SelectGood,
        8 if ok && matches!(record.state, GOOD | ROLLBACK) => Restored,
        _ => Error,
    }
}
