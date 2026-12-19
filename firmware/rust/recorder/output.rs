//! The queue borrows one reusable event until it has copied it. Never
//! allocate a complete event on the task stack. The only unions in use are
//! the write-only payload fields of this fixed-width storage message.
use super::*;

pub(super) struct Writer {
    pub(super) port: Port,
    pub(super) event: ShotEvent,
    pub(super) sequence: u64,
}

impl Writer {
    #[inline(never)]
    pub(super) fn clear(&mut self) -> &mut ShotEvent {
        self.event = ShotEvent::EMPTY;
        &mut self.event
    }

    pub(super) fn publish(&mut self) -> bool {
        self.port.emit(&mut self.event)
    }

    // Late readings in the drip tail share the current sequence. The queue
    // can revise it during admission, so advance only from the reply.
    #[inline(never)]
    pub(super) fn deliver(&mut self, current: &Start, prior: Option<&mut u64>) {
        let same = prior.is_none() || same_id(&self.event.start.id, &current.id);
        let seq = if same {
            self.sequence
        } else {
            prior.as_deref().copied().unwrap_or_default()
        };
        self.event.sequence = seq.wrapping_add(1);
        if self.event.expected_sequence != 0 {
            self.event.expected_sequence = self.event.sequence;
        }
        self.publish();
        if let Some(seq) = prior {
            *seq = self.event.sequence;
        }
        if same {
            self.sequence = self.event.sequence;
        }
    }

    // Build synthetic quality events directly in the queue slot. Keeping a
    // second sample in each caller stacks multiple copies on a late update.
    #[inline(never)]
    pub(super) fn scale(
        &mut self,
        cup: &Cup,
        span: Option<&mut RecentSpan>,
        sample: &ScaleEvent,
        quality: Option<(u8, u32)>,
    ) -> bool {
        if sample.received_us == 0 || sample.received_us > i64::MAX as u64 {
            return false;
        }
        let event = self.clear();
        event.kind = EVENT_SCALE;
        event.event_at_us = sample.received_us;
        let mut scale = *sample;
        if let Some((reason, count)) = quality {
            scale.kind = SCALE_QUALITY;
            scale.reason = reason;
            scale.count = count;
            scale.quality_flags = scale_quality_flags(reason);
        } else if scale.kind == SCALE_QUALITY && scale.quality_flags == 0 {
            scale.quality_flags = scale_quality_flags(scale.reason);
        }
        event.payload.scale = scale;
        event.start = *span.as_ref().map_or(&cup.current_start, |s| &s.start);
        self.deliver(&cup.current_start, span.map(|s| &mut s.last_sequence));
        true
    }

    pub(super) fn pressure(
        &mut self,
        cup: &Cup,
        span: Option<&mut RecentSpan>,
        sample: &PressureEvent,
    ) {
        if sample.received_us == 0
            || sample.received_us > i64::MAX as u64
            || !matches!(sample.kind, PRESSURE_EVENT_SAMPLE | PRESSURE_EVENT_QUALITY)
        {
            return;
        }
        let event = self.clear();
        event.kind = EVENT_PRESSURE;
        event.event_at_us = sample.received_us;
        event.start = *span.as_ref().map_or(&cup.current_start, |s| &s.start);
        event.pressure = *sample;
        self.deliver(&cup.current_start, span.map(|s| &mut s.last_sequence));
    }

    pub(super) fn late_quality(
        &mut self,
        cup: &Cup,
        span: &mut RecentSpan,
        at_us: u64,
        quality_flags: u32,
    ) {
        if span.valid == 0 || span.persistence_frozen != 0 {
            return;
        }
        let event = self.clear();
        event.kind = EVENT_QUALITY;
        event.event_at_us = at_us;
        event.start = span.start;
        event.quality_flags = quality_flags;
        self.deliver(&cup.current_start, Some(&mut span.last_sequence));
        span.status = INCOMPLETE;
    }

    pub(super) fn thermal(
        &mut self,
        start: &Start,
        at_us: u64,
        sample: &ThermalSample,
        index: u32,
    ) -> bool {
        if start.id[0] == 0 || at_us == 0 || at_us > i64::MAX as u64 {
            return false;
        }
        let event = self.clear();
        event.kind = EVENT_THERMAL;
        event.event_at_us = at_us;
        event.start = *start;
        event.sequence = index.into();
        event.payload.thermal = *sample;
        self.publish()
    }
}
