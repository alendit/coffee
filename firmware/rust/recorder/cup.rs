//! Qualification of the cup scale, baseline, onset and stable drip tail.
use super::*;
impl Cup {
    pub(super) fn reset(&mut self) {
        self.active = 0;
        self.current_scale_eligible = 0;
        self.current_start = Start::EMPTY;
        self.current_preinfusion = Preinfusion::EMPTY;
        self.current_recipe_identity_hash = 0;
        self.prebrew_count = 0;
        self.prebrew_invalidated = 0;
        self.last_selected_scale_us = 0;
        self.scale_last_reported_flow_cg_s = 0;
        self.last_selected_scale_address = [0; 6];
        self.reset_scale_policy();
    }

    pub(super) fn normal_start(&mut self, at_us: u64) {
        if (self.active == 0) || at_us == 0 || at_us < self.current_start.start_monotonic_us {
            return;
        }
        self.current_preinfusion.has_normal_brew_start_us = 1;
        self.current_preinfusion.normal_brew_start_us = at_us;
    }

    pub(super) fn begin(&mut self, start: &Start) {
        self.current_start = *start;
        self.current_preinfusion = Preinfusion::EMPTY;
        self.current_recipe_identity_hash = hash_id(&start.recipe_id);
        let at_us = start.start_monotonic_us;
        self.scale_address_type = self.selected_scale_address_type;
        self.scale_address = self.selected_scale_address;
        self.scale_device_known = self.selected_scale_device_known;
        while self.prebrew_count != 0 && self.last_prebrew().is_some_and(|p| p.received_us > at_us)
        {
            self.prebrew_count -= 1;
        }
        self.current_scale_eligible =
            u8::from((self.scale_stream_ready != 0) && (self.scale_device_known != 0));
        self.scale_device_changed = 0;
        self.scale_sample_seen = 0;
        self.scale_device_change_us = 0;
        self.scale_generation = 0;
        self.previous_scale_generation = 0;
        self.scale_generation_known = 0;
        self.scale_generation_change_us = 0;
        self.reset_scale_policy();
        if self.scale_baseline_valid != 0 {
            self.prebrew_count = 0;
        }
        self.active = 1;
    }

    fn last_prebrew(&self) -> Option<&ScalePoint> {
        self.prebrew.get(..usize::from(self.prebrew_count))?.last()
    }

    pub(super) fn preinfusion_update(&mut self, preinfusion: &Preinfusion) {
        if (self.active == 0)
            || (preinfusion.has_bloom_start_us != 0)
                && (preinfusion.bloom_start_us < self.current_start.start_monotonic_us
                    || preinfusion.bloom_start_us > i64::MAX as u64)
            || (preinfusion.has_bloom_end_us != 0)
                && ((preinfusion.has_bloom_start_us == 0)
                    || preinfusion.bloom_end_us < preinfusion.bloom_start_us
                    || preinfusion.bloom_end_us > i64::MAX as u64)
            || (preinfusion.has_normal_brew_start_us != 0)
                && ((preinfusion.has_bloom_end_us == 0)
                    || preinfusion.normal_brew_start_us < preinfusion.bloom_end_us
                    || preinfusion.normal_brew_start_us > i64::MAX as u64)
            || preinfusion.failure_reason > PREINFUSION_FAILURE_CONTROL_CONFLICT
        {
            return;
        }
        let normal_start_changed = (self.current_preinfusion.has_normal_brew_start_us == 0)
            && (preinfusion.has_normal_brew_start_us != 0);
        self.current_preinfusion = *preinfusion;
        if !normal_start_changed || (self.scale_onset_confirmed != 0) {
            return;
        }
        self.onset_candidate_count = 0;
        self.onset_candidate_start_us = 0;
        self.onset_candidate_last_us = 0;
        let normal_start_us = preinfusion.normal_brew_start_us;
        let fresh_weight = self.scale_last_sample_us != 0
            && self.scale_last_sample_us <= normal_start_us
            && (normal_start_us - self.scale_last_sample_us) <= SCALE_CONTINUITY_MAXIMUM_GAP_US;
        if (self.current_scale_eligible != 0)
            && (self.scale_baseline_valid != 0)
            && (self.scale_onset_prefix_valid != 0)
            && fresh_weight
            && (self.scale_last_filtered_weight_cg - self.scale_metrics.scale_baseline_weight_cg)
                >= SCALE_ONSET_THRESHOLD_CG
        {
            self.onset_candidate_count = 1;
            self.onset_candidate_start_us = normal_start_us;
            self.onset_candidate_last_us = normal_start_us;
        }
    }

