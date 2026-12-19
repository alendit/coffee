//! Bounded two-direction framer. Pin one descriptor at the header and
//! replay a malformed candidate's suffix iteratively before consuming input.
use super::*;

impl Event {
    fn raw(&mut self, port: Port, bytes: &[u8], time: u64) {
        self.ready = true;
        self.direction = port as u8;
        self.length = bytes.len() as u8;
        self.output_length = self.length;
        self.rx_us = time;
        let _ = copy_prefix(&mut self.original, bytes);
        let _ = copy_prefix(&mut self.output, bytes);
    }
}

impl StartupPrime {
    fn expired(&self, now: u64) -> bool {
        now >= if self.programmed {
            self.lease_expires_us
        } else {
            self.setup_deadline_us
        }
    }
}

impl Core {
    fn observe(&mut self, e: &Event) {
        self.observation_sequence = self.observation_sequence.wrapping_add(1);
        if self.observation_count >= 32 {
            self.observation_lost = self.observation_lost.wrapping_add(1);
            return;
        }
        let i = self.observation_head.wrapping_add(self.observation_count) % 32;
        let o = &mut self.observations[i as usize];
        o.clear();
        o.sequence = self.observation_sequence;
        o.frame_id = e.frame_id;
        o.generation = e.generation;
        o.rule_id = e.rule_id;
        o.direction = e.direction;
        o.action = e.action;
        o.length = e.length;
        o.rx_us = e.rx_us;
        o.original = e.original;
        self.observation_count += 1;
    }

    fn unpin(&mut self, port: Port, discard: bool) {
        let d = port as usize;
        let candidate = &mut self.framers[d].candidate;
        if candidate.pinned && candidate.uses_plan {
            let bank = &mut self.banks[(candidate.plan_bank & 1) as usize];
            bank.references = bank.references.saturating_sub(1);
        }
        if discard {
            self.pending_service[d].clear();
        }
        candidate.clear();
    }

    fn observe_startup(&mut self, port: Port, e: &Event) {
        let p = &self.startup_prime;
        if !p.held() {
            return;
        }
        let Some(data) = e.original.get(..e.length as usize) else {
            return;
        };
        let d = port as usize;
        if !protocol::FRAMES[d].0.accepts(data) {
            return;
        }
        if d == LCC {
            if e.original[2] & PATH != 0 || p.safe_off_pending {
                self.preempt();
            } else if p.active && p.expired(e.frame_ready_us) {
                self.release_prime(p.generation, false);
            }
        } else if e.original[1] & 0x38 != 0 {
            self.preempt();
        }
    }

    fn apply_rule(&mut self, port: Port, bank: usize, e: &mut Event) {
        let d = port as usize;
        let plan = &mut self.banks[bank & 1].plan;
        let n = (e.length as usize).min(64);
        let Some(rule) = plan.rules[d]
            .iter_mut()
            .take(plan.rule_count[d] as usize)
            .find(|r| {
                (r.max_applications == 0 || r.applied_count < r.max_applications)
                    && (0..n).all(|i| e.original[i] & r.match_mask[i] == r.match_value[i])
            })
        else {
            return;
        };
        let limited = rule.max_applications != 0;
        if limited {
            rule.applied_count += 1;
        }
        let count = rule.applied_count;
        let id = rule.id;
        e.rule_id = id;
        e.action = rule.action as u8;
        let f = &mut self.framers[d];
        f.matches = f.matches.wrapping_add(1);
        match rule.action {
            DROP => {
                e.dropped = true;
                e.output_length = 0;
                f.drops = f.drops.wrapping_add(1);
            }
            REPLACE => {
                e.output = rule.replacement;
                f.edits = f.edits.wrapping_add(1);
            }
            PATCH => {
                e.patch(&rule.edit_mask, &rule.edit_value);
                e.descriptor.repair(&mut e.output);
                if e.valid_output() {
                    f.edits = f.edits.wrapping_add(1);
                } else {
                    self.executor_faults = self.executor_faults.wrapping_add(1);
                    self.revoke(false);
                    e.rule_id = 0;
                    e.pass();
                }
            }
            _ => {}
        }
        if limited {
            self.record_consumption(d, id, count);
        }
    }

