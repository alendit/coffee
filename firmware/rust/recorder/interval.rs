use super::*;

fn rounded(value: f64) -> i64 {
    unsafe extern "C" {
        fn llround(x: f64) -> i64;
    }
    unsafe { llround(value) }
}
impl Recorder {
    pub(super) fn transport_gap(&mut self, at_us: u64, quality: u32) {
        self.parser.reset();
        if self.cup.active == 0 {
            return;
        }
        let at = at_us.max(self.latest_cycle_us);
        self.flush_pending_scale(at);
        let flags = quality | QUALITY_TELEMETRY_GAP;
        if flags & QUALITY_HEAT_UNKNOWN_ALL != 0 {
            self.report_all_heat_unknown(at, flags);
        } else if !self.emit_current_quality(at, flags) {
            return;
        }
        if self.cup.active == 0 {
            return;
        }
        self.pending.count = 0;
        self.reset_interval(at);
        self.latest_cycle_us = at;
        // Stock shots rely on machine edges. A native shot has an explicit
        // terminal event even when its history is incomplete.
        if self.owner_managed == 0 {
            self.finish_shot(at, INTERRUPTED, THERMAL_CLOSE_NONE, &[]);
        }
    }
    #[inline(never)]
    pub(super) fn capture_output(&mut self, record: &Record) {
        let mut values = [0; 64];
        let count = self.parser.observe(record, &mut values);
        for &value in values.iter().take(count) {
            if value > 1 {
                self.output_failure(record.tx_fifo_enqueued_us, QUALITY_HEAT_LOSS);
            } else {
                self.record_heater(value != 0, record.tx_fifo_enqueued_us);
            }
        }
    }
    pub(super) fn append_cycle(
        &mut self,
        at_us: u64,
        temperature_c: f32,
        display_offset_c: f32,
    ) -> bool {
        if self.cup.active == 0 {
            return false;
        }
        if !(temperature_c.is_finite())
            || !(display_offset_c.is_finite())
            || at_us > i64::MAX as u64
            || at_us < self.sample_interval_start_us
        {
            self.transport_gap(at_us, QUALITY_TELEMETRY_GAP | QUALITY_TEMPERATURE_MISSING);
            return false;
        }
        if self.latest_cycle_us != 0 && at_us < self.latest_cycle_us {
            self.transport_gap(self.latest_cycle_us, QUALITY_TELEMETRY_GAP);
            return false;
        }
        self.latest_cycle_us = at_us;
        let scaled: f64 = (temperature_c as f64) * 1000.0;
        self.signed_temperature_sum_milli_c += rounded(scaled);
        let offset_scaled: f64 = (display_offset_c as f64) * 1000.0;
        self.signed_display_offset_sum_milli_c += rounded(offset_scaled);
        self.temperature_observations = self.temperature_observations.wrapping_add(1);
        self.cycle_count = self.cycle_count.wrapping_add(1);
        if self.cycle_count == 5 {
            return self.close_interval(at_us, false);
        }
        true
    }

    pub(super) fn close_interval(&mut self, at_us: u64, partial: bool) -> bool {
        if (self.cup.active == 0) || self.cycle_count == 0 || at_us > i64::MAX as u64 {
            return self.cycle_count == 0;
        }
        let heat = self.collect_pending(at_us);
        let heater_count = heat.count;
        let heater_on = heat.on;
        let heat_invalid = heat.invalid;
        let mut sample_quality = heat.flags;
        if self.temperature_observations == 0 {
            sample_quality |= QUALITY_TEMPERATURE_MISSING;
        }
        let event = self.writer.clear();
        event.kind = EVENT_SAMPLE;
        event.event_at_us = at_us;
        event.start = self.cup.current_start;
        event.sample_index = self.sample_index;
        event.interval_start_us = self.sample_interval_start_us;
        event.interval_end_us = at_us;
        event.cycle_count = self.cycle_count;
        event.temperature_observations = self.temperature_observations;
        event.temperature_valid = u8::from(self.temperature_observations != 0);
        if event.temperature_valid != 0 {
            event.temperature_mean_c = (((self.signed_temperature_sum_milli_c as f64)
                / (self.temperature_observations as f64))
                / 1000.0) as f32;
            event.display_offset_mean_c = (((self.signed_display_offset_sum_milli_c as f64)
                / (self.temperature_observations as f64))
                / 1000.0) as f32;
        }
        event.heater_observations = heater_count;
        event.heat_valid = u8::from(heater_count != 0 && !heat_invalid);
        if event.heat_valid != 0 {
            event.heater_percent = (((heater_on as f64) * 100.0) / (heater_count as f64)) as f32;
        }
        event.quality_flags = sample_quality;
        if partial && self.cycle_count >= 5 {
            event.quality_flags |= QUALITY_SEQUENCE_GAP;
        }
        self.current_quality_flags |= event.quality_flags;
        self.writer.deliver(&self.cup.current_start, None);
        let event = &self.writer.event;
        if event.quality_flags == 0 {
            if (event.temperature_valid != 0)
                && event.temperature_mean_c >= 0.0
                && event.temperature_mean_c <= 150.0
            {
                if self.review_stats.temperature_intervals == 0 {
                    self.review_stats.temperature_min_c = event.temperature_mean_c;
                    self.review_stats.temperature_max_c = event.temperature_mean_c;
                } else {
                    self.review_stats.temperature_min_c = self
                        .review_stats
                        .temperature_min_c
                        .min(event.temperature_mean_c);
                    self.review_stats.temperature_max_c = self
                        .review_stats
                        .temperature_max_c
                        .max(event.temperature_mean_c);
                }
                self.review_stats.temperature_intervals =
                    self.review_stats.temperature_intervals.wrapping_add(1);
            }
            if (event.heat_valid != 0)
                && event.heater_percent >= 0.0
                && event.heater_percent <= 100.0
            {
                self.review_stats.heat_sum +=
                    (event.heater_percent * (event.heater_observations as f32)) as f64;
                self.review_stats.heater_observations += event.heater_observations as u32;
            }
        }
        self.sample_index = self.sample_index.wrapping_add(1);
        self.last_closed_end_us = at_us;
        self.reset_interval(at_us);
        true
    }

