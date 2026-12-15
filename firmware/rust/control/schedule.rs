//! Snapshot contributions at the first byte. Advance a sequence once per
//! validated frame and recheck cancellation at transmission time.
use super::*;

impl Program {
    fn advance(&mut self) {
        if !self.active || self.hold || self.kind != 0 {
            return;
        }
        // Sequence programs are initialized by service_program.
        let s = unsafe { &mut self.data.sequence };
        if s.frames_remaining > 1 {
            s.frames_remaining -= 1;
            return;
        }
        if s.step_index.saturating_add(1) < s.step_count {
            s.step_index += 1;
        } else if self.repeat {
            s.step_index = 0;
        } else {
            self.active = false;
            return;
        }
        if let Some(step) = s.steps.get(s.step_index as usize) {
            s.frames_remaining = step.duration_frames;
        } else {
            self.active = false;
        }
    }

    fn values(&self, now: u64, out: &mut [u8; 64]) -> bool {
        // Only the program kind selected by the owner is active in the union.
        match self.kind {
            0 => {
                let s = unsafe { &self.data.sequence };
                let Some(step) = s.steps.get(s.step_index as usize) else {
                    return false;
                };
                *out = step.values;
            }
            1 => {
                let w = unsafe { &self.data.window };
                if w.period_us == 0 {
                    return false;
                }
                let on = now >= w.origin_us
                    && (w.on_us == w.period_us
                        || (w.on_us != 0
                            && (now - w.origin_us) % u64::from(w.period_us) < u64::from(w.on_us)));
                if on {
                    let Some(b) = out.get_mut(w.value_offset as usize) else {
                        return false;
                    };
                    *b = w.on_value;
                }
            }
            _ => return false,
        }
        true
    }
}

impl Event {
    pub(super) fn patch(&mut self, masks: &[u8; 64], values: &[u8; 64]) {
        for i in 0..(self.length as usize).min(64) {
            self.output[i] = self.output[i] & !masks[i] | values[i] & masks[i];
        }
    }

    fn add_owner(&mut self, id: u32) {
        if let Some(slot) = self
            .service_owner_ids
            .get_mut(self.service_owner_count as usize)
        {
            *slot = id;
            self.service_owner_count += 1;
        }
    }
}

impl Core {
    pub(super) fn snapshot(&mut self, port: Port, now: u64) {
        let d = port as usize;
        let pending = &mut self.pending_service[d];
        pending.clear();
        // Pinning the candidate already expired any stale owners at now.
        let candidate = &self.framers[d].candidate;
        for o in &self.owners {
            let program = &o.programs[d];
            if !o.active
                || !o.enabled[d]
                || !o.descriptors[d].same(&candidate.descriptor)
                || !program.active
                || candidate.sequence < program.first_candidate_sequence
                || program.frames_to_skip != 0
            {
                continue;
            }
            let Some(item) = pending.contributions.get_mut(pending.count as usize) else {
                self.executor_faults = self.executor_faults.wrapping_add(1);
                return;
            };
            item.owner_id = o.owner_id;
            item.owner_token = o.token;
            item.cancel_generation = o.cancel_generation[d];
            item.program_generation = program.generation;
            item.masks = o.masks[d];
            if program.values(now, &mut item.values) {
                pending.count += 1;
            } else {
                self.executor_faults = self.executor_faults.wrapping_add(1);
            }
        }
        let p = &self.startup_prime;
        if d == LCC
            && p.active
            && candidate.sequence >= p.first_candidate_sequence
            && p.descriptor.same(&candidate.descriptor)
        {
            pending.startup_prime = 1;
            pending.startup_prime_generation = p.generation;
            pending.startup_prime_on =
                u8::from(p.programmed && now >= p.pulse_started_us && now < p.lease_expires_us);
        }
    }

    fn apply_contributions(
        &mut self,
        port: Port,
        event: &mut Event,
        now: u64,
        advance: bool,
    ) -> bool {
        let d = port as usize;
        let mut applied = false;
        let pending = &self.pending_service[d];
        for item in pending.contributions.iter().take(pending.count as usize) {
            let Some(o) = self
                .owners
                .iter()
                .find(|o| o.active && o.owner_id == item.owner_id)
            else {
                continue;
            };
            if now >= o.lease_expires_us
                || o.token != item.owner_token
                || o.cancel_generation[d] != item.cancel_generation
            {
                continue;
            }
            // Keep the Brew + Water chord together unless another owner
            // has an independent, live claim on Water.
            let withhold = d == GICAR
                && item.owner_id == BUTTON_OWNER
                && item.values[1] & 8 == 0
                && event.original[1] & 0x28 == 0x28
                && !self.owners.iter().any(|o| {
                    o.active
                        && now < o.lease_expires_us
                        && o.enabled[GICAR]
                        && o.masks[GICAR][1] & 0x20 != 0
                });
            event.patch(&item.masks, &item.values);
            if withhold {
                event.output[1] &= !0x20;
            }
            event.add_owner(item.owner_id);
            if advance {
                if let Some(o) = self
                    .owners
                    .iter_mut()
                    .find(|o| o.active && o.owner_id == item.owner_id)
                {
                    let p = &mut o.programs[d];
                    if p.generation == item.program_generation {
                        p.advance();
                    }
                }
            }
            applied = true;
        }
        applied
    }

    fn apply_prime(&self, port: Port, event: &mut Event, now: u64) -> bool {
        let pending = &self.pending_service[port as usize];
        if port as usize != LCC
            || pending.startup_prime == 0
            || event.length < 3
            || !self.prime_current(pending.startup_prime_generation, now)
        {
            return false;
        }
        event.output[2] = (event.output[2] & !PATH)
            | if pending.startup_prime_on != 0 {
                0x10
            } else {
                0
            };
        event.startup_prime = true;
        event.startup_prime_generation = pending.startup_prime_generation;
        true
    }

    pub(super) fn apply_frame(&mut self, port: Port, event: &mut Event) {
        let d = port as usize;
        let now = event.frame_ready_us;
        self.expire_owners(now);
        self.validated_frames[d] = self.validated_frames[d].wrapping_add(1);
        for o in &mut self.owners {
            let p = &mut o.programs[d];
            if o.active
                && o.enabled[d]
                && p.active
                && self.framers[d].candidate.sequence >= p.first_candidate_sequence
            {
                p.frames_to_skip = p.frames_to_skip.saturating_sub(1);
            }
        }
        let applied = self.apply_contributions(port, event, now, true);
        let primed = self.apply_prime(port, event, now);
        let pending = &mut self.pending_service[d];
        pending.frame_id = event.frame_id;
        pending.valid = pending.count != 0 || primed;
        event.service_action = applied || primed;
        if event.service_action {
            event.action = PATCH as u8;
            event.descriptor.repair(&mut event.output);
        }
    }

    pub(super) fn reauthorize(&mut self, port: Port, event: &mut Event, now: u64, live: bool) {
        if !(live && event.rule_id != 0 && event.action != 0 && event.output_length == event.length)
        {
            event.restore_bytes();
        }
        event.service_owner_count = 0;
        event.startup_prime = false;
        let pending = &self.pending_service[port as usize];
        let mut applied = false;
        if pending.valid && pending.frame_id == event.frame_id {
            if live {
                applied = self.apply_contributions(port, event, now, false);
            }
            applied |= self.apply_prime(port, event, now);
        }
        event.descriptor.repair(&mut event.output);
        event.output_length = event.length;
        if !event.valid_output() {
            self.executor_faults = self.executor_faults.wrapping_add(1);
            event.restore_bytes();
            applied = false;
        }
        event.action = u8::from(applied);
    }
}
