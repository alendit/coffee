use super::*;

impl RecentSpan {
    pub(super) fn snapshot(&mut self, cup: &Cup) {
        self.scale_quality_flags = cup.scale_quality_flags;
        self.scale_metrics = cup.scale_metrics_snapshot(cup.tail_reason, true);
        self.scale_onset_prefix_valid = cup.scale_onset_prefix_valid;
        self.scale_onset_confirmed = cup.scale_onset_confirmed;
        self.scale_complete = cup.scale_complete;
        self.scale_baseline_valid = cup.scale_baseline_valid;
        self.onset_candidate_count = cup.onset_candidate_count;
        self.onset_candidate_start_us = cup.onset_candidate_start_us;
        self.onset_candidate_last_us = cup.onset_candidate_last_us;
        self.scale_last_sample_us = cup.scale_last_sample_us;
        self.scale_last_filtered_weight_cg = cup.scale_last_filtered_weight_cg;
    }
}
impl Writer {
    pub(super) fn route_recent_scale_event(
        &mut self,
        cup: &Cup,
        span: &mut RecentSpan,
        event: &ScaleEvent,
    ) {
        if (span.scale_eligible == 0) || (span.persistence_frozen != 0) {
            return;
        }
        if event.kind == SCALE_SAMPLE
            && (span.scale_device_changed != 0)
            && event.received_us >= span.scale_device_change_us
        {
            return;
        }
        let selection =
            event.kind == SCALE_QUALITY && event.reason == SCALE_REASON_DEVICE_SELECTION;
        if selection {
            if (span.scale_device_known == 0)
                || !(span.scale_address_type == event.address_type
                    && span.scale_address == event.address)
            {
                self.scale(
                    cup,
                    Some(span),
                    event,
                    Some((SCALE_REASON_DEVICE_SELECTION, event.count.max(1))),
                );
                span.scale_device_changed = 1;
                span.scale_device_change_us = event.received_us;
                span.scale_baseline_valid = 0;
                span.scale_complete = 0;
                span.onset_candidate_count = 0;
                span.onset_candidate_start_us = 0;
                span.onset_candidate_last_us = 0;
                if span.scale_onset_confirmed == 0 {
                    span.scale_onset_prefix_valid = 0;
                }
                span.scale_metrics.has_final_yield = 0;
                span.scale_metrics.has_cup_duration = 0;
                span.scale_quality_flags |= SCALE_QUALITY_DEVICE_SELECTION;
                self.emit_recent_scale_update(cup, span, event.received_us);
            }
            return;
        }
        if event.kind == SCALE_SAMPLE
            && (span.scale_device_known != 0)
            && !(span.scale_address_type == event.address_type
                && span.scale_address == event.address)
        {
            self.scale(
                cup,
                Some(span),
                event,
                Some((SCALE_REASON_DEVICE_SELECTION, 1)),
            );
            return;
        }
        if event.kind == SCALE_SAMPLE && (span.scale_device_known == 0) {
            span.scale_device_known = 1;
            span.scale_address_type = event.address_type;
            span.scale_address = event.address;
        }
        if self.scale(cup, Some(span), event, None) {
            if event.kind == SCALE_SAMPLE {
                self.process_recent_scale_sample(cup, span, event);
            } else if event.kind == SCALE_QUALITY
                && (event.reason == SCALE_REASON_MALFORMED
                    || event.reason == SCALE_REASON_STALE_GENERATION
                    || event.reason == SCALE_REASON_HANDOFF_LOSS
                    || event.reason == SCALE_REASON_CALLBACK_LOSS
                    || event.reason == SCALE_REASON_DISCONNECT
                    || event.reason == SCALE_REASON_HOST_FAILURE
                    || event.reason == SCALE_REASON_TARE_SUBMITTED
                    || event.reason == SCALE_REASON_TARE_UNKNOWN
                    || event.reason == SCALE_REASON_INGRESS_LOSS
                    || event.reason == SCALE_REASON_GENERATION_CHANGE
                    || event.reason == SCALE_REASON_DISCONTINUITY
                    || event.reason == SCALE_REASON_GAP)
            {
                span.scale_complete = 0;
                span.onset_candidate_count = 0;
                if span.scale_onset_confirmed == 0 {
                    span.scale_onset_prefix_valid = 0;
                }
                span.scale_metrics.has_final_yield = 0;
                span.scale_metrics.has_cup_duration = 0;
                span.scale_quality_flags |= if event.quality_flags != 0 {
                    event.quality_flags
                } else {
                    scale_quality_flags(event.reason)
                };
                if event.reason == SCALE_REASON_TARE_SUBMITTED
                    || event.reason == SCALE_REASON_TARE_UNKNOWN
                {
                    span.scale_baseline_valid = 0;
                }
                self.emit_recent_scale_update(cup, span, event.received_us);
            }
        }
    }

