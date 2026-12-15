//! Control-wire admission. All decoders fill existing owner storage in place.
mod layout;
use layout::*;
mod ledger;
mod protocol;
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
    fn accepts(&self, bytes: &[u8]) -> bool {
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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_validate_descriptor(desc: Option<&Descriptor>) -> bool {
    desc.is_some_and(Descriptor::valid)
}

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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_validate_plan(plan: Option<&Plan>) -> bool {
    plan.is_some_and(Plan::valid)
}
