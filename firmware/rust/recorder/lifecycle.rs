use super::*;

impl Recorder {
    pub(super) fn native_request(
        &mut self,
        at_us: u64,
        provisional_shot_id: Option<&[u8]>,
        provisional_start: Option<&Start>,
    ) {
        if at_us == 0 || (self.cup.active != 0) {
            return;
        }
        if (self.native_request_pending != 0)
            && self.native_request_us == at_us
            && provisional_shot_id.is_some_and(|id| self.owns_native_lifecycle(id))
        {
            return;
        }
        if self.thermal_recovery_active != 0 {
            self.close_thermal(at_us, THERMAL_CLOSE_NEW_SHOT);
        }
        self.flush_thermal_closes();
        self.owner_managed = 1;
        self.native_request_pending = 1;
        self.native_request_us = at_us;
        self.native_admission_us = 0;
        self.thermal_start = provisional_start.copied().unwrap_or(Start::EMPTY);
        if let Some(id) = provisional_shot_id.filter(|id| id.len() < self.thermal_start.id.len()) {
            copy_text(&mut self.thermal_start.id, id);
            self.thermal_start.requested_monotonic_us = at_us;
            self.thermal_start.admission_monotonic_us = at_us;
            self.thermal_start.start_monotonic_us = at_us;
        }
        self.thermal_loading_active = 0;
        self.thermal_context_emitted = 0;
        self.thermal_request_context_frozen = 1;
    }
    pub(super) fn owns_native_lifecycle(&self, id: &[u8]) -> bool {
        if id.is_empty() {
            return false;
        }
        if self.cup.active != 0 {
            same_id(&self.cup.current_start.id, id)
        } else {
            self.native_request_pending != 0 && same_id(&self.thermal_start.id, id)
        }
    }

    pub(super) fn native_admission(&mut self, at_us: u64) {
        if (self.native_request_pending == 0)
            || at_us < self.native_request_us
            || at_us == self.native_admission_us
        {
            return;
        }
        self.native_admission_us = at_us;
        if self.thermal_start.id[0] != 0 {
            self.thermal_start.admission_monotonic_us = at_us;
            self.thermal_start.start_monotonic_us = 9223372036854775807;
            self.emit_thermal_pre_context(at_us);
            self.thermal_loading_active = 1;
            self.thermal_trace_active = 1;
            self.thermal_context_emitted = 1;
        }
        self.thermal_request_context_frozen = 0;
    }

    pub(super) fn native_start(&mut self, at_us: u64) {
        if at_us == 0 || (self.cup.active != 0) || (self.native_request_pending == 0) {
            return;
        }
        if at_us < self.native_request_us {
            self.native_cancel(at_us);
            return;
        }
        if at_us != 0 {
            self.flush_pending_scale(at_us - 1);
        }
        if self.cup.tail_active != 0 {
            self.close_scale_tail(at_us, SCALE_TAIL_NEW_BREW, false);
        }
        self.start_shot(at_us);
    }

    pub(super) fn native_normal_brew_start(&mut self, at_us: u64) {
        self.cup.normal_start(at_us);
    }

    pub(super) fn native_stop(
        &mut self,
        at_us: u64,
        status: u8,
        thermal_close_reason: u8,
        stop_reason: &[u8],
    ) {
        if self.cup.active == 0 {
            self.native_cancel(at_us);
            return;
        }
        let native_owner = self.owner_managed != 0;
        self.flush_pending_scale(at_us);
        self.finish_shot(at_us, status, thermal_close_reason, stop_reason);
        if !native_owner || (self.cup.active != 0) {
            return;
        }
        self.thermal_start = self.cup.current_start;
        self.thermal_trace_active = 1;
        if thermal_close_reason == THERMAL_CLOSE_NONE {
            self.thermal_recovery_active = 1;
            self.thermal_recovery_deadline_us = if at_us > (i64::MAX as u64 - 90000000) {
                i64::MAX as u64
            } else {
                at_us + 90000000
            };
        } else {
            self.close_thermal(at_us, thermal_close_reason);
            self.flush_thermal_closes();
        }
    }

