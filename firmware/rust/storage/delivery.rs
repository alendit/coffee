//! One event or a detached loss per operation. The storage worker
//! releases the data-plane lock before touching the database.
#![forbid(unsafe_code)]
use super::{
    admission::DROPPED,
    delivery_adapter::{self as io, Delivery},
};
use crate::{
    recorder::{constants::*, same_id},
    snapshots::{ShotEvent, ShotLoss},
};

#[derive(PartialEq)]
enum Route {
    Record,
    Publish,
    Recover,
    Fit,
}

// Choose the continuation once, from the complete queue entry and the
// matching generation of the loss latch. Only a successful write publishes.
fn route(event: &ShotEvent, loss: Option<&ShotLoss>) -> Route {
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
                Route::Fit
            } else {
                Route::Record
            };
        }
        _ => false,
    };
    if !closing {
        return Route::Record;
    }
    if loss.is_some_and(|l| {
        same_id(&event.start.id, &l.start.id)
            || (l.has_secondary != 0 && same_id(&event.start.id, &l.secondary_start.id))
    }) {
        return Route::Recover;
    }
    if event.kind != EVENT_DISCARD && matches!(event.terminal_status, COMPLETE | INCOMPLETE) {
        Route::Publish
    } else {
        Route::Record
    }
}

// Only this worker consumes the FIFO. While the fit still owns its
// arena, leave the next thermal close in the queue, preserving order.
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(super) fn defer(event: &ShotEvent) -> bool {
    route(event, None) == Route::Fit
}

impl Delivery<'_> {
    #[inline(always)]
    pub(super) fn event(&mut self, event: &ShotEvent, loss: Option<&mut ShotLoss>) -> bool {
        let next = route(event, loss.as_deref());
        if next == Route::Recover {
            if !loss.is_some_and(|snapshot| self.recover(snapshot)) {
                return false;
            }
            io::history();
            return true;
        }

        match self.store.apply(Some(event), None) {
            DROPPED => {
                io::dropped();
                return true;
            }
            0 => (),
            code => {
                self.capture_error(code);
                io::lost(event);
                self.report(false);
                return false;
            }
        }
        match next {
            Route::Publish => io::history(),
            Route::Fit => return self.fit(event),
            _ => (),
        }
        true
    }

    // Reuse the same PSRAM slot for both writes. A concurrent arrival
    // changes the revision, so a stale receipt leaves the ledger intact.
    #[inline(never)]
    pub(super) fn recover(&mut self, loss: &mut ShotLoss) -> bool {
        if !matches!(self.store.apply(None, Some(loss)), 0 | DROPPED) {
            self.report(true);
            return false;
        }
        if loss.has_secondary != 0 {
            loss.has_secondary = 0;
            loss.start = loss.secondary_start;
            loss.failed_sequence = loss.secondary_failed_sequence;
            loss.failed_at_us = loss.secondary_failed_at_us;
            loss.quality_flags = loss.secondary_quality_flags;
            loss.minimum_duration_observed = loss.secondary_minimum_duration_observed;
            if !matches!(self.store.apply(None, Some(loss)), 0 | DROPPED) {
                self.report(true);
                return false;
            }
        }
        io::acknowledge(loss.generation, loss.revision)
    }

    #[inline(never)]
    fn report(&mut self, loss: bool) {
        let ready = self.store.available();
        let fallback = match (loss, ready) {
            (true, false) => c"SQLite loss recovery failed",
            (true, true) => c"shot loss discard failed",
            (false, false) => c"SQLite transaction failed",
            (false, true) => c"shot event transaction failed",
        };
        super::health::database(Some(self.store.diagnostic().unwrap_or(fallback)));
        if !ready {
            *self.retry = io::now().wrapping_add(5_000_000);
        }
    }
}