    pub(super) fn end(&mut self, at_us: u64, status: u8) {
        if (self.current_preinfusion.has_normal_brew_start_us != 0)
            && self.current_preinfusion.normal_brew_start_us > at_us
        {
            self.current_preinfusion.has_normal_brew_start_us = 0;
            self.current_preinfusion.normal_brew_start_us = 0;
        }
        if (self.current_preinfusion.has_bloom_start_us != 0)
            && self.current_preinfusion.bloom_start_us > at_us
        {
            self.current_preinfusion.has_bloom_start_us = 0;
            self.current_preinfusion.bloom_start_us = 0;
            self.current_preinfusion.has_bloom_end_us = 0;
            self.current_preinfusion.bloom_end_us = 0;
        } else if (self.current_preinfusion.has_bloom_start_us != 0)
            && ((self.current_preinfusion.has_bloom_end_us == 0)
                || self.current_preinfusion.bloom_end_us > at_us)
        {
            self.current_preinfusion.has_bloom_end_us = 1;
            self.current_preinfusion.bloom_end_us = at_us;
        }
        if status != INTERRUPTED && (self.current_scale_eligible != 0) {
            self.machine_end_us = at_us;
            self.tail_active = 1;
            self.tail_reason = SCALE_TAIL_OPEN;
            self.tail_deadline_us = if at_us > (i64::MAX as u64 - SCALE_TAIL_MAXIMUM_US) {
                i64::MAX as u64
            } else {
                at_us + SCALE_TAIL_MAXIMUM_US
            };
            self.tail_window_count = 0;
            self.tail_window = [ScalePoint::default(); 32];
        } else {
            self.machine_end_us = at_us;
            self.tail_active = 0;
            self.tail_deadline_us = 0;
            self.tail_reason = if self.current_scale_eligible != 0 {
                SCALE_TAIL_MACHINE_INTERRUPTED
            } else {
                SCALE_TAIL_NO_STREAM
            };
        }
        self.active = 0;
        self.prebrew_count = 0;
    }

    pub(super) fn close_tail(&mut self, at_us: u64, reason: u8, stable: bool) {
        self.tail_active = 0;
        self.tail_reason = reason;
        self.scale_metrics.has_scale_tail_reason = 1;
        self.scale_metrics.scale_tail_reason = reason;
        self.scale_metrics.has_scale_tail_end = 1;
        self.scale_metrics.scale_tail_end_us = at_us;
        self.scale_metrics.has_final_yield = 0;
        self.scale_metrics.has_cup_duration = 0;
        if reason == SCALE_TAIL_TIMEOUT {
            self.scale_quality_flags |= SCALE_QUALITY_TAIL_TIMEOUT;
        } else if reason == SCALE_TAIL_NEW_BREW {
            self.scale_quality_flags |= SCALE_QUALITY_TAIL_INTERRUPTED;
        }
        if stable
            && (self.scale_complete != 0)
            && (self.scale_baseline_valid != 0)
            && (self.scale_metrics.has_last_weight_delta != 0)
            && self.scale_metrics.last_weight_delta_cg >= 0
        {
            self.scale_metrics.has_final_yield = 1;
            self.scale_metrics.final_yield_cg = self.scale_metrics.last_weight_delta_cg;
            if (self.scale_onset_confirmed != 0) && at_us >= self.scale_metrics.cup_onset_us {
                self.scale_metrics.has_cup_duration = 1;
                self.scale_metrics.cup_duration_us = at_us - self.scale_metrics.cup_onset_us;
            }
        }
    }

    pub(super) fn live_summary(&self, summary: &mut Live) {
        *summary = Live::EMPTY;
        if (self.active == 0) && (self.tail_active == 0) {
            return;
        }
        summary.phase = if self.tail_active != 0 {
            LIVE_TAIL
        } else {
            LIVE_MACHINE
        };
        summary.scale_eligible = self.current_scale_eligible;
        summary.has_machine_end = u8::from(self.machine_end_us != 0);
        summary.has_cup_onset = self.scale_metrics.has_cup_onset;
        summary.has_last_weight_delta = self.scale_metrics.has_last_weight_delta;
        summary.scale_tail_reason = if self.tail_active != 0 {
            SCALE_TAIL_OPEN
        } else {
            self.tail_reason
        };
        summary.scale_policy_revision = self.scale_metrics.scale_policy_revision;
        summary.scale_quality_flags = self.scale_quality_flags;
        summary.scale_flow_epoch = self.scale_flow_epoch;
        summary.shot_scale_epoch = self.scale_shot_epoch;
        summary.cup_onset_epoch = self.scale_cup_onset_epoch;
        summary.shot_id = self.current_start.id;
        summary.recipe_identity_hash = self.current_recipe_identity_hash;
        summary.recipe_revision = self.current_start.recipe_revision;
        summary.start_monotonic_us = self.current_start.start_monotonic_us;
        summary.machine_end_us = self.machine_end_us;
        summary.cup_onset_us = self.scale_metrics.cup_onset_us;
        summary.tail_deadline_us = self.tail_deadline_us;
        summary.last_weight_delta_cg = self.scale_metrics.last_weight_delta_cg;
        summary.preinfusion = self.current_preinfusion;
    }

