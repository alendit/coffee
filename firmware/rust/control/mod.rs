//! Two-port control owner. Decode plans into caller storage, pin the selected
//! bank per candidate, and authorize output again under the transport lock.
mod layout;
pub(crate) use authority::{
    coffee_control_authorize_event as authorize, coffee_control_complete_event as complete,
};
use layout::*;
pub(crate) use layout::{Core, Event, RequestLedger};
pub(crate) use owners::coffee_control_steam_water_mode_update as update_water;
pub(crate) use prime::{
    coffee_control_startup_prime_generated_command_allowed as cleanup_allowed,
    coffee_control_startup_prime_preempt as preempt,
};
pub(crate) use runtime::coffee_control_sync_receipt as sync_receipt;
pub(crate) use sessions::coffee_control_finish_injection as finish_injection;

mod ledger;
#[cfg(not(target_arch = "xtensa"))]
mod probe;
pub(crate) mod protocol;

/// A generated wire field. Its numeric ID is stable across subscription views.
pub(crate) struct Signal {
    pub id: usize,
    pub direction: u8,
    offset: usize,
    mask: u8,
    shift: u8,
    pub boolean: bool,
    signed: bool,
    min: i32,
    max: i32,
}

impl Signal {
    pub(crate) fn decode(&self, bytes: &[u8]) -> Option<i32> {
        let field = (bytes.get(self.offset)? & self.mask) >> self.shift;
        let mut value = i32::from(field);
        if self.signed {
            let modulus = i32::from(self.mask >> self.shift) + 1;
            if value >= modulus / 2 {
                value -= modulus;
            }
        }
        (self.min..=self.max).contains(&value).then_some(value)
    }
}
mod runtime;
#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
pub(crate) use runtime::coffee_control_detach as clear_client;
mod wire;
use core::mem::MaybeUninit;

const PATCH: u32 = 1;
const REPLACE: u32 = 2;
const DROP: u32 = 3;

const fn padded<const N: usize>(input: [u8; N]) -> [u8; 64] {
    let mut result = [0; 64];
    let mut i = 0;
    while i < N {
        result[i] = input[i];
        i += 1;
    }
    result
}

// Copy a checked prefix without introducing a runtime length-mismatch
// panic path in core::slice::copy_from_slice_impl on Xtensa.
fn copy_prefix(out: &mut [u8], data: &[u8]) -> Option<()> {
    let dst = out.get_mut(..data.len())?;
    for (byte, &value) in dst.iter_mut().zip(data) {
        *byte = value;
    }
    Some(())
}

impl Descriptor {
    fn valid(&self) -> bool {
        let n = self.length as usize;
        let offset = self.checksum_offset as usize;
        (2..=64).contains(&n)
            && self.header != 0
            && self.checksum_mask != 0
            && self.checksum_start <= self.checksum_end
            && self.checksum_end < self.length
            && offset != 0
            && offset < n
            && !(self.checksum_start..=self.checksum_end).contains(&self.checksum_offset)
            && (1000..=250000).contains(&self.hold_us)
            && self.editable_mask[0] == 0
            && self.editable_mask[offset] == 0
            && self.editable_mask[n..].iter().all(|&b| b == 0)
    }

    fn same(&self, other: &Self) -> bool {
        self.length == other.length
            && self.header == other.header
            && self.checksum_start == other.checksum_start
            && self.checksum_end == other.checksum_end
            && self.checksum_offset == other.checksum_offset
            && self.checksum_mask == other.checksum_mask
            && self.hold_us == other.hold_us
            && self.editable_mask == other.editable_mask
    }

    fn checksum(&self, bytes: &[u8]) -> Option<u8> {
        let input = bytes.get(self.checksum_start as usize..=self.checksum_end as usize)?;
        Some(input.iter().fold(0u8, |sum, b| sum.wrapping_add(*b)) & self.checksum_mask)
    }

    // Only called after descriptor validation. The reserved-bit masks are
    // specific to built-in frames. Custom descriptors use their own checksum.
    pub(crate) fn accepts(&self, bytes: &[u8]) -> bool {
        if bytes.len() != self.length as usize
            || bytes.first() != Some(&self.header)
            || bytes.get(self.checksum_offset as usize).copied() != self.checksum(bytes)
        {
            return false;
        }
        for (frame, valid) in protocol::FRAMES {
            if self.same(frame) {
                return bytes
                    .iter()
                    .zip(valid.iter())
                    .all(|(&b, &mask)| b & !mask == 0);
            }
        }
        true
    }
}

impl Rule {
    fn valid(&self, descriptor: &Descriptor, direction: usize) -> bool {
        if self.id == 0
            || self.direction as usize != direction
            || self.applied_count != 0
            || self.action > DROP
        {
            return false;
        }
        let length = descriptor.length as usize;
        for i in 0..64 {
            let edit = self.edit_mask[i];
            let replace = self.replacement[i];
            if (self.match_value[i] & !self.match_mask[i]) != 0
                || (self.edit_value[i] & !edit) != 0
                || (i >= length && (self.match_mask[i] != 0 || edit != 0 || replace != 0))
                || (self.action != PATCH && edit != 0)
                || (self.action != REPLACE && replace != 0)
                || (edit & !descriptor.editable_mask[i]) != 0
            {
                return false;
            }
        }
        self.action != REPLACE
            || self
                .replacement
                .get(..length)
                .is_some_and(|b| descriptor.accepts(b))
    }
}

