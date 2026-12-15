//! Startup priming keeps authority only while there is no manual path owner.
//! A successful write can arrive after preemption. Retain the last forwarded
//! command until a later frame establishes that the path is off.
use super::*;

impl StartupPrime {
    pub(super) fn held(&self) -> bool {
        self.active || self.safe_off_pending
    }
    pub(super) fn queue_off(&mut self, frame_id: u32) {
        let n = self.last_forwarded_length as usize;
        if !self.last_forwarded_valid
            || n < 3
            || n != self.descriptor.length as usize
            || self.last_forwarded[2] & PATH == 0
        {
            return;
        }
        let Some(data) = self.last_forwarded.get(..n) else {
            return;
        };
        let _ = copy_prefix(&mut self.safe_off_frame, data);
        self.safe_off_frame[2] &= !PATH;
        self.descriptor.repair(&mut self.safe_off_frame);
        self.safe_off_generation = self.generation;
        self.safe_off_after_frame_id = frame_id;
        self.safe_off_pending = true;
    }
}

impl Descriptor {
    pub(super) fn repair(&self, bytes: &mut [u8]) {
        if let Some(sum) = self.checksum(bytes) {
            if let Some(byte) = bytes.get_mut(self.checksum_offset as usize) {
                *byte = sum;
            }
        }
    }
}

impl Core {
    pub(super) fn preempt(&mut self) {
        if self.startup_prime.active {
            self.release_prime(self.startup_prime.generation, true);
        }
    }
    fn has_path_owner(&self, now: u64) -> bool {
        self.owners.iter().any(|o| {
            o.active && o.enabled[LCC] && o.lease_expires_us > now && o.masks[LCC][2] & PATH != 0
        })
    }
    pub(super) fn manual_owner(&mut self, now: u64) -> bool {
        if self.live(now) && !self.session.service_session {
            return true;
        }
        self.expire_owners(now);
        self.has_path_owner(now)
    }
    pub(super) fn prime_current(&self, generation: u32, now: u64) -> bool {
        let p = &self.startup_prime;
        if generation == 0
            || !p.active
            || p.generation != generation
            || (self.session.active
                && !self.session.service_session
                && now < self.session.lease_expires_us)
            || self.has_path_owner(now)
        {
            return false;
        }
        now < if p.programmed {
            p.lease_expires_us
        } else {
            p.setup_deadline_us
        }
    }
    pub(super) fn release_prime(&mut self, generation: u32, queue_off: bool) -> bool {
        let p = &mut self.startup_prime;
        if generation == 0 || p.generation != generation {
            return false;
        }
        if !p.active {
            return p.safe_off_pending;
        }
        p.active = false;
        p.programmed = false;
        p.safe_off_pending = false;
        if queue_off {
            p.queue_off(self.frame_sequence);
        }
        self.service_generation = self.service_generation.saturating_add(1);
        p.safe_off_pending
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_preempt(core: Option<&mut Core>) {
    if let Some(c) = core {
        c.preempt();
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_generated_command_allowed(
    core: Option<&mut Core>,
    direction: u32,
    now: u64,
) -> bool {
    core.is_some_and(|c| {
        direction as usize == LCC
            && !c.startup_prime.active
            && c.startup_prime.safe_off_pending
            && !c.manual_owner(now)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_claim(
    core: Option<&mut Core>,
    now: u64,
    timeout: u32,
    out: Output<u32>,
) -> u32 {
    let (Some(c), Some(out)) = (core, out) else {
        return INVALID;
    };
    if !(1..=1_000_000).contains(&timeout) {
        return INVALID;
    }
    if c.manual_owner(now) {
        return BUSY;
    }
    c.expire_water(now);
    if c.steam_water.active
        || c.startup_prime.held()
        || c.candidate_sequence[LCC] == u32::MAX
        || c.service_generation == u32::MAX
    {
        return BUSY;
    }
    let p = &mut c.startup_prime;
    let Some(generation) = p.generation.checked_add(1) else {
        return CAPACITY;
    };
    p.clear();
    p.generation = generation;
    p.active = true;
    p.setup_deadline_us = now.wrapping_add(timeout.into());
    p.first_candidate_sequence = c.candidate_sequence[LCC] + 1;
    p.descriptor = protocol::FRAMES[LCC].0;
    p.gicar_descriptor = protocol::FRAMES[GICAR].0;
    c.service_generation += 1;
    out.write(generation);
    OK
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_start(
    core: Option<&mut Core>,
    generation: u32,
    now: u64,
    on: u32,
) -> u32 {
    let Some(c) = core else {
        return INVALID;
    };
    if generation == 0 || !(1..=3_000_000).contains(&on) {
        return INVALID;
    }
    let p = &c.startup_prime;
    if !p.active
        || p.generation != generation
        || p.programmed
        || now >= p.setup_deadline_us
        || c.manual_owner(now)
    {
        return SESSION;
    }
    if c.service_generation == u32::MAX {
        return CAPACITY;
    }
    let p = &mut c.startup_prime;
    p.programmed = true;
    p.pulse_started_us = now;
    p.lease_expires_us = now.wrapping_add(on.into());
    c.service_generation += 1;
    OK
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_current(
    core: Option<&Core>,
    generation: u32,
    now: u64,
) -> bool {
    core.is_some_and(|c| c.prime_current(generation, now))
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_observes_direction(
    core: Option<&Core>,
    direction: u32,
) -> bool {
    direction as usize == GICAR && core.is_some_and(|c| c.startup_prime.held())
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_startup_prime_release(
    core: Option<&mut Core>,
    generation: u32,
    _now: u64,
    queue_off: bool,
) -> bool {
    core.is_some_and(|c| c.release_prime(generation, queue_off))
}