    fn finish(&mut self, port: Port, e: &mut Event) {
        let d = port as usize;
        let f = &mut self.framers[d];
        let candidate = &f.candidate;
        let n = candidate.count as usize;
        let valid = candidate.descriptor.valid()
            && candidate
                .bytes
                .get(..n)
                .is_some_and(|b| candidate.descriptor.accepts(b));
        if !valid {
            f.malformed = f.malformed.wrapping_add(1);
            e.raw(port, &candidate.bytes[..1], candidate.times[0]);
            let rescan = &mut f.rescan;
            rescan.count = candidate.count.saturating_sub(1);
            rescan.index = 0;
            rescan.uses_plan = candidate.uses_plan;
            for i in 1..n.min(64) {
                rescan.bytes[i - 1] = candidate.bytes[i];
                rescan.times[i - 1] = candidate.times[i];
            }
            self.unpin(port, true);
            return;
        }
        let uses_plan = candidate.uses_plan;
        let bank = (candidate.plan_bank & 1) as usize;
        e.ready = true;
        e.control_action = true;
        e.direction = d as u8;
        e.length = candidate.count;
        e.output_length = e.length;
        e.rx_us = candidate.times[0];
        e.frame_ready_us = candidate.times[n.wrapping_sub(1) & 63];
        e.timing_flags = u8::from(e.rx_us != 0) | (u8::from(e.frame_ready_us != 0) << 1);
        self.frame_sequence = self.frame_sequence.wrapping_add(1);
        e.frame_id = self.frame_sequence;
        e.generation = if uses_plan {
            self.banks[bank].plan.generation
        } else {
            candidate.service_generation
        };
        e.descriptor = candidate.descriptor;
        let pre = &self.preinfusion;
        if candidate.uses_preinfusion
            && pre.held()
            && pre.generation == candidate.preinfusion_generation
        {
            e.preinfusion_frame = true;
            e.preinfusion_generation = pre.generation;
            e.preinfusion_shot_id = pre.shot_id;
        }
        if self.session.active {
            e.session_id = self.session.session_id;
        }
        e.original = candidate.bytes;
        e.output = candidate.bytes;
        if candidate.uses_steam_water {
            let water = &mut self.steam_water;
            e.steam_water_generation = candidate.steam_water_generation;
            if water.active
                && water.generation == e.steam_water_generation
                && e.frame_ready_us < water.lease_expires_us
            {
                if d == GICAR {
                    water.water_held = e.original[1] & 0x20 != 0;
                    water.water_rx_us = e.frame_ready_us;
                } else if e.frame_ready_us < water.water_rx_us
                    || e.frame_ready_us - water.water_rx_us > WATER_LEASE
                {
                    water.water_held = false;
                }
            }
        }
        self.observe_startup(port, e);
        if uses_plan {
            self.apply_rule(port, bank, e);
        }
        self.apply_frame(port, e);
        if !e.dropped && e.output_length == e.length {
            e.descriptor.repair(&mut e.output);
            if !e.valid_output() {
                self.executor_faults = self.executor_faults.wrapping_add(1);
                e.pass();
                e.service_action = false;
                self.pending_service[d].valid = false;
                if uses_plan {
                    self.revoke(false);
                }
            } else if e.action == PATCH as u8 {
                self.framers[d].edits = self.framers[d].edits.wrapping_add(1);
            }
        }
        self.observe(e);
        self.unpin(port, false);
    }