    pub(super) fn stop_input_scale_sample(&self, sample: &mut StopSample) {
        *sample = StopSample::EMPTY;
        if (self.scale_baseline_valid == 0)
            || (self.scale_device_changed != 0)
            || (self.scale_metrics.has_last_weight_delta == 0)
            || self.scale_last_sample_us == 0
            || (self.scale_last_generation_known == 0)
            || self.scale_last_sequence == 0
            || self.last_selected_scale_us != self.scale_last_sample_us
        {
            return;
        }
        sample.valid = 1;
        sample.flow_valid = self.scale_last_reported_flow_valid;
        sample.address_type = self.last_selected_scale_address_type;
        sample.address = self.last_selected_scale_address;
        sample.generation = self.scale_last_generation;
        sample.sequence = self.scale_last_sequence;
        sample.flow_epoch = self.scale_last_flow_epoch;
        sample.received_us = self.scale_last_sample_us;
        sample.filtered_weight_cg = self.scale_last_filtered_weight_cg;
        sample.reported_flow_cg_s = self.scale_last_reported_flow_cg_s;
    }

    fn reset_scale_policy(&mut self) {
        self.advance_scale_flow_epoch();
        self.scale_last_flow_epoch = 0;
        self.scale_shot_epoch = self.scale_flow_epoch;
        self.scale_cup_onset_epoch = 0;
        self.scale_metrics = Metrics::EMPTY;
        self.tail_window = [ScalePoint::default(); 32];
        self.tail_window_count = 0;
        self.scale_baseline_valid = 0;
        self.scale_onset_prefix_valid = 0;
        self.scale_onset_confirmed = 0;
        self.scale_complete = 1;
        self.scale_seen_without_baseline = 0;
        self.tail_active = 0;
        self.tail_reason = SCALE_TAIL_NONE;
        self.onset_candidate_count = 0;
        self.onset_candidate_start_us = 0;
        self.onset_candidate_last_us = 0;
        self.scale_last_sample_us = 0;
        self.scale_last_filtered_weight_cg = 0;
        self.scale_last_reported_flow_cg_s = 0;
        self.scale_last_reported_flow_valid = 0;
        self.scale_last_generation_known = 0;
        self.scale_last_generation = 0;
        self.scale_last_sequence = 0;
        self.scale_quality_flags = 0;
        self.shot_start_tare_id = 0;
        self.machine_end_us = 0;
        self.tail_deadline_us = 0;
        if self.current_scale_eligible != 0 {
            self.scale_metrics.has_scale_policy_revision = 1;
            self.scale_metrics.scale_policy_revision = SCALE_POLICY_REVISION;
            if self.compute_scale_baseline(self.current_start.start_monotonic_us) {
                self.scale_onset_prefix_valid = 1;
                if self.prebrew_count != 0 {
                    let Some(baseline) = self.last_prebrew().copied() else {
                        return;
                    };
                    self.scale_last_sample_us = baseline.received_us;
                    self.scale_last_filtered_weight_cg = baseline.filtered_weight_cg;
                    self.scale_last_generation = baseline.generation;
                    self.scale_last_generation_known = 1;
                    self.scale_generation = baseline.generation;
                    self.scale_generation_known = 1;
                }
            }
        }
    }

    fn advance_scale_flow_epoch(&mut self) {
        self.scale_flow_epoch = self.scale_flow_epoch.wrapping_add(1);
        if self.scale_flow_epoch == 0 {
            self.scale_flow_epoch = 1;
        }
        self.scale_last_reported_flow_valid = 0;
    }

    pub(super) fn scale_metrics_snapshot(&self, tail_reason: u8, has_tail_reason: bool) -> Metrics {
        let mut result = self.scale_metrics;
        result.has_scale_tail_reason = u8::from(has_tail_reason);
        result.scale_tail_reason = if has_tail_reason {
            tail_reason
        } else {
            SCALE_TAIL_NONE
        };
        result.scale_quality_flags = self.scale_quality_flags;
        result
    }

    fn observe_prebrew_scale(&mut self, event: &ScaleEvent) {
        if (self.selected_scale_device_known == 0)
            || (self.scale_stream_ready == 0)
            || event.kind != SCALE_SAMPLE
            || !(self.selected_scale_address_type == event.address_type
                && self.selected_scale_address == event.address)
        {
            return;
        }
        if self.prebrew_invalidated != 0 {
            if self.active != 0 {
                return;
            }
            self.prebrew_count = 0;
            self.prebrew_invalidated = 0;
        }
        if self.prebrew_count != 0 {
            let Some(last) = self.last_prebrew().copied() else {
                return;
            };
            if event.generation != last.generation
                || event.received_us < last.received_us
                || (event.received_us - last.received_us) > SCALE_CONTINUITY_MAXIMUM_GAP_US
            {
                self.prebrew_count = 0;
                if self.active != 0 {
                    self.prebrew_invalidated = 1;
                    return;
                }
            }
        }
        if self.prebrew_count == 10 {
            shift(&mut self.prebrew);
            self.prebrew_count -= 1;
        }
        let Some(point) = self.prebrew.get_mut(usize::from(self.prebrew_count)) else {
            return;
        };
        self.prebrew_count = self.prebrew_count.wrapping_add(1);
        point.received_us = event.received_us;
        point.filtered_weight_cg = event.filtered_weight_cg;
        point.generation = event.generation;
        self.last_selected_scale_us = event.received_us;
        self.last_selected_scale_address_type = event.address_type;
        self.last_selected_scale_address = event.address;
    }