    pub(super) fn process_recent_scale_sample(
        &mut self,
        cup: &Cup,
        span: &mut RecentSpan,
        event: &ScaleEvent,
    ) {
        if span.scale_last_sample_us != 0 {
            if event.received_us <= span.scale_last_sample_us
                || (event.received_us - span.scale_last_sample_us) > SCALE_CONTINUITY_MAXIMUM_GAP_US
            {
                span.scale_complete = 0;
                span.onset_candidate_count = 0;
                if span.scale_onset_confirmed == 0 {
                    span.scale_onset_prefix_valid = 0;
                }
                span.scale_metrics.has_final_yield = 0;
                span.scale_metrics.has_cup_duration = 0;
                span.scale_quality_flags |= SCALE_QUALITY_GAP;
            } else if (span.scale_last_filtered_weight_cg - event.filtered_weight_cg)
                > SCALE_DISCONTINUITY_FALL_CG
            {
                span.scale_complete = 0;
                span.onset_candidate_count = 0;
                if span.scale_onset_confirmed == 0 {
                    span.scale_onset_prefix_valid = 0;
                }
                span.scale_metrics.has_final_yield = 0;
                span.scale_metrics.has_cup_duration = 0;
                span.scale_quality_flags |= SCALE_QUALITY_DISCONTINUITY;
            }
        }
        span.scale_last_sample_us = event.received_us;
        span.scale_last_filtered_weight_cg = event.filtered_weight_cg;
        if (span.scale_baseline_valid != 0) && (span.scale_metrics.has_scale_baseline != 0) {
            span.scale_metrics.has_last_weight_delta = 1;
            span.scale_metrics.last_weight_delta_cg =
                event.filtered_weight_cg - span.scale_metrics.scale_baseline_weight_cg;
        }
        if (span.scale_onset_confirmed == 0)
            && (span.scale_baseline_valid != 0)
            && (span.scale_onset_prefix_valid != 0)
            && (event.filtered_weight_cg - span.scale_metrics.scale_baseline_weight_cg)
                >= SCALE_ONSET_THRESHOLD_CG
        {
            if span.onset_candidate_count == 0
                || (event.received_us - span.onset_candidate_last_us)
                    > SCALE_CONTINUITY_MAXIMUM_GAP_US
            {
                span.onset_candidate_count = 1;
                span.onset_candidate_start_us = event.received_us;
            } else if span.onset_candidate_count != 255 {
                span.onset_candidate_count = span.onset_candidate_count.wrapping_add(1);
            }
            span.onset_candidate_last_us = event.received_us;
            if span.onset_candidate_count >= SCALE_ONSET_REQUIRED_READINGS
                && (event.received_us - span.onset_candidate_start_us)
                    >= SCALE_ONSET_MINIMUM_SPAN_US
            {
                span.scale_onset_confirmed = 1;
                span.scale_metrics.has_cup_onset = 1;
                span.scale_metrics.cup_onset_us = span.onset_candidate_start_us;
            }
        } else if span.scale_onset_confirmed == 0 {
            span.onset_candidate_count = 0;
        }
        if span.tail_reason != SCALE_TAIL_OPEN
            && span.machine_end_us != 0
            && event.received_us > span.machine_end_us
        {
            span.scale_complete = 0;
            span.scale_metrics.has_final_yield = 0;
            span.scale_metrics.has_cup_duration = 0;
            span.scale_quality_flags |= SCALE_QUALITY_GAP;
        }
        self.emit_recent_scale_update(cup, span, event.received_us);
    }
}
impl Recorder {
    pub(super) fn capture_completed_summary(&mut self, at_us: u64) {
        if self.cup.current_start.id[0] == 0 {
            return;
        }
        self.completed_summary = Completed::EMPTY;
        self.completed_sequence = self.completed_sequence.wrapping_add(1);
        if self.completed_sequence == 0 {
            self.completed_sequence = self.completed_sequence.wrapping_add(1);
        }
        self.completed_summary.available = 1;
        self.completed_summary.terminal_status = self.current_terminal_status;
        self.completed_summary.scale_tail_reason = self.cup.tail_reason;
        self.completed_summary.has_final_yield = self.cup.scale_metrics.has_final_yield;
        self.completed_summary.sequence = self.completed_sequence;
        self.completed_summary.quality_flags = self.current_quality_flags;
        self.completed_summary.scale_quality_flags = self.cup.scale_quality_flags;
        self.completed_summary.scale_generation = self.cup.scale_generation;
        self.completed_summary.scale_address_type = self.cup.scale_address_type;
        self.completed_summary.scale_address = self.cup.scale_address;
        self.completed_summary.machine_end_us = self.cup.machine_end_us;
        self.completed_summary.tail_end_us = if self.cup.scale_metrics.has_scale_tail_end != 0 {
            self.cup.scale_metrics.scale_tail_end_us
        } else {
            at_us
        };
        self.completed_summary.final_yield_cg = if self.cup.scale_metrics.has_final_yield != 0 {
            self.cup.scale_metrics.final_yield_cg
        } else {
            0
        };
        copy_text(
            &mut self.completed_summary.shot_id,
            &self.cup.current_start.id,
        );
        self.completed_summary.recipe_identity_hash = self.cup.current_recipe_identity_hash;
        self.completed_summary.recipe_revision = self.cup.current_start.recipe_revision;
        self.completed_summary.preinfusion = self.cup.current_preinfusion;
        self.completed_summary.review = self.review_stats;
    }

