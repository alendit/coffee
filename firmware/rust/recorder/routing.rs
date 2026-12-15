//! Attribute late observations to the latest matching start. During the
//! drip tail a recent span can refer to the current (already stopped) cup.
use super::*;

pub(super) fn recent(spans: &mut [RecentSpan], at_us: u64) -> Option<&mut RecentSpan> {
    spans
        .iter_mut()
        .filter(|s| s.valid != 0 && at_us >= s.start.start_monotonic_us && at_us <= s.end_us)
        .min_by_key(|s| core::cmp::Reverse(s.start.start_monotonic_us))
}

impl RecentSpan {
    fn pressure_end(&self, watermark: u64) -> u64 {
        if self.tail_reason == SCALE_TAIL_OPEN {
            self.machine_end_us.max(watermark)
        } else if self.scale_metrics.has_scale_tail_end != 0 {
            self.machine_end_us
                .max(self.scale_metrics.scale_tail_end_us)
        } else {
            self.machine_end_us
        }
    }
}

fn clipped(event: &PressureEvent, start: u64, end: u64) -> Option<PressureEvent> {
    let first = if event.loss_first_us != 0 {
        event.loss_first_us
    } else {
        event.received_us
    };
    let last = event.loss_last_us.max(first).min(end);
    let first = first.max(start);
    if first > last {
        return None;
    }
    Some(PressureEvent {
        received_us: first,
        loss_first_us: first,
        loss_last_us: last,
        count: event.count.max(1),
        ..*event
    })
}

impl Recorder {
    pub(super) fn route_pressure_event(&mut self, event: &PressureEvent) {
        let start = self.cup.current_start.start_monotonic_us;
        let watermark = self.last_machine_event_us;
        if event.kind == PRESSURE_EVENT_SAMPLE {
            if self.cup.active != 0
                && event.received_us >= start
                && event.received_us <= self.latest_cycle_us
            {
                self.writer.pressure(&self.cup, None, event);
            } else if let Some(span) = self
                .recent
                .iter_mut()
                .filter(|s| {
                    s.valid != 0
                        && s.machine_end_us != 0
                        && event.received_us >= s.start.start_monotonic_us
                        && event.received_us <= s.pressure_end(watermark)
                })
                .min_by_key(|s| core::cmp::Reverse(s.start.start_monotonic_us))
            {
                self.writer.pressure(&self.cup, Some(span), event);
            }
            return;
        }
        if self.cup.active != 0 {
            if let Some(loss) = clipped(event, start, self.latest_cycle_us) {
                self.writer.pressure(&self.cup, None, &loss);
            }
        }
        for span in &mut self.recent {
            if span.valid == 0 || span.machine_end_us == 0 {
                continue;
            }
            if let Some(loss) = clipped(
                event,
                span.start.start_monotonic_us,
                span.pressure_end(watermark),
            ) {
                self.writer.pressure(&self.cup, Some(span), &loss);
            }
        }
    }

    pub(super) fn route_scale_event(&mut self, event: &ScaleEvent) {
        if event.kind == SCALE_QUALITY
            && event.loss_first_us != 0
            && event.loss_last_us >= event.loss_first_us
            && matches!(
                event.reason,
                SCALE_REASON_HANDOFF_LOSS | SCALE_REASON_CALLBACK_LOSS | SCALE_REASON_INGRESS_LOSS
            )
        {
            self.route_scale_loss_range(event);
            return;
        }
        let before =
            self.cup.active != 0 && event.received_us < self.cup.current_start.start_monotonic_us;
        if before
            || self.cup.active == 0
                && (self.cup.tail_active == 0 || event.received_us < self.cup.machine_end_us)
        {
            if let Some(span) = recent(&mut self.recent, event.received_us) {
                self.writer.route_recent_scale_event(&self.cup, span, event);
                return;
            }
            if before
                && self
                    .recent
                    .iter()
                    .filter(|s| s.valid != 0)
                    .map(|s| s.start.start_monotonic_us)
                    .min()
                    .is_some_and(|t| event.received_us < t)
            {
                return;
            }
        }
        // Persist only after the cup has consumed the input. Storage loss
        // cannot suppress an observation, tare or epoch change.
        let mut update = Update::default();
        self.cup.observe(event, &mut update);
        if update.device_changed {
            self.writer.device_change(&self.cup, None, event);
        }
        if update.generation_changed {
            self.scale_quality(event, SCALE_REASON_GENERATION_CHANGE);
        }
        if update.record {
            self.writer.scale(&self.cup, None, event);
        }
        if update.sample_quality != 0 {
            self.scale_quality(event, update.sample_quality);
        }
        if update.metrics_us != 0 {
            self.emit_scale_update(update.metrics_us);
        }
        match update.tail_reason {
            SCALE_TAIL_STABLE => self.close_scale_tail(event.received_us, update.tail_reason, true),
            SCALE_TAIL_TIMEOUT => {
                self.close_scale_tail(self.cup.tail_deadline_us, update.tail_reason, false)
            }
            _ => {}
        }
    }