    fn compute_scale_baseline(&mut self, at_us: u64) -> bool {
        if self.prebrew_invalidated != 0 || self.current_scale_eligible == 0 {
            return false;
        }
        let Some(history) = self.prebrew.get(..usize::from(self.prebrew_count)) else {
            return false;
        };
        let Some(last) = history.last() else {
            return false;
        };
        if last.received_us > at_us || at_us - last.received_us > SCALE_BASELINE_MAXIMUM_AGE_US {
            return false;
        }
        let mut points = history.iter().skip_while(|p| {
            p.received_us > at_us || at_us - p.received_us > SCALE_BASELINE_WINDOW_US
        });
        let Some(first) = points.next() else {
            return false;
        };
        let span = last.received_us.saturating_sub(first.received_us);
        if !(SCALE_BASELINE_MINIMUM_SPAN_US..=SCALE_BASELINE_WINDOW_US).contains(&span) {
            return false;
        }
        // Insert at most ten weights. Even counts use the upper median.
        let mut weights = [0i32; 10];
        let mut count = 0usize;
        let mut lo = i32::MAX;
        let mut hi = i32::MIN;
        for point in core::iter::once(first).chain(points) {
            let v = point.filtered_weight_cg;
            lo = lo.min(v);
            hi = hi.max(v);
            let Some(target) = weights.get_mut(count) else {
                return false;
            };
            *target = v;
            count += 1;
            let Some(prefix) = weights.get_mut(..count) else {
                return false;
            };
            let mut reversed = prefix.iter_mut().rev();
            let Some(mut slot) = reversed.next() else {
                return false;
            };
            for prior in reversed {
                if *prior <= v {
                    break;
                }
                *slot = *prior;
                *prior = v;
                slot = prior;
            }
        }
        if count < usize::from(SCALE_BASELINE_MINIMUM_READINGS)
            || hi.saturating_sub(lo) > SCALE_BASELINE_MAXIMUM_RANGE_CG
        {
            return false;
        }
        let Some(&median) = weights.get(count / 2) else {
            return false;
        };
        self.scale_metrics.has_scale_policy_revision = 1;
        self.scale_metrics.scale_policy_revision = SCALE_POLICY_REVISION;
        self.scale_metrics.has_scale_baseline = 1;
        self.scale_metrics.scale_baseline_weight_cg = median;
        self.scale_metrics.scale_baseline_start_us = first.received_us;
        self.scale_metrics.scale_baseline_end_us = last.received_us;
        self.scale_baseline_valid = 1;
        if self.scale_seen_without_baseline == 0 {
            self.scale_onset_prefix_valid = 1;
        }
        true
    }
    pub(super) fn invalidate_scale_derivation(&mut self, event: &ScaleEvent) {
        self.shot_start_tare_id = 0;
        let mut flags = event.quality_flags;
        if flags == 0 {
            flags = scale_quality_flags(event.reason);
        }
        self.scale_quality_flags |= flags;
        self.scale_last_reported_flow_cg_s = 0;
        self.scale_last_reported_flow_valid = 0;
        if event.reason == SCALE_REASON_DEVICE_SELECTION
            || event.reason == SCALE_REASON_TARE_SUBMITTED
            || event.reason == SCALE_REASON_TARE_UNKNOWN
            || event.reason == SCALE_REASON_STALE_GENERATION
            || event.reason == SCALE_REASON_DISCONNECT
            || event.reason == SCALE_REASON_HOST_FAILURE
            || event.reason == SCALE_REASON_GENERATION_CHANGE
        {
            self.advance_scale_flow_epoch();
        }
        self.scale_complete = 0;
        self.onset_candidate_count = 0;
        self.onset_candidate_start_us = 0;
        self.onset_candidate_last_us = 0;
        self.tail_window_count = 0;
        if self.scale_onset_confirmed == 0 {
            self.scale_onset_prefix_valid = 0;
        }
        if event.reason == SCALE_REASON_TARE_SUBMITTED
            || event.reason == SCALE_REASON_TARE_UNKNOWN
            || event.reason == SCALE_REASON_DEVICE_SELECTION
        {
            self.scale_baseline_valid = 0;
        }
        self.scale_metrics.has_final_yield = 0;
        self.scale_metrics.has_cup_duration = 0;
    }

