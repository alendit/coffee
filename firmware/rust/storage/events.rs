//! Synchronous queue boundary. A producer initializes the member selected
//! by the tag. No union read is permitted under a different tag.
use crate::{
    recorder::{constants::*, same_id},
    snapshots::*,
};
include!(concat!(env!("OUT_DIR"), "/storage_commands.rs"));

impl ShotEvent {
    pub(super) fn thermal_sample(&self) -> Option<&ThermalSample> {
        if self.kind != EVENT_THERMAL {
            return None;
        }
        Some(unsafe { &self.payload.thermal })
    }
    #[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
    pub(super) fn scale_sample(&self) -> Option<&ScaleEvent> {
        if self.kind != EVENT_SCALE {
            return None;
        }
        Some(unsafe { &self.payload.scale })
    }
    #[cfg(any(
        target_arch = "xtensa",
        feature = "sqlite-host",
        feature = "event-host"
    ))]
    pub(crate) fn terminal(&self) -> Option<(&[u8; 64], &Preinfusion)> {
        if self.kind != EVENT_TERMINAL {
            return None;
        }
        Some(unsafe { (&self.payload.stop_reason, &self.detail.preinfusion) })
    }
    #[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
    pub(super) fn profile_entry(&self) -> Option<TraceEntry> {
        if self.kind != EVENT_PROFILE {
            return None;
        }
        Some(unsafe { self.detail.profile })
    }
}

impl ShotEvent {
    pub(crate) fn observed_duration(&self) -> bool {
        if self
            .event_at_us
            .saturating_sub(self.start.start_monotonic_us)
            < MINIMUM_DURATION_US
        {
            return false;
        }
        match self.kind {
            EVENT_SAMPLE => {
                self.cycle_count == 5
                    && self.interval_end_us == self.event_at_us
                    && self.interval_start_us <= self.interval_end_us
                    && self.quality_flags & QUALITY_SEQUENCE_GAP == 0
            }
            EVENT_TERMINAL => {
                self.expected_sequence == self.sequence
                    && matches!(self.terminal_status, COMPLETE | INCOMPLETE)
            }
            _ => false,
        }
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_shot_event_has_minimum_duration(event: Option<&ShotEvent>) -> bool {
    event.is_some_and(ShotEvent::observed_duration)
}

// Choose the continuation once, from the complete queue entry and the
// matching generation of the loss latch. Only a successful write publishes.
#[unsafe(no_mangle)]
pub extern "C" fn coffee_storage_route(event: &ShotEvent, loss: Option<&ShotLoss>) -> u8 {
    let tail = &event.scale_metrics;
    let open = tail.scale_tail_reason == SCALE_TAIL_OPEN;
    let closing = match event.kind {
        EVENT_DISCARD => true,
        EVENT_TERMINAL => tail.has_scale_tail_reason == 0 || !open,
        EVENT_SCALE_UPDATE => {
            tail.has_scale_tail_reason != 0 && tail.has_scale_tail_end != 0 && !open
        }
        EVENT_THERMAL => {
            // The producer initializes the thermal member for this event tag.
            return if event
                .thermal_sample()
                .is_some_and(|s| s.phase == THERMAL_CLOSE)
            {
                SCHEDULE_FIT
            } else {
                RECORD_ONLY
            };
        }
        _ => false,
    };
    if !closing {
        return RECORD_ONLY;
    }
    if loss.is_some_and(|l| {
        same_id(&event.start.id, &l.start.id)
            || (l.has_secondary != 0 && same_id(&event.start.id, &l.secondary_start.id))
    }) {
        return RECOVER_LOSS;
    }
    if event.kind != EVENT_DISCARD && matches!(event.terminal_status, COMPLETE | INCOMPLETE) {
        PUBLISH_HISTORY
    } else {
        RECORD_ONLY
    }
}
