//! Control operations shared by workspace service requests and the brew
//! worker. The caller admits the current session under the control lock.
#![forbid(unsafe_code)]
use super::{owners::overlaps, *};

pub(super) const EMPTY: Descriptor = Descriptor {
    length: 0,
    header: 0,
    checksum_start: 0,
    checksum_end: 0,
    checksum_offset: 0,
    checksum_mask: 0,
    hold_us: 0,
    editable_mask: [0; 64],
};

impl Core {
    fn validate_claim(&self, enabled: &[bool; 2], desc: &[Descriptor; 2], masks: &Masks) -> u32 {
        if !enabled[0] && !enabled[1] {
            return INVALID;
        }
        for d in 0..2 {
            let mask = &masks[d];
            let has_bits = mask.iter().any(|&v| v != 0);
            if !enabled[d] {
                if has_bits {
                    return INVALID;
                }
                continue;
            }
            let frame = &desc[d];
            if !frame.valid() {
                return INVALID;
            }
            if self.steam_water.active && !self.steam_water.descriptors[d].same(frame) {
                return CONFLICT;
            }
            if self.session_descriptor_set[d] && !self.session_descriptors[d].same(frame) {
                return PROFILE;
            }
            if !has_bits || (0..64).any(|i| mask[i] & !frame.editable_mask[i] != 0) {
                return INVALID;
            }
            if self.steam_water.active && overlaps(mask, &self.steam_water.masks[d]) {
                return CONFLICT;
            }
            for o in &self.owners {
                if !o.active || !o.enabled[d] {
                    continue;
                }
                let other = &o.descriptors[d];
                if other.header != frame.header {
                    continue;
                }
                if !other.same(frame) {
                    return PROFILE;
                }
                if overlaps(mask, &o.masks[d]) {
                    return CONFLICT;
                }
            }
        }
        OK
    }
    pub(super) fn claim(
        &mut self,
        owner: u32,
        enabled: &[bool; 2],
        descriptors: &[Descriptor; 2],
        masks: &Masks,
        now: u64,
        ms: u32,
    ) -> u32 {
        self.expire_water(now);
        if self.preinfusion.conflicts(masks) {
            return BUSY;
        }
        if self.service_generation == u32::MAX {
            return CAPACITY;
        }
        if self.plan().enabled.contains(&true) || self.owner(owner).is_some() {
            return BUSY;
        }
        let result = self.validate_claim(enabled, descriptors, masks);
        if result != OK {
            return result;
        }
        if self.next_owner_token == u32::MAX || self.owners.iter().all(|o| o.active) {
            return CAPACITY;
        }
        if self.startup_prime.active && enabled[LCC] && masks[LCC][2] & PATH != 0 {
            self.preempt();
        }
        let Some(slot) = self.owners.iter_mut().find(|o| !o.active) else {
            return CAPACITY;
        };
        self.next_owner_token += 1;
        slot.clear();
        slot.active = true;
        slot.owner_id = owner;
        slot.token = self.next_owner_token;
        slot.lease_expires_us = deadline(now, ms);
        slot.enabled = *enabled;
        slot.descriptors = *descriptors;
        slot.masks = *masks;
        self.service_mode = true;
        self.service_generation = self.service_generation.wrapping_add(1);
        self.rebuild();
        OK
    }

    pub(super) fn remove_owner(&mut self, owner: u32) -> u32 {
        let Some(slot) = self
            .owners
            .iter_mut()
            .find(|o| o.active && o.owner_id == owner)
        else {
            return SESSION;
        };
        if self.service_generation == u32::MAX {
            return CAPACITY;
        }
        slot.clear();
        self.rebuild();
        self.service_generation += 1;
        OK
    }
}