    fn process_scale_sample(&mut self, event: &ScaleEvent, tail_sample: bool, update: &mut Update) {
        if event.received_us == 0 {
            return;
        }
        if self.scale_baseline_valid == 0 {
            self.scale_seen_without_baseline = 1;
        }
        if self.scale_last_sample_us != 0 {
            if event.received_us <= self.scale_last_sample_us {
                let mut gap = *event;
                gap.kind = SCALE_QUALITY;
                gap.reason = SCALE_REASON_GAP;
                gap.quality_flags = SCALE_QUALITY_GAP;
                gap.count = 1;
                self.invalidate_scale_derivation(&gap);
                update.sample_quality = gap.reason;
                return;
            }
            let interval = event.received_us - self.scale_last_sample_us;
            if interval > SCALE_CONTINUITY_MAXIMUM_GAP_US {
                let mut gap = *event;
                gap.kind = SCALE_QUALITY;
                gap.reason = SCALE_REASON_GAP;
                gap.quality_flags = SCALE_QUALITY_GAP;
                gap.count = 1;
                self.invalidate_scale_derivation(&gap);
                update.sample_quality = gap.reason;
            } else if (self.scale_last_filtered_weight_cg - event.filtered_weight_cg)
                > SCALE_DISCONTINUITY_FALL_CG
            {
                let mut discontinuity = *event;
                discontinuity.kind = SCALE_QUALITY;
                discontinuity.reason = SCALE_REASON_DISCONTINUITY;
                discontinuity.quality_flags = SCALE_QUALITY_DISCONTINUITY;
                discontinuity.count = 1;
                self.invalidate_scale_derivation(&discontinuity);
                update.sample_quality = discontinuity.reason;
            }
        }
        self.scale_last_sample_us = event.received_us;
        self.scale_last_filtered_weight_cg = event.filtered_weight_cg;
        self.scale_last_reported_flow_cg_s = event.reported_flow_cg_s;
        self.scale_last_flow_epoch = self.scale_flow_epoch;
        self.scale_last_reported_flow_valid = u8::from(
            (self.current_scale_eligible != 0)
                && (self.scale_baseline_valid != 0)
                && (self.scale_device_changed == 0)
                && event.quality_flags == 0
                && event.reported_flow_cg_s >= 0
                && event.reported_flow_cg_s <= SCALE_MAXIMUM_REPORTED_FLOW_CG_S,
        );
        self.scale_last_generation = event.generation;
        self.scale_last_generation_known = 1;
        self.scale_last_sequence = event.scale_sequence;
        self.last_selected_scale_us = event.received_us;
        self.last_selected_scale_address_type = event.address_type;
        self.last_selected_scale_address = event.address;
        if self.scale_baseline_valid != 0 {
            self.scale_metrics.has_last_weight_delta = 1;
            self.scale_metrics.last_weight_delta_cg =
                event.filtered_weight_cg - self.scale_metrics.scale_baseline_weight_cg;
        }
        let mut onset_changed = false;
        let onset_allowed = self.current_start.preinfusion_enabled == 0
            || (self.current_preinfusion.has_normal_brew_start_us != 0)
                && event.received_us >= self.current_preinfusion.normal_brew_start_us;
        if (self.current_start.preinfusion_enabled != 0) && !onset_allowed {
            self.onset_candidate_count = 0;
            self.onset_candidate_start_us = 0;
            self.onset_candidate_last_us = 0;
        } else if (self.scale_baseline_valid != 0)
            && (self.scale_onset_prefix_valid != 0)
            && (self.scale_onset_confirmed == 0)
        {
            if (event.filtered_weight_cg - self.scale_metrics.scale_baseline_weight_cg)
                >= SCALE_ONSET_THRESHOLD_CG
            {
                if self.onset_candidate_count == 0
                    || event.received_us < self.onset_candidate_last_us
                    || (event.received_us - self.onset_candidate_last_us)
                        > SCALE_CONTINUITY_MAXIMUM_GAP_US
                {
                    self.onset_candidate_count = 1;
                    self.onset_candidate_start_us = event.received_us;
                } else if self.onset_candidate_count != 255 {
                    self.onset_candidate_count = self.onset_candidate_count.wrapping_add(1);
                }
                self.onset_candidate_last_us = event.received_us;
                if self.onset_candidate_count >= SCALE_ONSET_REQUIRED_READINGS
                    && (event.received_us - self.onset_candidate_start_us)
                        >= SCALE_ONSET_MINIMUM_SPAN_US
                {
                    self.scale_onset_confirmed = 1;
                    self.scale_metrics.has_cup_onset = 1;
                    self.scale_metrics.cup_onset_us = self.onset_candidate_start_us;
                    self.scale_cup_onset_epoch = self.scale_flow_epoch;
                    onset_changed = true;
                }
            } else {
                self.onset_candidate_count = 0;
                self.onset_candidate_start_us = 0;
                self.onset_candidate_last_us = 0;
            }
        }
        if tail_sample && (self.tail_active != 0) {
            if self.tail_window_count == 32 {
                shift(&mut self.tail_window);
                self.tail_window_count -= 1;
            }
            let Some(point) = self
                .tail_window
                .get_mut(usize::from(self.tail_window_count))
            else {
                return;
            };
            self.tail_window_count = self.tail_window_count.wrapping_add(1);
            point.received_us = event.received_us;
            point.filtered_weight_cg = event.filtered_weight_cg;
            point.generation = event.generation;
            if self.stable_tail(event.received_us) {
                update.tail_reason = SCALE_TAIL_STABLE;
            }
        }
        if onset_changed {
            update.metrics_us = event.received_us;
        }
    }