    fn pin(&mut self, port: Port, byte: u8, now: u64) -> bool {
        let d = port as usize;
        let live = self.live(now);
        self.expire_owners(now);
        let bank = self.active();
        let plan = &self.banks[bank].plan;
        let use_plan = live && plan.enabled[d];
        let prime = &self.startup_prime;
        let mut desc = if use_plan {
            Some(&plan.descriptors[d])
        } else {
            self.descriptor(d, byte)
        };
        if desc.is_none() && prime.held() {
            let frame = if d == LCC {
                &prime.descriptor
            } else {
                &prime.gicar_descriptor
            };
            if byte == frame.header {
                desc = Some(frame);
            }
        }
        let water = &self.steam_water;
        let water_frame = &water.descriptors[d];
        let use_water = water.active
            && now < water.lease_expires_us
            && byte == water_frame.header
            && desc.is_none_or(|frame| frame.same(water_frame));
        if use_water {
            desc = Some(water_frame);
        }
        let pre = &self.preinfusion;
        let pre_frame = &pre.descriptors[d];
        let pre_enabled = pre.enabled[d] && (pre.active || d == GICAR && pre.needs_stop());
        if desc.is_none() && pre_enabled && byte == pre_frame.header {
            desc = Some(pre_frame);
        }
        let Some(desc) = desc.filter(|frame| frame.header == byte).copied() else {
            return false;
        };
        let candidate = &mut self.framers[d].candidate;
        candidate.pinned = true;
        candidate.uses_plan = use_plan;
        candidate.uses_steam_water = use_water;
        candidate.uses_preinfusion = pre_enabled && desc.same(pre_frame);
        candidate.steam_water_generation = if use_water { water.generation } else { 0 };
        candidate.preinfusion_generation = if candidate.uses_preinfusion {
            pre.generation
        } else {
            0
        };
        candidate.service_generation = self.service_generation;
        self.candidate_sequence[d] = self.candidate_sequence[d].saturating_add(1);
        candidate.sequence = self.candidate_sequence[d];
        candidate.descriptor = desc;
        candidate.deadline_us = now.wrapping_add(desc.hold_us.into());
        if use_plan {
            candidate.plan_bank = bank as u8;
            self.adopted_generation[d] = plan.generation;
            self.banks[bank].references = self.banks[bank].references.wrapping_add(1);
        }
        self.snapshot(port, now);
        true
    }

    fn process(&mut self, port: Port, byte: u8, now: u64, e: &mut Event) -> bool {
        let d = port as usize;
        if !self.framers[d].candidate.pinned && !self.pin(port, byte, now) {
            e.raw(port, &[byte], now);
            return true;
        }
        let candidate = &mut self.framers[d].candidate;
        let i = candidate.count as usize;
        if i >= 64 {
            self.unpin(port, true);
            self.executor_faults = self.executor_faults.wrapping_add(1);
            e.raw(port, &[byte], now);
            return true;
        }
        candidate.bytes[i] = byte;
        candidate.times[i] = now;
        candidate.count += 1;
        if candidate.count < candidate.descriptor.length {
            return false;
        }
        self.finish(port, e);
        true
    }