    pub(super) fn emit_scale_update(&mut self, at_us: u64) {
        if (self.current_persistence_frozen != 0)
            || (self.cup.active == 0)
                && (self.cup.tail_active == 0)
                && self.cup.tail_reason == SCALE_TAIL_NONE
            || at_us == 0
        {
            return;
        }
        let event = self.writer.clear();
        event.kind = EVENT_SCALE_UPDATE;
        event.event_at_us = at_us;
        event.start = self.cup.current_start;
        event.terminal_status = self.current_terminal_status;
        event.quality_flags = self.current_quality_flags;
        event.scale_quality_flags = self.cup.scale_quality_flags;
        event.scale_metrics = self.cup.scale_metrics_snapshot(
            self.cup.tail_reason,
            (self.cup.tail_active != 0) || self.cup.tail_reason != SCALE_TAIL_NONE,
        );
        self.writer.deliver(&self.cup.current_start, None);
    }

    pub(super) fn remember_current(&mut self, end_us: u64, status: u8) {
        let span = &mut self.recent[usize::from(self.recent_next & 15)];
        span.start = self.cup.current_start;
        span.end_us = end_us;
        span.last_sequence = self.writer.sequence;
        span.status = status;
        span.valid = 1;
        span.persistence_frozen = self.current_persistence_frozen;
        span.scale_device_known = self.cup.scale_device_known;
        span.scale_address_type = self.cup.scale_address_type;
        span.scale_address = self.cup.scale_address;
        span.scale_eligible = self.cup.current_scale_eligible;
        span.scale_device_changed = self.cup.scale_device_changed;
        span.scale_generation_known = self.cup.scale_generation_known;
        span.scale_generation = self.cup.scale_generation;
        span.previous_scale_generation = self.cup.previous_scale_generation;
        span.scale_device_change_us = self.cup.scale_device_change_us;
        span.scale_generation_change_us = self.cup.scale_generation_change_us;
        span.machine_end_us = self.cup.machine_end_us;
        span.tail_reason = self.cup.tail_reason;
        span.snapshot(&self.cup);
        self.recent_next = (((self.recent_next as i32) + 1) % 16) as u8;
    }

    pub(super) fn live_summary(&self, summary: &mut Live) {
        self.cup.live_summary(summary);
        self.add_history(summary);
    }

    pub(super) fn add_history(&self, summary: &mut Live) {
        summary.completed = self.completed_summary;
        if summary.phase != LIVE_IDLE {
            summary.review = self.review_stats;
        }
    }

    pub(super) fn advance_scale_watermark(&mut self, watermark_us: u64) {
        if watermark_us == 0 {
            return;
        }
        self.flush_pending_scale(watermark_us);
        if (self.cup.tail_active != 0)
            && self.cup.tail_deadline_us != 0
            && watermark_us >= self.cup.tail_deadline_us
        {
            self.close_scale_tail(self.cup.tail_deadline_us, SCALE_TAIL_TIMEOUT, false);
        }
        self.flush_pending_pressure(watermark_us);
    }
}
