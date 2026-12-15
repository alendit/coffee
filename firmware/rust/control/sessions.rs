//! Session leases, two-bank plan publication and one outstanding injection
//! per direction. A frame keeps its original bank pinned until completion.
use super::*;

impl Core {
    fn clear_owners(&mut self) {
        self.owners.clear();
        self.service_descriptors.clear();
        self.service_descriptor_set = [false; 2];
        self.service_mode = false;
    }

    pub(super) fn revoke(&mut self, expired: bool) {
        self.session.active = false;
        self.session.expired = expired;
        self.session.service_session = false;
        self.clear_owners();
    }

    pub(super) fn live(&mut self, now: u64) -> bool {
        if self.session.active && now >= self.session.lease_expires_us {
            self.session.expiry_service_delay_us = now - self.session.lease_expires_us;
            self.revoke(true);
        }
        self.session.active && !self.session.expired
    }

    fn open(
        &mut self,
        id: &[u8],
        runtime: &[u8],
        profile: &[u8],
        generation: u32,
        expires: u64,
        service: bool,
    ) -> u32 {
        if self.session.active {
            return BUSY;
        }
        if matches_id(&self.session.session_id, id) {
            return SESSION;
        }
        for d in 0..2 {
            let f = &self.framers[d];
            if (f.candidate.pinned && f.candidate.uses_plan)
                || (f.rescan.count != 0 && f.rescan.uses_plan)
                || self.injections[d].state == 2
            {
                return BUSY;
            }
        }
        if !service {
            self.preempt();
        }
        self.banks.clear();
        self.active_bank = 0;
        self.clear_owners();
        self.validated_frames = [0; 2];
        self.service_generation = 0;
        self.consumed_ids.clear();
        self.consumed_id_count = 0;
        self.injections.clear();
        self.adopted_generation = [0; 2];
        self.expiry_service_delay_us = [0; 2];
        self.session_descriptors.clear();
        self.session_descriptor_set = [false; 2];
        self.observations.clear();
        self.observation_head = 0;
        self.observation_count = 0;
        self.observation_sequence = 0;
        self.observation_lost = 0;
        self.frame_sequence = 0;
        self.executor_faults = 0;
        let s = &mut self.session;
        s.clear();
        s.active = true;
        s.service_session = service;
        s.run_generation = generation;
        s.lease_expires_us = expires;
        copy_id(&mut s.session_id, id);
        copy_id(&mut s.runtime_id, runtime);
        copy_id(&mut s.profile_revision, profile);
        OK
    }

    pub(super) fn record_consumption(&mut self, d: usize, id: u32, count: u8) {
        if let Some(entry) = consumed(&mut self.consumed_ids, self.consumed_id_count, d, id) {
            entry.applied_count = entry.applied_count.max(count);
            for bank in &mut self.banks {
                let p = &mut bank.plan;
                let Some(rules) = p.rules.get_mut(d) else {
                    return;
                };
                for rule in rules.iter_mut().take(p.rule_count[d] as usize) {
                    if rule.id == id {
                        rule.applied_count = rule.applied_count.max(entry.applied_count);
                    }
                }
            }
        }
    }