impl Core {
    pub(super) fn program(
        &mut self,
        owner: u32,
        d: usize,
        after: u32,
        repeat: bool,
        hold: bool,
        steps: &[ProgramStep],
    ) -> u32 {
        if d >= 2 || !(1..=8).contains(&steps.len()) || (hold && (repeat || steps.len() != 1)) {
            return INVALID;
        }
        let Some(o) = self
            .owners
            .iter_mut()
            .find(|o| o.active && o.owner_id == owner)
        else {
            return SESSION;
        };
        if !o.enabled[d] {
            return PROFILE;
        }
        if self.service_generation == u32::MAX || self.candidate_sequence[d] == u32::MAX {
            return CAPACITY;
        }
        let Some(first) = steps.first() else {
            return INVALID;
        };
        for step in steps {
            if step.duration_frames == 0 || (0..64).any(|i| step.values[i] & !o.masks[d][i] != 0) {
                return INVALID;
            }
        }
        let p = &mut o.programs[d];
        self.service_generation += 1;
        p.generation = self.service_generation;
        p.first_candidate_sequence = self.candidate_sequence[d] + 1;
        p.frames_to_skip = after;
        // A runtime aggregate here materializes two step arrays on the Xtensa
        // stack. Install a constant, then fill the resident variant in place.
        const EMPTY_SEQUENCE: ProgramData = ProgramData::Sequence(Sequence {
            repeat: false,
            hold: false,
            step_count: 0,
            step_index: 0,
            frames_remaining: 0,
            steps: [ProgramStep {
                duration_frames: 0,
                values: [0; 64],
            }; 8],
        });
        p.data = EMPTY_SEQUENCE;
        if let ProgramData::Sequence(seq) = &mut p.data {
            seq.repeat = repeat;
            seq.hold = hold;
            seq.step_count = steps.len() as u8;
            seq.frames_remaining = first.duration_frames;
            for (dst, src) in seq.steps.iter_mut().zip(steps) {
                *dst = *src;
            }
        }
        OK
    }

    pub(super) fn window(&mut self, owner: u32, d: usize, window: Window) -> u32 {
        if d >= 2 || window.period_us == 0 || window.on_us > window.period_us {
            return INVALID;
        }
        let Window {
            value_offset,
            on_value,
            ..
        } = window;
        let Some(o) = self
            .owners
            .iter_mut()
            .find(|o| o.active && o.owner_id == owner)
        else {
            return SESSION;
        };
        if !o.enabled[d] {
            return PROFILE;
        }
        if value_offset >= o.descriptors[d].length
            || value_offset >= 64
            || on_value & !o.masks[d][value_offset as usize] != 0
        {
            return INVALID;
        }
        if self.service_generation == u32::MAX || self.candidate_sequence[d] == u32::MAX {
            return CAPACITY;
        }
        let p = &mut o.programs[d];
        p.frames_to_skip = 0;
        self.service_generation += 1;
        p.generation = self.service_generation;
        p.first_candidate_sequence = self.candidate_sequence[d] + 1;
        p.data = ProgramData::Window(window);
        OK
    }

    pub(super) fn extend_owner(&mut self, owner: u32, now: u64, ms: u32) -> Option<u64> {
        let o = self
            .owners
            .iter_mut()
            .find(|o| o.active && o.owner_id == owner)?;
        o.lease_expires_us = deadline(now, ms);
        Some(o.lease_expires_us)
    }

    pub(super) fn cleaning_handoff(&mut self, gicar: &Descriptor, now: u64) -> u32 {
        // Add hot water only. The existing button claim stays in force
        // while the first two Gicar frames start the cleaning sequence.
        const BREW: u32 = crate::snapshots::BREW_OWNER_ID;
        const WATER: [ProgramStep; 2] = {
            let mut rows = [ProgramStep {
                duration_frames: 1,
                values: [0; 64],
            }; 2];
            rows[1].values[protocol::HOT_WATER_BUTTON.0] = protocol::HOT_WATER_BUTTON.1;
            rows
        };
        const BUTTON: ProgramStep = {
            let mut row = ProgramStep {
                duration_frames: 2,
                values: [0; 64],
            };
            row.values[protocol::BREW_BUTTON.0] = protocol::BREW_BUTTON.1;
            row
        };
        let rc = self.claim(
            BREW,
            &[false, true],
            &[EMPTY, *gicar],
            &[[0; 64], WATER[1].values],
            now,
            500,
        );
        if rc != OK {
            return rc;
        }
        let mut result = self.program(BREW, GICAR, 0, false, false, &WATER);
        if result == OK {
            result = self.program(BUTTON_OWNER, GICAR, 0, false, false, &[BUTTON]);
        }
        if result != OK {
            self.remove_owner(BREW);
        }
        result
    }
}