    pub(crate) fn service_direction<'a>(
        &mut self,
        direction: u32,
        now: u64,
        out: &'a mut MaybeUninit<Event>,
    ) -> Option<&'a mut Event> {
        let port = Port::new(direction)?;
        let event = Event::empty(out);
        self.service(port, now, event).then_some(event)
    }

    #[inline(never)]
    fn service(&mut self, port: Port, now: u64, e: &mut Event) -> bool {
        let d = port as usize;
        if d == LCC {
            if self.startup_prime.active
                && (self.manual_owner(now) || self.startup_prime.expired(now))
            {
                self.preempt();
            }
            let p = &self.startup_prime;
            if p.safe_off_pending && !self.framers[d].candidate.pinned {
                e.ready = true;
                e.control_action = true;
                e.service_action = true;
                e.startup_prime = true;
                e.startup_prime_off = true;
                e.startup_prime_generation = p.safe_off_generation;
                e.direction = d as u8;
                e.length = p.descriptor.length;
                e.output_length = e.length;
                e.action = PATCH as u8;
                self.frame_sequence = self.frame_sequence.wrapping_add(1).max(1);
                e.frame_id = self.frame_sequence;
                e.generation = self.service_generation;
                e.descriptor = p.descriptor;
                e.rx_us = now;
                e.frame_ready_us = now;
                e.original = p.last_forwarded;
                e.output = p.safe_off_frame;
                return true;
            }
        }
        let live = self.live(now);
        let cmd = &mut self.injections[d];
        if cmd.pending && (!live || now >= cmd.deadline_us) {
            cmd.pending = false;
            cmd.state = 4;
            cmd.error = if live { 3 } else { 2 };
        }
        let f = &mut self.framers[d];
        let candidate = &f.candidate;
        let expired = candidate.uses_plan && !live;
        if candidate.pinned && (expired || now >= candidate.deadline_us) {
            let data = candidate
                .bytes
                .get(..candidate.count as usize)
                .unwrap_or_default();
            e.raw(port, data, candidate.times[0]);
            if now >= candidate.deadline_us {
                f.hold_expired = f.hold_expired.wrapping_add(1);
                self.expiry_service_delay_us[d] =
                    self.expiry_service_delay_us[d].max(now - candidate.deadline_us);
            }
            if expired {
                f.rescan.count = 0;
                f.rescan.index = 0;
            }
            self.unpin(port, true);
            return true;
        }
        let r = &mut f.rescan;
        if !live && r.uses_plan && r.count != 0 {
            let i = r.index as usize;
            let data = r.bytes.get(i..r.count as usize).unwrap_or_default();
            e.raw(port, data, r.times[i & 63]);
            r.count = 0;
            r.index = 0;
            return true;
        }
        false
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_service_direction(
    core: Option<&mut Core>,
    direction: u32,
    now: u64,
    out: Output<Event>,
) -> bool {
    let (Some(c), Some(out)) = (core, out) else {
        return false;
    };
    c.service_direction(direction, now, out).is_some()
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_control_feed_byte(
    core: Option<&mut Core>,
    direction: u32,
    byte: u8,
    now: u64,
    out: Output<Event>,
    consumed: Output<bool>,
) -> bool {
    let (Some(c), Some(port), Some(out), Some(consumed)) =
        (core, Port::new(direction), out, consumed)
    else {
        return false;
    };
    let (used, event) = c.feed(port, byte, now, out);
    consumed.write(used);
    event.is_some()
}

impl Core {
    pub(crate) fn receive<'a>(
        &mut self,
        direction: u32,
        byte: u8,
        now: u64,
        slot: &'a mut MaybeUninit<Event>,
    ) -> (bool, Option<&'a mut Event>) {
        let Some(port) = Port::new(direction) else {
            return (true, None);
        };
        self.feed(port, byte, now, slot)
    }

    #[inline(never)]
    fn feed<'a>(
        &mut self,
        port: Port,
        byte: u8,
        now: u64,
        out: &'a mut MaybeUninit<Event>,
    ) -> (bool, Option<&'a mut Event>) {
        let e = Event::empty(out);
        let d = port as usize;
        let startup = d == LCC
            && self.startup_prime.held()
            && (self.framers[d].candidate.pinned || byte == self.startup_prime.descriptor.header);
        if !startup && self.service(port, now, e) {
            return (false, Some(e));
        }
        loop {
            let r = &mut self.framers[d].rescan;
            if r.index >= r.count {
                break;
            }
            let i = (r.index & 63) as usize;
            let next = r.bytes[i];
            let time = r.times[i];
            r.index += 1;
            if r.index >= r.count {
                r.index = 0;
                r.count = 0;
            }
            if self.process(port, next, time, e) {
                return (false, Some(e));
            }
        }
        (true, self.process(port, byte, now, e).then_some(e))
    }
}