    fn publish(&mut self, plan: &Plan, expected: u32, now: u64, out: Output<u32>) -> u32 {
        if !self.live(now) {
            return EXPIRED;
        }
        self.expire_water(now);
        if self.service_mode || self.session.service_session {
            return BUSY;
        }
        if expected != self.plan().generation {
            return GENERATION;
        }
        let water = &self.steam_water;
        if water.active && plan.conflicts(&water.masks)
            || self.preinfusion.held() && plan.conflicts(&self.preinfusion.masks())
        {
            return CONFLICT;
        }
        if water.active {
            for d in 0..2 {
                if plan.enabled[d] && !water.descriptors[d].same(&plan.descriptors[d]) {
                    return CONFLICT;
                }
            }
        }
        for d in 0..2 {
            if plan.enabled[d]
                && self.session_descriptor_set[d]
                && !self.session_descriptors[d].same(&plan.descriptors[d])
            {
                return PROFILE;
            }
        }
        let inactive = 1 - self.active();
        let Some(bank) = self.banks.get_mut(inactive) else {
            return INVALID;
        };
        if bank.references != 0 {
            return BUSY;
        }
        // Stage into the unused bank. Failure leaves the active plan and
        // consumption history untouched. The bank is too large for the stack.
        let next = &mut bank.plan;
        *next = *plan;
        next.generation = expected.wrapping_add(1);
        if next.generation == 0 {
            return CAPACITY;
        }
        let mut count = self.consumed_id_count;
        // New entries are appended after the committed count. Roll back
        // those entries on capacity failure before making the bank visible.
        for d in 0..2 {
            for rule in next.rules[d].iter_mut().take(next.rule_count[d] as usize) {
                if let Some(entry) = consumed(&mut self.consumed_ids, count, d, rule.id) {
                    rule.applied_count = entry.applied_count;
                } else if rule.max_applications != 0 {
                    let Some(slot) = self.consumed_ids.get_mut(count as usize) else {
                        for added in self
                            .consumed_ids
                            .iter_mut()
                            .skip(self.consumed_id_count as usize)
                        {
                            added.used = false;
                            added.direction = 0;
                            added.rule_id = 0;
                            added.applied_count = 0;
                        }
                        return CAPACITY;
                    };
                    *slot = ConsumedId {
                        used: true,
                        direction: d as u8,
                        rule_id: rule.id,
                        applied_count: 0,
                    };
                    count += 1;
                }
            }
        }
        self.consumed_id_count = count;
        self.active_bank = inactive as u8;
        for d in 0..2 {
            if next.enabled[d] && !self.session_descriptor_set[d] {
                self.session_descriptors[d] = next.descriptors[d];
                self.session_descriptor_set[d] = true;
            }
        }
        if let Some(out) = out {
            out.write(next.generation);
        }
        OK
    }
}

