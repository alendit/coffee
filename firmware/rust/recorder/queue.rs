//! One telemetry producer and one storage consumer share the loss ledger.
//! A storage failure can arrive while a different loss is being written.
//! Every acknowledgment is conditional on both generation and revision.
#![forbid(unsafe_code)]
use super::{constants::*, queue_adapter as io, same_id};
use crate::{
    pump::state::Access,
    snapshots::{ShotEvent, ShotLoss},
};

pub(super) struct Ledger {
    loss: ShotLoss,
    #[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
    history: u32,
    pub high_water: u32,
    pub dropped: u32,
}

impl Ledger {
    pub(super) const EMPTY: Self = Self {
        loss: ShotLoss::EMPTY,
        #[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
        history: 0,
        high_water: 0,
        dropped: 0,
    };

    #[cfg(any(target_arch = "xtensa", feature = "delivery-host"))]
    pub(super) fn advance_history(&mut self) -> u32 {
        self.history = self.history.wrapping_add(1).max(1);
        self.history
    }

    fn pending(&self) -> bool {
        self.loss.revision != 0
    }

    pub(super) fn generation(&self) -> u32 {
        self.loss.generation
    }

    pub(super) fn snapshot(&self) -> Option<&ShotLoss> {
        self.pending().then_some(&self.loss)
    }

    pub(super) fn acknowledge(&mut self, generation: u32, revision: u32) -> bool {
        if !self.pending() || generation != self.loss.generation || revision != self.loss.revision {
            return false;
        }
        self.loss.revision = 0;
        true
    }

    pub(super) fn latch(&mut self, event: &ShotEvent, dropped: bool) -> u32 {
        let flags = event.quality_flags | QUALITY_STORAGE_LOSS;
        let loss = &mut self.loss;
        if loss.revision == 0 {
            let generation = loss.generation.wrapping_add(1).max(1);
            *loss = ShotLoss::EMPTY;
            loss.generation = generation;
            loss.revision = 1;
            loss.start = event.start;
            loss.failed_sequence = event.sequence;
            loss.failed_at_us = event.event_at_us;
            loss.minimum_duration_observed = event.observed_duration().into();
            loss.quality_flags = flags;
        } else if loss.has_secondary == 0 && !same_id(&event.start.id, &loss.start.id) {
            loss.secondary_start = event.start;
            loss.secondary_failed_sequence = event.sequence;
            loss.secondary_failed_at_us = event.event_at_us;
            loss.secondary_quality_flags = flags;
            loss.secondary_minimum_duration_observed = event.observed_duration().into();
            loss.has_secondary = 1;
            loss.revision = 2;
        }
        if dropped {
            self.dropped = self.dropped.saturating_add(1);
        }
        loss.generation
    }

    // With a loss in progress the second shot must join that generation
    // before storage can acknowledge it. Never send a caller's event
    // or a reference to the ledger while holding this lock.
    pub(super) fn prepare(&mut self, access: &mut Access, event: &mut ShotEvent) -> bool {
        if let Some((reason, _)) = event.terminal() {
            access
                .recipes()
                .stopped(event.start.start_monotonic_us, reason);
        } else if event.kind == EVENT_SAMPLE {
            let percent = access.drive().sample(&event.start.id);
            event.pump_strength_percent_valid = percent.is_some().into();
            event.pump_strength_percent = percent.unwrap_or_default();
        }
        if !self.pending() {
            return true;
        }
        if !optional(event) {
            self.latch(event, false);
        }
        false
    }

    pub(super) fn receipt(&mut self, event: &ShotEvent, depth: Option<u32>) {
        if let Some(depth) = depth {
            self.high_water = self.high_water.max(depth);
        } else if boundary(event) {
            self.latch(event, true);
        } else {
            // A sequence gap preserves the staged shot after a lost reading.
            self.dropped = self.dropped.saturating_add(1);
        }
    }
}

fn optional(event: &ShotEvent) -> bool {
    matches!(event.kind, EVENT_PROFILE | EVENT_THERMAL)
}

fn boundary(event: &ShotEvent) -> bool {
    matches!(event.kind, EVENT_START | EVENT_TERMINAL | EVENT_DISCARD)
        || (event.kind == EVENT_SCALE_UPDATE && event.scale_metrics.has_scale_tail_end != 0)
}

// Keep three places for the start, terminal and final scale update.
// The only producer is telemetry. The consumer can free room during
// admission, so the queue's actual send result is authoritative.
pub(super) fn emit(event: &mut ShotEvent) -> bool {
    if !io::coffee_event_available() {
        if !optional(event) {
            io::latch(event, true);
        }
        return false;
    }
    if !io::prepare(event) {
        return false;
    }
    let mut depth = 0;
    let sent = (boundary(event) || io::coffee_event_space() > 3)
        && io::coffee_event_send(event, &mut depth);
    io::receipt(event, sent.then_some(depth));
    sent
}