    pub(super) fn reset_interval(&mut self, next_start_us: u64) {
        self.cycle_count = 0;
        self.temperature_observations = 0;
        self.signed_temperature_sum_milli_c = 0;
        self.signed_display_offset_sum_milli_c = 0;
        self.sample_interval_start_us = next_start_us;
    }

    pub(super) fn emit_current_quality(&mut self, at_us: u64, quality_flags: u32) -> bool {
        if self.cup.active == 0 {
            return false;
        }
        self.current_quality_flags |= quality_flags;
        let event = self.writer.clear();
        event.kind = EVENT_QUALITY;
        event.event_at_us = at_us;
        event.start = self.cup.current_start;
        event.quality_flags = quality_flags;
        self.writer.deliver(&self.cup.current_start, None);
        true
    }

    pub(super) fn report_all_heat_unknown(&mut self, at_us: u64, quality_flags: u32) {
        let flags = (quality_flags | QUALITY_HEAT_LOSS) | QUALITY_HEAT_UNKNOWN_ALL;
        self.pending.count = 0;
        self.pending_scale.count = 0;
        self.pending_scale_unreported = 0;
        if self.cup.active != 0 {
            self.all_heat_unknown = 1;
            self.emit_current_quality(at_us, flags);
            return;
        }
        if let Some(span) = self
            .recent
            .iter_mut()
            .filter(|s| s.valid != 0)
            .min_by_key(|s| core::cmp::Reverse(s.start.start_monotonic_us))
        {
            let at = if at_us == 0 { span.end_us } else { at_us };
            self.writer.late_quality(&self.cup, span, at, flags);
        }
    }

    pub(super) fn output_failure(&mut self, at_us: u64, quality_flags: u32) {
        if at_us == 0 || at_us > i64::MAX as u64 {
            self.report_all_heat_unknown(self.latest_cycle_us, quality_flags);
            return;
        }
        if (self.cup.active != 0) && at_us >= self.cup.current_start.start_monotonic_us {
            let flags = quality_flags | QUALITY_HEAT_LOSS;
            if at_us <= self.last_closed_end_us
                || at_us < self.sample_interval_start_us && at_us > self.last_closed_end_us
            {
                self.route_late_quality(at_us, flags);
                return;
            }
            let observation = PendingObservation {
                at_us,
                quality_flags: flags,
                invalid: 1,
                ..Default::default()
            };
            if !(self.insert_pending(&observation)) {
                self.report_all_heat_unknown(self.latest_cycle_us, flags);
                return;
            }
            self.emit_current_quality(at_us, flags);
            return;
        }
        if let Some(span) = recent(&mut self.recent, at_us) {
            self.writer.late_quality(
                &self.cup,
                span,
                at_us,
                (quality_flags | QUALITY_HEAT_LOSS) | QUALITY_LATE_OBSERVATION,
            );
        }
    }

    pub(super) fn route_late_quality(&mut self, at_us: u64, quality_flags: u32) {
        if (self.cup.active != 0) && at_us >= self.cup.current_start.start_monotonic_us {
            self.emit_current_quality(at_us, quality_flags | QUALITY_LATE_OBSERVATION);
            return;
        }
        if let Some(span) = recent(&mut self.recent, at_us) {
            self.writer.late_quality(
                &self.cup,
                span,
                at_us,
                quality_flags | QUALITY_LATE_OBSERVATION,
            );
        }
    }

    pub(super) fn record_heater(&mut self, heater_on: bool, at_us: u64) {
        if (self.cup.active != 0) && at_us >= self.cup.current_start.start_monotonic_us {
            if at_us <= self.last_closed_end_us
                || at_us < self.sample_interval_start_us && at_us > self.last_closed_end_us
            {
                self.route_late_quality(at_us, QUALITY_LATE_OBSERVATION);
                return;
            }
            let observation = PendingObservation {
                at_us,
                heater_on: u8::from(heater_on),
                ..Default::default()
            };
            if !(self.insert_pending(&observation)) {
                self.report_all_heat_unknown(self.latest_cycle_us, 0);
                return;
            }
            return;
        }
        if let Some(span) = recent(&mut self.recent, at_us) {
            self.writer
                .late_quality(&self.cup, span, at_us, QUALITY_LATE_OBSERVATION);
        }
    }

    pub(super) fn stale_machine(&mut self, at_us: u64) {
        if self.cup.active == 0 {
            return;
        }
        self.transport_gap(at_us, QUALITY_STALE_MACHINE);
    }
}