    fn stable_tail(&self, now: u64) -> bool {
        let cutoff = now.saturating_sub(SCALE_STABLE_TAIL_SPAN_US);
        let Some(window) = self.tail_window.get(..usize::from(self.tail_window_count)) else {
            return false;
        };
        let Some(last) = window.last() else {
            return false;
        };
        if last.received_us != now || window.len() < 2 {
            return false;
        }
        let mut lo = i32::MAX;
        let mut hi = i32::MIN;
        let mut previous = now;
        for point in window.iter().rev() {
            if previous.wrapping_sub(point.received_us) > SCALE_CONTINUITY_MAXIMUM_GAP_US {
                return false;
            }
            let weight = point.filtered_weight_cg;
            lo = lo.min(weight);
            hi = hi.max(weight);
            if hi.saturating_sub(lo) > SCALE_STABLE_TAIL_MAXIMUM_RANGE_CG {
                return false;
            }
            if point.received_us <= cutoff {
                return now >= SCALE_STABLE_TAIL_SPAN_US;
            }
            previous = point.received_us;
        }
        false
    }
    // Finish the scale calculation before retaining any frames for
    // queue delivery or the storage-loss snapshot.
    #[inline(never)]
    pub(super) fn observe(&mut self, event: &ScaleEvent, update: &mut Update) {
        let selection =
            event.kind == SCALE_QUALITY && event.reason == SCALE_REASON_DEVICE_SELECTION;
        let stream_ready = event.kind == SCALE_QUALITY && event.reason == SCALE_REASON_STREAM_READY;
        let stream_lost = event.kind == SCALE_QUALITY
            && (event.reason == SCALE_REASON_DISCONNECT
                || event.reason == SCALE_REASON_HOST_FAILURE);
        let flow_epoch_boundary = event.kind == SCALE_QUALITY
            && (event.reason == SCALE_REASON_TARE_REQUEST
                || event.reason == SCALE_REASON_TARE_TRANSPORT_COMPLETE
                || event.reason == SCALE_REASON_TARE_VERIFIED);
        let policy_boundary = event.kind == SCALE_QUALITY
            && (event.reason == SCALE_REASON_MALFORMED
                || event.reason == SCALE_REASON_STALE_GENERATION
                || event.reason == SCALE_REASON_HANDOFF_LOSS
                || event.reason == SCALE_REASON_CALLBACK_LOSS
                || event.reason == SCALE_REASON_DISCONNECT
                || event.reason == SCALE_REASON_HOST_FAILURE
                || event.reason == SCALE_REASON_DEVICE_SELECTION
                || event.reason == SCALE_REASON_TARE_SUBMITTED
                || event.reason == SCALE_REASON_TARE_UNKNOWN
                || event.reason == SCALE_REASON_INGRESS_LOSS
                || event.reason == SCALE_REASON_GENERATION_CHANGE
                || event.reason == SCALE_REASON_DISCONTINUITY
                || event.reason == SCALE_REASON_GAP);
        if (self.active != 0) && event.received_us < self.current_start.start_monotonic_us {
            if selection {
                let changed = (self.selected_scale_device_known == 0)
                    || !(self.selected_scale_address_type == event.address_type
                        && self.selected_scale_address == event.address);
                if changed {
                    self.scale_stream_ready = 0;
                }
                self.prebrew_count = 0;
                self.prebrew_invalidated = 0;
                self.last_selected_scale_us = 0;
                self.scale_last_reported_flow_cg_s = 0;
                self.scale_last_reported_flow_valid = 0;
                self.selected_scale_device_known = 1;
                self.selected_scale_address_type = event.address_type;
                self.selected_scale_address = event.address;
                if (self.scale_sample_seen == 0) && (self.current_scale_eligible != 0) {
                    self.scale_address_type = event.address_type;
                    self.scale_address = event.address;
                    self.scale_device_known = 1;
                    self.current_scale_eligible = u8::from(self.scale_stream_ready != 0);
                }
            } else if stream_ready {
                self.scale_stream_ready = 1;
                if self.selected_scale_device_known == 0 {
                    self.selected_scale_device_known = 1;
                    self.selected_scale_address_type = event.address_type;
                    self.selected_scale_address = event.address;
                }
                if (self.scale_sample_seen == 0) && (self.current_scale_eligible != 0) {
                    if self.scale_device_known == 0 {
                        self.scale_address_type = event.address_type;
                        self.scale_address = event.address;
                        self.scale_device_known = 1;
                    }
                    self.current_scale_eligible = u8::from(
                        (self.selected_scale_device_known != 0)
                            && (self.selected_scale_address_type == event.address_type
                                && self.selected_scale_address == event.address),
                    );
                }
            } else if stream_lost {
                self.scale_stream_ready = 0;
                self.prebrew_count = 0;
                self.prebrew_invalidated = 1;
                self.last_selected_scale_us = 0;
                self.scale_last_reported_flow_cg_s = 0;
                self.scale_last_reported_flow_valid = 0;
                if self.scale_sample_seen == 0 {
                    self.current_scale_eligible = 0;
                }
            } else if policy_boundary {
                self.prebrew_count = 0;
                self.prebrew_invalidated = 1;
            }
            if event.kind == SCALE_SAMPLE {
                self.observe_prebrew_scale(event);
                if (self.scale_baseline_valid == 0)
                    && (self.scale_seen_without_baseline == 0)
                    && self.compute_scale_baseline(self.current_start.start_monotonic_us)
                {
                    self.scale_baseline_valid = 1;
                    self.scale_onset_prefix_valid = 1;
                    if self.prebrew_count != 0 {
                        let Some(baseline) = self.last_prebrew().copied() else {
                            return;
                        };
                        self.scale_last_sample_us = baseline.received_us;
                        self.scale_last_filtered_weight_cg = baseline.filtered_weight_cg;
                        self.scale_last_generation = baseline.generation;
                        self.scale_last_generation_known = 1;
                        self.scale_generation = baseline.generation;
                        self.scale_generation_known = 1;
                    }
                    update.metrics_us = self.current_start.start_monotonic_us;
                }
            }
            return;
        }
        if selection {
            let changed = (self.selected_scale_device_known == 0)
                || !(self.selected_scale_address_type == event.address_type
                    && self.selected_scale_address == event.address);
            if changed {
                self.scale_stream_ready = 0;
            }
            self.selected_scale_device_known = 1;
            self.selected_scale_address_type = event.address_type;
            self.selected_scale_address = event.address;
            if self.active != 0 {
                self.prebrew_count = 0;
                self.prebrew_invalidated = 0;
                self.last_selected_scale_us = 0;
                self.scale_last_reported_flow_cg_s = 0;
                self.scale_last_reported_flow_valid = 0;
            }
        }
        if stream_ready {
            self.scale_stream_ready = 1;
            if self.selected_scale_device_known == 0 {
                self.selected_scale_device_known = 1;
                self.selected_scale_address_type = event.address_type;
                self.selected_scale_address = event.address;
            }
        } else if stream_lost {
            self.scale_stream_ready = 0;
        }
        if (self.active == 0) && (self.tail_active == 0) {
            if selection {
                self.prebrew_count = 0;
                self.prebrew_invalidated = 0;
                self.last_selected_scale_us = 0;
                self.scale_last_reported_flow_cg_s = 0;
                self.scale_last_reported_flow_valid = 0;
            } else if stream_lost || policy_boundary {
                self.prebrew_count = 0;
                self.prebrew_invalidated = 1;
                if stream_lost {
                    self.last_selected_scale_us = 0;
                    self.scale_last_reported_flow_cg_s = 0;
                    self.scale_last_reported_flow_valid = 0;
                }
            }
        }
        if (self.active != 0) && event.received_us >= self.current_start.start_monotonic_us {
            if flow_epoch_boundary {
                self.advance_scale_flow_epoch();
                self.scale_last_reported_flow_cg_s = 0;
            }
            if policy_boundary
                && !(selection
                    && event.received_us == self.current_start.start_monotonic_us
                    && (self.scale_sample_seen == 0))
            {
                if event.reason == SCALE_REASON_TARE_SUBMITTED
                    && event.detail_status == (SCALE_TARE_AT_SHOT_START as i32)
                    && (self.current_scale_eligible != 0)
                    && (self.scale_complete != 0)
                    && (self.scale_onset_confirmed == 0)
                    && (self.scale_device_known != 0)
                    && (self.scale_address_type == event.address_type
                        && self.scale_address == event.address)
                {
                    self.shot_start_tare_id = event.request_id;
                    self.scale_baseline_valid = 0;
                    self.scale_onset_prefix_valid = 0;
                    self.scale_metrics.has_scale_baseline = 0;
                    self.scale_metrics.has_last_weight_delta = 0;
                    self.scale_last_sample_us = 0;
                    self.onset_candidate_count = 0;
                } else {
                    self.invalidate_scale_derivation(event);
                }
                update.metrics_us = event.received_us;
            }
            if selection {
                if event.received_us == self.current_start.start_monotonic_us
                    && (self.scale_sample_seen == 0)
                {
                    self.scale_address_type = event.address_type;
                    self.scale_address = event.address;
                    self.scale_device_known = 1;
                    self.scale_device_changed = 0;
                    self.scale_device_change_us = 0;
                    self.current_scale_eligible = u8::from(self.scale_stream_ready != 0);
                    return;
                }
                if self.current_scale_eligible == 0 {
                    return;
                }
                if (self.scale_device_known == 0)
                    || !(self.scale_address_type == event.address_type
                        && self.scale_address == event.address)
                {
                    if self.scale_device_changed == 0 {
                        update.device_changed = true;
                    }
                    self.scale_device_changed = 1;
                    if self.scale_device_change_us == 0
                        || event.received_us < self.scale_device_change_us
                    {
                        self.scale_device_change_us = event.received_us;
                    }
                }
                return;
            }
            if stream_ready {
                if (self.current_scale_eligible != 0)
                    && ((self.scale_device_known == 0)
                        || (self.scale_address_type == event.address_type
                            && self.scale_address == event.address))
                {
                    update.record = true;
                }
                return;
            }
            if stream_lost {
                if self.current_scale_eligible != 0 {
                    update.record = true;
                }
                return;
            }
            if event.kind == SCALE_SAMPLE {
                if self.current_scale_eligible == 0 {
                    return;
                }
                if self.scale_device_known == 0 {
                    self.scale_device_known = 1;
                    self.scale_address_type = event.address_type;
                    self.scale_address = event.address;
                } else if !(self.scale_address_type == event.address_type
                    && self.scale_address == event.address)
                {
                    if self.scale_device_changed == 0 {
                        update.device_changed = true;
                        self.scale_device_change_us = event.received_us;
                    }
                    self.scale_device_changed = 1;
                    return;
                }
                if (self.scale_device_changed != 0)
                    && event.received_us >= self.scale_device_change_us
                {
                    return;
                }
                if self.scale_generation_known == 0 {
                    self.scale_generation_known = 1;
                    self.scale_generation = event.generation;
                } else if event.generation != self.scale_generation {
                    let late_previous = event.generation == self.previous_scale_generation
                        && event.received_us < self.scale_generation_change_us;
                    if !late_previous {
                        let mut gap = *event;
                        gap.kind = SCALE_QUALITY;
                        gap.reason = SCALE_REASON_GENERATION_CHANGE;
                        gap.quality_flags = SCALE_QUALITY_GENERATION_GAP;
                        gap.count = 1;
                        self.invalidate_scale_derivation(&gap);
                        update.generation_changed = true;
                        update.metrics_us = event.received_us;
                        self.previous_scale_generation = self.scale_generation;
                        self.scale_generation = event.generation;
                        self.scale_generation_change_us = event.received_us;
                    }
                }
                self.scale_sample_seen = 1;
                update.record = true;
                if self.shot_start_tare_id == 0 {
                    self.process_scale_sample(event, false, update);
                }
                return;
            }
            update.record = true;
            if (event.reason == SCALE_REASON_TARE_VERIFIED
                && self.shot_start_tare_id != 0
                && event.request_id == self.shot_start_tare_id
                && ((self.scale_generation_known == 0)
                    || event.generation == self.scale_generation))
                && (self.scale_address_type == event.address_type
                    && self.scale_address == event.address)
            {
                self.shot_start_tare_id = 0;
                self.scale_baseline_valid = 1;
                self.scale_onset_prefix_valid = 1;
                self.scale_shot_epoch = self.scale_flow_epoch;
                self.scale_metrics.has_scale_baseline = 1;
                self.scale_metrics.scale_baseline_weight_cg = 0;
                self.scale_metrics.scale_baseline_start_us = event.received_us;
                self.scale_metrics.scale_baseline_end_us = event.received_us;
                update.metrics_us = event.received_us;
            }
            return;
        }
        if (self.tail_active != 0) && event.received_us >= self.machine_end_us {
            if event.received_us > self.tail_deadline_us {
                update.tail_reason = SCALE_TAIL_TIMEOUT;
                return;
            }
            if event.kind == SCALE_SAMPLE {
                if (self.current_scale_eligible == 0)
                    || (self.scale_device_changed != 0)
                    || (self.scale_device_known == 0)
                    || !(self.scale_address_type == event.address_type
                        && self.scale_address == event.address)
                {
                    if (self.selected_scale_device_known != 0)
                        && (self.scale_stream_ready != 0)
                        && (self.selected_scale_address_type == event.address_type
                            && self.selected_scale_address == event.address)
                    {
                        self.observe_prebrew_scale(event);
                    }
                    return;
                }
                if (self.scale_last_generation_known != 0)
                    && event.generation != self.scale_last_generation
                {
                    let mut gap = *event;
                    gap.kind = SCALE_QUALITY;
                    gap.reason = SCALE_REASON_GENERATION_CHANGE;
                    gap.quality_flags = SCALE_QUALITY_GENERATION_GAP;
                    gap.count = 1;
                    self.invalidate_scale_derivation(&gap);
                    update.generation_changed = true;
                    update.metrics_us = event.received_us;
                }
                update.record = true;
                self.process_scale_sample(event, true, update);
            } else {
                if policy_boundary {
                    self.invalidate_scale_derivation(event);
                    update.metrics_us = event.received_us;
                }
                update.record = true;
            }
            return;
        }
        if (self.active == 0) && selection {
            self.prebrew_count = 0;
            self.prebrew_invalidated = 0;
            self.selected_scale_device_known = 1;
            self.selected_scale_address_type = event.address_type;
            self.selected_scale_address = event.address;
        }
        if (self.active == 0) && (self.tail_active == 0) && event.kind == SCALE_SAMPLE {
            self.observe_prebrew_scale(event);
        }
    }
}
