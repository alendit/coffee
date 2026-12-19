//! Synchronous queue boundary. A producer initializes the member selected
//! by the tag. No union read is permitted under a different tag.
use crate::{recorder::constants::*, snapshots::*};
include!(concat!(env!("OUT_DIR"), "/storage_commands.rs"));

impl ShotEvent {
    #[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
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