    pub(super) fn native_cancel(&mut self, at_us: u64) {
        if self.cup.active != 0 {
            return;
        }
        if (self.thermal_context_emitted != 0)
            && self.thermal_start.id[0] != 0
            && at_us >= self.native_request_us
        {
            let discard = self.writer.clear();
            discard.kind = EVENT_DISCARD;
            discard.event_at_us = at_us;
            discard.start = self.thermal_start;
            discard.start.start_monotonic_us = at_us;
            self.writer.publish();
        }
        self.native_request_pending = 0;
        self.native_request_us = 0;
        self.native_admission_us = 0;
        self.thermal_loading_active = 0;
        self.thermal_trace_active = 0;
        self.thermal_context_emitted = 0;
        self.thermal_request_context_frozen = 0;
        self.thermal_start = Start::EMPTY;
    }

    pub(super) fn native_close_thermal_recovery(&mut self, at_us: u64, reason: u8) {
        if (self.cup.active != 0) || (self.thermal_recovery_active == 0) {
            return;
        }
        self.close_thermal(at_us, reason);
        self.flush_thermal_closes();
    }

    pub(super) fn start_shot(&mut self, at_us: u64) -> bool {
        if at_us > i64::MAX as u64 {
            return false;
        }
        let start = &mut self.writer.event.start;
        *start = Start::EMPTY;
        let ready = self.writer.port.start(at_us, start);
        if (self.owner_managed != 0) && self.thermal_start.recipe_id[0] != 0 {
            let utc = if ready { start.start_utc_us } else { 0 };
            *start = self.thermal_start;
            start.start_utc_us = utc;
        } else if !ready {
            return false;
        }
        if start.id[0] == 0 || start.recipe_id[0] == 0 || start.recipe_revision == 0 {
            return false;
        }
        if (self.owner_managed != 0) && self.thermal_start.id[0] != 0 {
            copy_text(&mut start.id, &self.thermal_start.id);
        }
        start.start_monotonic_us = at_us;
        start.requested_monotonic_us = if self.native_request_pending != 0 {
            self.native_request_us
        } else {
            at_us
        };
        start.admission_monotonic_us = if self.owner_managed != 0 {
            self.native_admission_us
        } else {
            0
        };
        self.cup.begin(start);
        self.review_stats = Review::EMPTY;
        self.writer.sequence = 0;
        self.sample_index = 0;
        self.current_quality_flags = 0;
        self.all_heat_unknown = 0;
        self.last_closed_end_us = 0;
        self.latest_cycle_us = at_us;
        self.pending.count = 0;
        self.reset_interval(at_us);
        self.current_persistence_frozen = 0;
        self.current_terminal_status = ACTIVE;
        self.native_request_pending = 0;
        let event = self.writer.clear();
        event.kind = EVENT_START;
        event.event_at_us = at_us;
        event.start = self.cup.current_start;
        self.writer.deliver(&self.cup.current_start, None);
        if (self.thermal_context_emitted == 0) && self.thermal_start.id[0] == 0 {
            self.thermal_start = self.cup.current_start;
            self.thermal_trace_active = 1;
            self.thermal_loading_active = 0;
            self.thermal_recovery_active = 0;
            self.thermal_recovery_deadline_us = 0;
        } else if self.thermal_context_emitted == 0 {
            self.emit_thermal_pre_context(at_us);
        } else {
            self.thermal_start = self.cup.current_start;
            self.thermal_trace_active = 1;
            self.thermal_loading_active = 0;
            self.thermal_recovery_active = 0;
            self.thermal_recovery_deadline_us = 0;
        }
        if self.cup.current_scale_eligible != 0 {
            self.emit_scale_update(at_us);
        }
        true
    }