fn consumed(history: &mut [ConsumedId], count: u8, d: usize, id: u32) -> Option<&mut ConsumedId> {
    history
        .iter_mut()
        .take(count as usize)
        .find(|e| e.used && e.direction as usize == d && e.rule_id == id)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_open_with_role(
    core: Option<&mut Core>,
    id: *const u8,
    runtime: *const u8,
    profile: *const u8,
    generation: u32,
    now: u64,
    ms: u32,
    service: bool,
) -> u32 {
    let (Some(c), Some(id), Some(runtime), Some(profile)) = (
        core,
        unsafe { name(id, 64) },
        unsafe { name(runtime, 65) },
        unsafe { name(profile, 65) },
    ) else {
        return INVALID;
    };
    if id.is_empty() || runtime.is_empty() || profile.is_empty() || generation == 0 || !lease(ms) {
        return INVALID;
    }
    c.open(id, runtime, profile, generation, deadline(now, ms), service)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_open(
    core: Option<&mut Core>,
    id: *const u8,
    runtime: *const u8,
    profile: *const u8,
    generation: u32,
    now: u64,
    ms: u32,
) -> u32 {
    unsafe { coffee_control_open_with_role(core, id, runtime, profile, generation, now, ms, false) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_close(core: Option<&mut Core>, id: *const u8) -> u32 {
    let Some(c) = core else {
        return INVALID;
    };
    if id.is_null() {
        return INVALID;
    }
    if !c.session.active || !unsafe { c.matches(id) } {
        return SESSION;
    }
    c.close();
    OK
}

impl Core {
    pub(super) fn close(&mut self) {
        self.revoke(false);
        for cmd in &mut self.injections {
            if cmd.pending {
                cmd.pending = false;
                cmd.state = 4;
                cmd.error = 2;
            }
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_renew(
    core: Option<&mut Core>,
    id: *const u8,
    now: u64,
    ms: u32,
    out: Output<u64>,
) -> u32 {
    let Some(c) = core else {
        return INVALID;
    };
    if id.is_null() || !lease(ms) {
        return INVALID;
    }
    if !unsafe { c.matches(id) } {
        return SESSION;
    }
    if !c.live(now) {
        return EXPIRED;
    }
    c.session.lease_expires_us = deadline(now, ms);
    if let Some(out) = out {
        out.write(c.session.lease_expires_us);
    }
    OK
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_publish(
    core: Option<&mut Core>,
    id: *const u8,
    plan: Option<&Plan>,
    expected: u32,
    now: u64,
    out: Output<u32>,
) -> u32 {
    let (Some(c), Some(plan)) = (core, plan) else {
        return INVALID;
    };
    if id.is_null() || !plan.valid() {
        return INVALID;
    }
    if !unsafe { c.matches(id) } {
        return SESSION;
    }
    c.publish(plan, expected, now, out)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_inject(
    core: Option<&mut Core>,
    id: *const u8,
    direction: u32,
    bytes: *const u8,
    len: usize,
    request: u32,
    now: u64,
    ms: u32,
) -> u32 {
    let Some(c) = core else {
        return INVALID;
    };
    let d = direction as usize;
    if d >= 2 || id.is_null() || bytes.is_null() || request == 0 || !lease(ms) {
        return INVALID;
    }
    if !unsafe { c.matches(id) } {
        return SESSION;
    }
    if !c.live(now) {
        return EXPIRED;
    }
    if c.session.service_session {
        return BUSY;
    }
    let p = c.plan();
    let descriptor = &p.descriptors[d];
    if !p.enabled[d] || !descriptor.valid() || len != descriptor.length as usize {
        return INVALID;
    }
    // Borrow the caller's validated extent once. Authorization and copying
    // must use exactly the same bytes.
    let frame = unsafe { core::slice::from_raw_parts(bytes, len) };
    if !descriptor.accepts(frame) {
        return INVALID;
    }
    let cmd = &mut c.injections[d];
    if cmd.pending {
        return BUSY;
    }
    cmd.clear();
    cmd.pending = true;
    cmd.request_id = request;
    cmd.deadline_us = deadline(now, ms);
    cmd.state = 1;
    cmd.length = len as u8;
    let _ = copy_prefix(&mut cmd.bytes, frame);
    OK
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_take_injection(
    core: Option<&mut Core>,
    direction: u32,
    boundary: u32,
    now: u64,
    out: Output<Event>,
) -> bool {
    let (Some(c), Some(out)) = (core, out) else {
        return false;
    };
    let d = direction as usize;
    if d >= 2 || boundary == 0 || !c.injections[d].pending {
        return false;
    }
    let live = c.live(now);
    let generation = c.plan().generation;
    let cmd = &mut c.injections[d];
    if !live || now >= cmd.deadline_us {
        cmd.pending = false;
        cmd.state = 4;
        cmd.error = if now >= cmd.deadline_us { 3 } else { 2 };
        return false;
    }
    let event = Event::empty(out);
    event.ready = true;
    event.control_action = true;
    event.injection = true;
    event.direction = d as u8;
    event.length = cmd.length;
    event.output_length = cmd.length;
    event.request_id = cmd.request_id;
    event.frame_id = boundary;
    event.generation = generation;
    event.rx_us = now;
    event.session_id = c.session.session_id;
    event.original = cmd.bytes;
    event.output = cmd.bytes;
    cmd.pending = false;
    cmd.state = 2;
    cmd.boundary_frame_id = boundary;
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_finish_injection(
    core: Option<&mut Core>,
    direction: u32,
    request: u32,
    enqueued: usize,
    complete: bool,
    cancelled: bool,
) {
    let Some(cmd) = core.and_then(|c| c.injections.get_mut(direction as usize)) else {
        return;
    };
    if cmd.request_id != request {
        return;
    }
    cmd.enqueued = enqueued.min(u16::MAX as usize) as u16;
    cmd.state = if complete { 3 } else { 4 };
    cmd.error = if complete {
        0
    } else if cancelled && enqueued == 0 {
        2
    } else {
        4
    };
}
