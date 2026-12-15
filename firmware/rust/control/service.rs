//! Signal ownership, scheduled steps and elapsed-time duty windows.
use super::{owners::overlaps, *};

// End both shared borrows before obtaining exclusive access to the owner.
unsafe fn access<'a>(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
) -> Result<&'a mut Core, u32> {
    if core.is_null() || id.is_null() || owner == 0 {
        return Err(INVALID);
    }
    if !unsafe { (*core).matches(id) } {
        return Err(SESSION);
    }
    let c = unsafe { &mut *core };
    if !c.live(now) {
        return Err(EXPIRED);
    }
    c.expire_owners(now);
    Ok(c)
}

macro_rules! admit {
    ($c:expr,$id:expr,$owner:expr,$now:expr) => {
        match unsafe { access($c, $id, $owner, $now) } {
            Err(code) => return code,
            Ok(c) => c,
        }
    };
}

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
    fn claim(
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

    fn remove_owner(&mut self, owner: u32) -> u32 {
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

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_claim(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    enabled: Option<&[bool; 2]>,
    descriptors: Option<&[Descriptor; 2]>,
    masks: Option<&Masks>,
    now: u64,
    ms: u32,
) -> u32 {
    let (Some(enabled), Some(desc), Some(masks)) = (enabled, descriptors, masks) else {
        return INVALID;
    };
    if !lease(ms) {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    c.claim(owner, enabled, desc, masks, now, ms)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_program(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    direction: u32,
    after: u32,
    repeat: bool,
    hold: bool,
    count: u8,
    steps: *const ProgramStep,
    now: u64,
) -> u32 {
    let d = direction as usize;
    if d >= 2 || steps.is_null() || !(1..=8).contains(&count) || (hold && (repeat || count != 1)) {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    let Some(o) = c
        .owners
        .iter_mut()
        .find(|o| o.active && o.owner_id == owner)
    else {
        return SESSION;
    };
    if !o.enabled[d] {
        return PROFILE;
    }
    if c.service_generation == u32::MAX || c.candidate_sequence[d] == u32::MAX {
        return CAPACITY;
    }
    let steps = unsafe { core::slice::from_raw_parts(steps, count as usize) };
    let Some(first) = steps.first() else {
        return INVALID;
    };
    for step in steps {
        if step.duration_frames == 0 || (0..64).any(|i| step.values[i] & !o.masks[d][i] != 0) {
            return INVALID;
        }
    }
    let p = &mut o.programs[d];
    c.service_generation += 1;
    p.generation = c.service_generation;
    p.first_candidate_sequence = c.candidate_sequence[d] + 1;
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
        seq.step_count = count;
        seq.frames_remaining = first.duration_frames;
        for (dst, src) in seq.steps.iter_mut().zip(steps) {
            *dst = *src;
        }
    }
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_program_window(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    direction: u32,
    origin_us: u64,
    period_us: u32,
    on_us: u32,
    value_offset: u8,
    on_value: u8,
    now: u64,
) -> u32 {
    let d = direction as usize;
    if d >= 2 || period_us == 0 || on_us > period_us {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    let Some(o) = c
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
    if c.service_generation == u32::MAX || c.candidate_sequence[d] == u32::MAX {
        return CAPACITY;
    }
    let p = &mut o.programs[d];
    p.frames_to_skip = 0;
    c.service_generation += 1;
    p.generation = c.service_generation;
    p.first_candidate_sequence = c.candidate_sequence[d] + 1;
    p.data = ProgramData::Window(Window {
        origin_us,
        period_us,
        on_us,
        value_offset,
        on_value,
    });
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_cancel(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
) -> u32 {
    let c = admit!(core, id, owner, now);
    let Some(o) = c
        .owners
        .iter_mut()
        .find(|o| o.active && o.owner_id == owner)
    else {
        return SESSION;
    };
    if c.service_generation == u32::MAX {
        return CAPACITY;
    }
    for g in &mut o.cancel_generation {
        if *g == u32::MAX {
            return CAPACITY;
        }
        *g += 1;
    }
    for p in &mut o.programs {
        p.clear();
    }
    c.service_generation += 1;
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_renew(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
    ms: u32,
    out: Output<u64>,
) -> u32 {
    if !lease(ms) {
        return INVALID;
    }
    let c = admit!(core, id, owner, now);
    let Some(o) = c
        .owners
        .iter_mut()
        .find(|o| o.active && o.owner_id == owner)
    else {
        return EXPIRED;
    };
    o.lease_expires_us = deadline(now, ms);
    if let Some(out) = out {
        out.write(o.lease_expires_us);
    }
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_release(
    core: *mut Core,
    id: *const u8,
    owner: u32,
    now: u64,
) -> u32 {
    let c = admit!(core, id, owner, now);
    c.remove_owner(owner)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_service_cleaning_handoff(
    core: *mut Core,
    id: *const u8,
    gicar: Option<&Descriptor>,
    now: u64,
) -> u32 {
    const BREW: u32 = 0x42525701;
    let Some(desc) = gicar else {
        return INVALID;
    };
    let mut masks = [[0; 64]; 2];
    masks[GICAR][1] = 0x20;
    // Claim only Hot Water. Brew must already belong to the button owner.
    let mut descriptors = [*desc; 2];
    descriptors[LCC] = unsafe { core::mem::zeroed() };
    let result = unsafe {
        coffee_control_service_claim(
            core,
            id,
            BREW,
            Some(&[false, true]),
            Some(&descriptors),
            Some(&masks),
            now,
            500,
        )
    };
    if result != OK {
        return result;
    }
    let mut water = [ProgramStep {
        duration_frames: 1,
        values: [0; 64],
    }; 2];
    water[1].values[1] = 0x20;
    let mut button = ProgramStep {
        duration_frames: 2,
        values: [0; 64],
    };
    button.values[1] = 8;
    let mut result = unsafe {
        coffee_control_service_program(core, id, BREW, 1, 0, false, false, 2, water.as_ptr(), now)
    };
    if result == OK {
        result = unsafe {
            coffee_control_service_program(
                core,
                id,
                BUTTON_OWNER,
                1,
                0,
                false,
                false,
                1,
                &button,
                now,
            )
        };
    }
    if result != OK {
        unsafe { coffee_control_service_release(core, id, BREW, now) };
    }
    result
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_apply_service_request(
    core: *mut Core,
    id: *const u8,
    request: Option<&ServiceRequest>,
    now: u64,
    out: Output<u64>,
) -> u32 {
    let Some(r) = request else {
        return INVALID;
    };
    if core.is_null() || id.is_null() {
        return INVALID;
    }
    let mut out = out;
    if let Some(value) = out.as_mut() {
        value.write(0);
    }
    let owner = r.owner_id;
    // The request and its step storage belong to the caller for this call.
    unsafe {
        match r.operation {
            1 => coffee_control_service_claim(
                core,
                id,
                owner,
                Some(&r.enabled),
                Some(&r.descriptors),
                Some(&r.masks),
                now,
                r.lease_ms,
            ),
            2 => {
                let d = r.direction as usize;
                if d >= 2 {
                    return INVALID;
                }
                let Some(slot) = (&*core)
                    .owners
                    .iter()
                    .find(|o| o.active && o.owner_id == owner)
                else {
                    return PROFILE;
                };
                if !slot.enabled[d] || !slot.descriptors[d].same(&r.descriptors[d]) {
                    return PROFILE;
                }
                coffee_control_service_program(
                    core,
                    id,
                    owner,
                    d as u32,
                    r.after_frames,
                    r.repeat,
                    r.hold,
                    r.step_count,
                    r.steps.as_ptr(),
                    now,
                )
            }
            3 => coffee_control_service_cancel(core, id, owner, now),
            4 => coffee_control_service_renew(core, id, owner, now, r.lease_ms, out),
            5 => coffee_control_service_release(core, id, owner, now),
            _ => INVALID,
        }
    }
}