    pub(super) fn finish_shot(
        &mut self,
        at_us: u64,
        mut status: u8,
        thermal_close_reason: u8,
        stop_reason: &[u8],
    ) -> bool {
        if self.cup.active == 0 {
            return false;
        }
        if at_us >= self.cup.current_start.start_monotonic_us && at_us <= i64::MAX as u64 {
            self.latest_cycle_us = at_us;
            self.flush_pending_pressure(at_us);
        }
        if self.cycle_count != 0 && !(self.close_interval(at_us, true)) {
            return false;
        }
        if self.cup.active == 0 {
            return false;
        }
        if self.current_quality_flags != 0 && status == COMPLETE {
            status = INCOMPLETE;
        }
        self.current_terminal_status = status;
        let event = self.writer.clear();
        event.kind = EVENT_TERMINAL;
        event.expected_sequence = 1;
        event.event_at_us = at_us;
        event.start = self.cup.current_start;
        event.terminal_status = status;
        event.thermal_close_reason = thermal_close_reason;
        let mut reason = [0u8; 64];
        copy_text(&mut reason, stop_reason);
        event.payload.stop_reason = reason;
        event.quality_flags = self.current_quality_flags;
        event.scale_quality_flags = self.cup.scale_quality_flags;
        self.cup.end(at_us, status);
        event.detail.preinfusion = self.cup.current_preinfusion;
        event.scale_metrics = self.cup.scale_metrics_snapshot(self.cup.tail_reason, true);
        self.writer.deliver(&self.cup.current_start, None);
        self.current_persistence_frozen = if self.cup.tail_active != 0 { 0 } else { 1 };
        self.remember_current(at_us, status);
        if self.cup.tail_active == 0 {
            self.capture_completed_summary(at_us);
        }
        true
    }

    pub(super) fn qualified_cycle(
        &mut self,
        at_us: u64,
        display_temperature_c: f32,
        display_offset_c: f32,
        machine_brew_running: bool,
    ) {
        if self.machine_state_known == 0 {
            self.machine_state_known = 1;
            self.machine_brew_running = u8::from(machine_brew_running);
            self.last_machine_event_us = at_us;
            self.flush_pending_scale(at_us);
            return;
        }
        let started =
            (self.owner_managed == 0) && (self.machine_brew_running == 0) && machine_brew_running;
        let stopped =
            (self.owner_managed == 0) && (self.machine_brew_running != 0) && !machine_brew_running;
        self.machine_brew_running = u8::from(machine_brew_running);
        self.last_machine_event_us = at_us;
        if started {
            if at_us != 0 {
                self.flush_pending_scale(at_us - 1);
            }
            if self.cup.tail_active != 0 {
                self.close_scale_tail(at_us, SCALE_TAIL_NEW_BREW, false);
            }
            if !(self.start_shot(at_us)) {
                self.flush_pending_scale(at_us);
                return;
            }
            if display_temperature_c.is_finite() && display_offset_c.is_finite() {
                self.append_cycle(at_us, display_temperature_c, display_offset_c);
            } else {
                self.transport_gap(at_us, QUALITY_TEMPERATURE_MISSING | QUALITY_TELEMETRY_GAP);
            }
            self.flush_pending_scale(at_us);
            return;
        }
        if self.cup.active == 0 {
            self.flush_pending_scale(at_us);
            self.flush_pending_pressure(at_us);
            return;
        }
        if !(display_temperature_c.is_finite()) || !(display_offset_c.is_finite()) {
            self.transport_gap(at_us, QUALITY_TEMPERATURE_MISSING | QUALITY_TELEMETRY_GAP);
        } else {
            self.append_cycle(at_us, display_temperature_c, display_offset_c);
        }
        self.flush_pending_scale(at_us);
        if stopped && (self.cup.active != 0) {
            self.finish_shot(at_us, COMPLETE, THERMAL_CLOSE_NONE, &[]);
        }
    }