impl Plan {
    fn valid(&self) -> bool {
        for d in 0..2 {
            let Some(rules) = self.rules[d].get(..self.rule_count[d] as usize) else {
                return false;
            };
            if !self.enabled[d] {
                if !rules.is_empty() {
                    return false;
                }
                continue;
            }
            let desc = &self.descriptors[d];
            if !desc.valid() {
                return false;
            }
            for (i, rule) in rules.iter().enumerate() {
                if !rule.valid(desc, d) || rules.iter().take(i).any(|p| p.id == rule.id) {
                    return false;
                }
            }
        }
        true
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_validate_descriptor(desc: Option<&Descriptor>) -> bool {
    desc.is_some_and(Descriptor::valid)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_validate_frame(
    desc: Option<&Descriptor>,
    bytes: *const u8,
    len: usize,
) -> bool {
    let Some(desc) = desc else {
        return false;
    };
    !bytes.is_null()
        && desc.valid()
        && len == desc.length as usize
        && desc.accepts(unsafe { core::slice::from_raw_parts(bytes, len) })
}

mod admission;
mod authority;
#[cfg(any(target_arch = "xtensa", feature = "signal-host"))]
pub(crate) mod brew;
mod frame;
mod owners;
mod prime;
mod program;
mod service;
mod sessions;
#[cfg(any(target_arch = "xtensa", feature = "signal-host"))]
mod signal_adapter;

const LCC: usize = 0;
const GICAR: usize = 1;

pub(crate) const COMMAND_BYTES: usize = protocol::FRAMES[LCC].0.length as usize;
pub(crate) const COMMAND_HEADER: u8 = protocol::FRAMES[LCC].0.header;

pub(crate) fn heater_request(frame: &[u8; COMMAND_BYTES]) -> Option<bool> {
    let (offset, mask) = protocol::HEATER;
    protocol::FRAMES[LCC]
        .0
        .accepts(frame)
        .then(|| frame[offset] & mask != 0)
}
const PATH: u8 = 0x30;
const OK: u32 = 0;
const INVALID: u32 = 1;
const BUSY: u32 = 2;
const SESSION: u32 = 3;
const EXPIRED: u32 = 4;
const GENERATION: u32 = 5;
const CAPACITY: u32 = 6;
const PROFILE: u32 = 7;
const CONFLICT: u32 = 8;
type Masks = [[u8; 64]; 2];
type Output<'a, T> = Option<&'a mut MaybeUninit<T>>;

fn deadline(now: u64, ms: u32) -> u64 {
    now.wrapping_add(u64::from(ms) * 1000)
}
fn lease(ms: u32) -> bool {
    (10..=60000).contains(&ms)
}

// Bounded C string view. The C caller supplies readable storage up to a
// terminator or capacity. Never borrow or retain one beyond the entry point.
unsafe fn name<'a>(p: *const u8, cap: usize) -> Option<&'a [u8]> {
    if p.is_null() {
        return None;
    }
    for n in 0..cap {
        if unsafe { *p.add(n) } == 0 {
            return Some(unsafe { core::slice::from_raw_parts(p, n) });
        }
    }
    None
}

fn matches_id(stored: &[u8], id: &[u8]) -> bool {
    stored.get(id.len()) == Some(&0) && stored.starts_with(id)
}

fn copy_id(out: &mut [u8], id: &[u8]) {
    if let Some((head, tail)) = out.split_at_mut_checked(id.len()) {
        let _ = copy_prefix(head, id);
        if let Some(last) = tail.first_mut() {
            *last = 0;
        }
    }
}

impl Core {
    fn active(&self) -> usize {
        (self.active_bank & 1) as usize
    }
    fn plan(&self) -> &Plan {
        &self.banks[self.active()].plan
    }
    fn owner(&self, id: u32) -> Option<usize> {
        self.owners
            .iter()
            .position(|o| o.active && o.owner_id == id)
    }

    // Prime observes the opposite direction without claiming its output.
    pub(crate) fn routes(&self) -> (u8, u8) {
        let owned = (u8::from(self.direction_enabled(LCC)) << LCC)
            | (u8::from(self.direction_enabled(GICAR)) << GICAR);
        let monitored = u8::from(self.startup_prime.held()) << GICAR;
        (owned, owned | monitored)
    }

    fn direction_enabled(&self, d: usize) -> bool {
        let Some(f) = self.framers.get(d) else {
            return false;
        };
        f.candidate.pinned
            || f.rescan.count != 0
            || (d == LCC && self.startup_prime.held())
            || self.service_descriptor_set[d]
            || (self.steam_water.active && self.steam_water.descriptors[d].length != 0)
            || (self.preinfusion.enabled[d]
                && (d == LCC && self.preinfusion.active
                    || d == GICAR && self.preinfusion.needs_stop()))
            || (self.session.active && self.plan().enabled[d])
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_core_init(core: Output<Core>) {
    if let Some(c) = core {
        unsafe { c.as_mut_ptr().write_bytes(0, 1) };
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_direction_enabled(c: Option<&Core>, d: u32) -> bool {
    c.is_some_and(|c| c.direction_enabled(d as usize))
}

impl Core {
    unsafe fn matches(&self, id: *const u8) -> bool {
        unsafe { name(id, 64) }.is_some_and(|id| matches_id(&self.session.session_id, id))
    }
}
impl Event {
    fn empty(out: &mut MaybeUninit<Event>) -> &mut Event {
        // All event fields admit zero, including the C booleans.
        unsafe {
            out.as_mut_ptr().write_bytes(0, 1);
            out.assume_init_mut()
        }
    }
}

#[derive(Clone, Copy)]
#[repr(u8)]
enum Port {
    Lcc = 0,
    Gicar = 1,
}
impl Port {
    fn new(index: u32) -> Option<Self> {
        match index {
            0 => Some(Self::Lcc),
            1 => Some(Self::Gicar),
            _ => None,
        }
    }
}
const WATER_LEASE: u64 = 500_000;
const BUTTON_OWNER: u32 = crate::snapshots::BREW_BUTTON_OWNER_ID;
mod schedule;
