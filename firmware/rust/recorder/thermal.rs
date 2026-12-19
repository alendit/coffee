use super::*;

impl Recorder {
    pub(super) fn thermal_cup_onset(&self) -> u64 {
        if self.thermal_trace_active != 0 && self.cup.scale_metrics.has_cup_onset != 0 {
            self.cup.scale_metrics.cup_onset_us
        } else {
            0
        }
    }
    fn emit_thermal(&mut self, extracting: bool, at_us: u64, mut sample: ThermalSample) {
        let start = if extracting {
            &self.cup.current_start
        } else {
            &self.thermal_start
        };
        sample.lost_before = self.thermal_lost;
        if self
            .writer
            .thermal(start, at_us, &sample, self.thermal_trace_index)
        {
            self.thermal_trace_index = self.thermal_trace_index.wrapping_add(1);
            self.thermal_lost = 0;
        } else {
            self.thermal_lost = self.thermal_lost.saturating_add(1);
        }
    }
    pub(super) fn flush_thermal_closes(&mut self) {
        if !self.writer.port.available() {
            return;
        }
        for pending in &mut self.thermal_closes {
            if pending.valid == 0 {
                continue;
            }
            if self.writer.thermal(
                &pending.start,
                pending.at_us,
                &pending.sample,
                pending.trace_index,
            ) {
                pending.valid = 0;
            } else {
                pending.sample.lost_before = pending.sample.lost_before.saturating_add(1);
            }
        }
    }
    #[inline(never)]
    pub(super) fn thermal_observation(&mut self, observation: &ThermalObservation) {
        if observation.at_us == 0 || observation.at_us > i64::MAX as u64 {
            return;
        }
        self.flush_thermal_closes();
        if self.thermal_request_context_frozen == 0 {
            let append_at = (((self.thermal_pre_context_head as i32)
                + (self.thermal_pre_context_count as i32))
                % 32) as u8;
            if self.thermal_pre_context_count < 32 {
                self.thermal_pre_context[usize::from(append_at & 31)] = *observation;
                self.thermal_pre_context_count = self.thermal_pre_context_count.wrapping_add(1);
            } else {
                self.thermal_pre_context[usize::from(self.thermal_pre_context_head & 31)] =
                    *observation;
                self.thermal_pre_context_head =
                    (((self.thermal_pre_context_head as u32) + 1) % 32) as u8;
            }
        }
        if (self.thermal_trace_active != 0) && (self.cup.active != 0) {
            let mut sample: ThermalSample = observation.sample;
            sample.phase = THERMAL_EXTRACTION;
            self.emit_thermal(true, observation.at_us, sample);
        } else if self.thermal_loading_active != 0 {
            let mut sample: ThermalSample = observation.sample;
            sample.phase = THERMAL_LOADING;
            self.emit_thermal(false, observation.at_us, sample);
        } else if self.thermal_recovery_active != 0 {
            if self.thermal_recovery_deadline_us != 0
                && observation.at_us > self.thermal_recovery_deadline_us
            {
                self.close_thermal(observation.at_us, THERMAL_CLOSE_RECOVERY_COMPLETE);
                self.flush_thermal_closes();
                return;
            }
            let mut sample: ThermalSample = observation.sample;
            sample.phase = THERMAL_RECOVERY;
            self.emit_thermal(false, observation.at_us, sample);
        }
    }

    pub(super) fn emit_thermal_pre_context(&mut self, at_us: u64) {
        if (self.owner_managed == 0) || at_us == 0 {
            return;
        }
        if self.thermal_start.id[0] == 0 {
            self.thermal_start = self.cup.current_start;
        }
        self.thermal_trace_index = 0;
        self.thermal_lost = 0;
        self.thermal_trace_active = 1;
        self.thermal_recovery_active = 0;
        self.thermal_recovery_deadline_us = 0;
        let request_us = if self.thermal_start.requested_monotonic_us != 0 {
            self.thermal_start.requested_monotonic_us
        } else {
            at_us
        };
        let oldest_us = request_us.saturating_sub(30000000);
        for i in 0..(self.thermal_pre_context_count as usize) {
            let slot = (((self.thermal_pre_context_head as i32) + (i as i32)) % 32) as u8;
            let observation: ThermalObservation = self.thermal_pre_context[usize::from(slot & 31)];
            if observation.at_us < oldest_us || observation.at_us >= at_us {
                continue;
            }
            let mut sample: ThermalSample = observation.sample;
            sample.phase = if observation.at_us < request_us {
                THERMAL_PRE_CONTEXT
            } else {
                THERMAL_LOADING
            };
            self.emit_thermal(false, observation.at_us, sample);
        }
        self.thermal_context_emitted = 1;
    }

    pub(super) fn close_thermal(&mut self, at_us: u64, reason: u8) {
        if (self.thermal_trace_active == 0) && (self.thermal_recovery_active == 0)
            || reason == THERMAL_CLOSE_NONE
            || at_us == 0
        {
            return;
        }
        let slot = self.thermal_close_next;
        let pending = &mut self.thermal_closes[usize::from(slot & 1)];
        if pending.valid != 0 {
            if self.thermal_lost != u32::MAX {
                self.thermal_lost = self.thermal_lost.wrapping_add(1);
            }
            self.thermal_trace_active = 0;
            self.thermal_recovery_active = 0;
            self.thermal_recovery_deadline_us = 0;
            return;
        }
        pending.sample = ThermalSample::EMPTY;
        pending.start = self.thermal_start;
        pending.trace_index = self.thermal_trace_index;
        pending.at_us = at_us;
        pending.sample.lost_before = self.thermal_lost;
        pending.sample.phase = THERMAL_CLOSE;
        pending.sample.close_reason = reason;
        pending.valid = 1;
        self.thermal_close_next = (slot ^ 1) & 1;
        self.thermal_trace_active = 0;
        self.thermal_recovery_active = 0;
        self.thermal_recovery_deadline_us = 0;
    }
}