    pub(super) fn uart_run_boundary(&mut self, at_us: u64) {
        self.owner_managed = 0;
        self.native_request_pending = 0;
        if (self.cup.active != 0) || (self.cup.tail_active != 0) {
            self.transport_gap(
                at_us,
                (QUALITY_TELEMETRY_GAP | QUALITY_HEAT_LOSS) | QUALITY_HEAT_UNKNOWN_ALL,
            );
        } else {
            self.parser.reset();
        }
        self.current_persistence_frozen = 1;
        self.machine_state_known = 0;
        self.machine_brew_running = 0;
        self.last_machine_event_us = 0;
        self.cup.reset();
    }

    pub(super) fn profile_transition(&mut self, shot_id: &[u8], at_us: u64, entry: &TraceEntry) {
        if (self.cup.active == 0)
            || !self.writer.port.available()
            || !same_id(shot_id, &self.cup.current_start.id)
            || at_us < self.cup.current_start.start_monotonic_us
        {
            return;
        }
        let event = self.writer.clear();
        event.kind = EVENT_PROFILE;
        event.start = self.cup.current_start;
        event.event_at_us = at_us;
        event.detail.profile = TraceEntry {
            elapsed_ms: ((at_us - self.cup.current_start.start_monotonic_us) / 1000) as u32,
            ..*entry
        };
        if !self.writer.publish() {
            self.current_quality_flags |= QUALITY_STORAGE_LOSS;
        }
    }

    pub(super) fn discard_current(
        &mut self,
        at_us: u64,
        expected_start_us: u64,
        discarded_shot_id: &mut [u8],
    ) -> bool {
        let current_start_valid = self.cup.current_start.id[0] != 0
            && self.cup.current_start.start_monotonic_us != 0
            && expected_start_us != 0
            && self.cup.current_start.start_monotonic_us == expected_start_us;
        if !current_start_valid {
            return false;
        }
        let active_current = (self.cup.active != 0) || (self.cup.tail_active != 0);
        let completed_current = expected_start_us != 0
            && (self.completed_summary.available != 0)
            && same_id(&self.completed_summary.shot_id, &self.cup.current_start.id);
        if !active_current && !completed_current {
            return false;
        }
        copy_text(discarded_shot_id, &self.cup.current_start.id);
        let seq = self.writer.sequence.wrapping_add(1);
        let discard = self.writer.clear();
        discard.kind = EVENT_DISCARD;
        discard.sequence = seq;
        discard.event_at_us = if at_us < self.cup.current_start.start_monotonic_us {
            self.cup.current_start.start_monotonic_us
        } else {
            at_us
        };
        discard.start = self.cup.current_start;
        self.writer.publish();
        for span in &mut self.recent {
            if span.valid != 0 && same_id(&span.start.id, &self.cup.current_start.id) {
                span.valid = 0;
            }
        }
        if completed_current {
            self.completed_summary = Completed::EMPTY;
        }
        self.current_terminal_status = 0;
        self.current_persistence_frozen = 1;
        self.writer.sequence = 0;
        self.sample_interval_start_us = at_us;
        self.last_closed_end_us = 0;
        self.latest_cycle_us = at_us;
        self.signed_temperature_sum_milli_c = 0;
        self.signed_display_offset_sum_milli_c = 0;
        self.cycle_count = 0;
        self.temperature_observations = 0;
        self.sample_index = 0;
        self.machine_state_known = 1;
        self.machine_brew_running = 0;
        self.last_machine_event_us = at_us;
        self.all_heat_unknown = 0;
        self.current_quality_flags = 0;
        self.pending.count = 0;
        self.pending_scale.count = 0;
        self.pending_scale_unreported = 0;
        self.pending_scale_drop_first_us = 0;
        self.pending_scale_drop_last_us = 0;
        self.parser.reset();
        self.cup.reset();
        true
    }
}