    fn scale_quality(&mut self, event: &ScaleEvent, reason: u8) {
        self.writer.scale(
            &self.cup,
            None,
            &ScaleEvent {
                kind: SCALE_QUALITY,
                reason,
                quality_flags: scale_quality_flags(reason),
                count: 1,
                ..*event
            },
        );
    }

    fn route_scale_loss_range(&mut self, event: &ScaleEvent) {
        for i in 0..self.recent.len() {
            let Some(span) = self.recent.get_mut(i) else {
                break;
            };
            let open = self.cup.tail_active != 0
                && same_id(&span.start.id, &self.cup.current_start.id)
                && span.tail_reason == SCALE_TAIL_OPEN;
            let end = if open {
                self.cup.tail_deadline_us
            } else {
                span.end_us
            };
            if span.valid == 0
                || event.loss_first_us > end
                || event.loss_last_us < span.start.start_monotonic_us
                || span.scale_eligible == 0
            {
                continue;
            }
            let copy = ScaleEvent {
                received_us: event.loss_first_us.max(span.start.start_monotonic_us),
                ..*event
            };
            if open {
                self.cup.invalidate_scale_derivation(&copy);
                if self.writer.scale(&self.cup, None, &copy) {
                    self.emit_scale_update(copy.received_us);
                }
                let Some(span) = self.recent.get_mut(i) else {
                    break;
                };
                span.last_sequence = self.writer.sequence;
                span.snapshot(&self.cup);
            } else {
                self.writer.route_recent_scale_event(&self.cup, span, &copy);
            }
        }
        if self.cup.active != 0
            && self.cup.current_scale_eligible != 0
            && event.loss_last_us >= self.cup.current_start.start_monotonic_us
        {
            let copy = ScaleEvent {
                received_us: event
                    .loss_first_us
                    .max(self.cup.current_start.start_monotonic_us),
                ..*event
            };
            if copy.received_us <= event.loss_last_us {
                self.cup.invalidate_scale_derivation(event);
                self.writer.scale(&self.cup, None, &copy);
                self.emit_scale_update(copy.received_us);
            }
        }
    }

    pub(super) fn close_scale_tail(&mut self, at_us: u64, reason: u8, stable: bool) {
        if self.cup.tail_active == 0 || at_us == 0 {
            return;
        }
        self.cup.close_tail(at_us, reason, stable);
        let mut last = None;
        for (i, s) in self.recent.iter_mut().enumerate() {
            if s.valid != 0 && same_id(&s.start.id, &self.cup.current_start.id) {
                last = Some(i);
                self.writer.sequence = self.writer.sequence.max(s.last_sequence);
                s.end_us = at_us;
                s.machine_end_us = self.cup.machine_end_us;
                s.tail_reason = reason;
                s.snapshot(&self.cup);
            }
        }
        self.emit_scale_update(at_us);
        self.current_persistence_frozen = 1;
        if let Some(s) = last.and_then(|i| self.recent.get_mut(i)) {
            s.last_sequence = self.writer.sequence;
            s.persistence_frozen = 1;
        }
        if self.cup.active == 0 {
            self.capture_completed_summary(at_us);
        }
    }
}

impl Writer {
    pub(super) fn device_change(
        &mut self,
        cup: &Cup,
        span: Option<&mut RecentSpan>,
        event: &ScaleEvent,
    ) {
        self.scale(
            cup,
            span,
            &ScaleEvent {
                kind: SCALE_QUALITY,
                reason: SCALE_REASON_DEVICE_SELECTION,
                quality_flags: SCALE_QUALITY_DEVICE_SELECTION,
                count: event.count.max(1),
                ..*event
            },
        );
    }

    pub(super) fn emit_recent_scale_update(
        &mut self,
        cup: &Cup,
        span: &mut RecentSpan,
        at_us: u64,
    ) {
        if span.persistence_frozen != 0 || at_us == 0 {
            return;
        }
        let event = self.clear();
        event.kind = EVENT_SCALE_UPDATE;
        event.event_at_us = at_us;
        event.start = span.start;
        event.scale_quality_flags = span.scale_quality_flags;
        event.scale_metrics = span.scale_metrics;
        event.scale_metrics.scale_quality_flags = span.scale_quality_flags;
        event.scale_metrics.has_scale_tail_reason = 1;
        event.scale_metrics.scale_tail_reason = span.tail_reason;
        self.deliver(&cup.current_start, Some(&mut span.last_sequence));
    }
}
