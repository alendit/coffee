//! The telemetry queue has three independent loss streams. The two
//! sensor depths include in-flight sends because the telemetry task
//! can preempt either producer before a successful send returns.
#![forbid(unsafe_code)]
use crate::snapshots::{DataPlaneStatus, PressureEvent, ScaleEvent};
use core::sync::atomic::{AtomicU32, Ordering::Relaxed};

pub(super) struct Lane {
    depth: AtomicU32,
    peak: AtomicU32,
}

impl Lane {
    const fn new() -> Self {
        Self {
            depth: AtomicU32::new(0),
            peak: AtomicU32::new(0),
        }
    }

    pub(super) fn release(&self) {
        self.depth.fetch_sub(1, Relaxed);
    }
}

pub(super) static SCALE: Lane = Lane::new();
pub(super) static PRESSURE: Lane = Lane::new();

pub(super) struct Totals {
    queue_peak: u32,
    activity_us: u64,
    captures: u32,
    admissions: u32,
    scale: Loss,
    pressure: Loss,
}

struct Loss {
    dropped: u32,
    reported: u32,
    first: u64,
    last: u64,
}

impl Loss {
    const EMPTY: Self = Self {
        dropped: 0,
        reported: 0,
        first: 0,
        last: 0,
    };

    fn take(&mut self, count: &mut u32, at: &mut u64, first: &mut u64, last: &mut u64) -> bool {
        if self.reported == self.dropped {
            return false;
        }
        *count = self.dropped - self.reported;
        *first = self.first;
        *at = self.first;
        *last = self.last;
        self.reported = self.dropped;
        self.first = 0;
        self.last = 0;
        true
    }
}

impl Totals {
    pub(super) const EMPTY: Self = Self {
        queue_peak: 0,
        activity_us: 0,
        captures: 0,
        admissions: 0,
        scale: Loss::EMPTY,
        pressure: Loss::EMPTY,
    };

    pub(super) fn activity(&self) -> u64 {
        self.activity_us
    }

    pub(super) fn bind(&mut self, now: u64) {
        self.activity_us = now;
        // Scale readiness can be lost before the first queue exists.
        self.admissions = 0;
    }

    #[cfg(any(target_arch = "xtensa", feature = "capture-host"))]
    fn capture(&mut self, sent: bool, depth: u32) {
        if sent {
            self.queue_peak = self.queue_peak.max(depth);
        } else {
            self.captures = self.captures.saturating_add(1);
        }
    }

    pub(super) fn captures(&self) -> u32 {
        self.captures
    }

    #[cfg(any(
        target_arch = "xtensa",
        feature = "lifecycle-host",
        feature = "delivery-host"
    ))]
    pub(super) fn admission(&mut self, sent: bool, depth: u32) {
        if sent {
            self.queue_peak = self.queue_peak.max(depth);
        } else {
            self.admissions = self.admissions.saturating_add(1);
        }
    }

    pub(super) fn take_scale(&mut self, out: &mut ScaleEvent) -> bool {
        self.scale.take(
            &mut out.count,
            &mut out.received_us,
            &mut out.loss_first_us,
            &mut out.loss_last_us,
        )
    }

    pub(super) fn take_pressure(&mut self, out: &mut PressureEvent) -> bool {
        self.pressure.take(
            &mut out.count,
            &mut out.received_us,
            &mut out.loss_first_us,
            &mut out.loss_last_us,
        )
    }

    pub(super) fn snapshot(&self, out: &mut DataPlaneStatus) {
        out.display_uart_activity_us = self.activity_us;
        out.telemetry_queue_high_water = self.queue_peak;
        out.telemetry_dropped_records = self.captures;
        out.shot_admission_dropped = self.admissions;
        out.scale_input_dropped = self.scale.dropped;
        out.pressure_input_dropped = self.pressure.dropped;
        out.scale_input_depth = SCALE.depth.load(Relaxed);
        out.scale_input_high_water = SCALE.peak.load(Relaxed);
        out.pressure_input_depth = PRESSURE.depth.load(Relaxed);
        out.pressure_input_high_water = PRESSURE.peak.load(Relaxed);
        out.scale_input_capacity = crate::snapshots::TELEMETRY_CAPACITY;
        out.pressure_input_capacity = crate::snapshots::TELEMETRY_CAPACITY;
    }
}

#[cfg(any(target_arch = "xtensa", feature = "capture-host"))]
#[inline(never)]
pub(super) fn capture(record: &crate::transport::capture::Record) {
    use crate::inbox_adapter::uart;

    if record.length != 0 {
        // Sample observation time inside the lock. Delayed RX timestamps
        // must never rewind display idle time or hide traffic during OTA.
        uart::locked(|state| state.activity_us = uart::clock());
    }
    // Forwarding starts before telemetry subscribes. There is no gap
    // to report until a queue exists, even though activity is visible.
    if let Some((sent, depth)) = uart::send(record) {
        uart::locked(|state| state.capture(sent, depth));
    }
}

#[cfg(any(target_arch = "xtensa", feature = "sensor-host"))]
pub(super) mod submit {
    use super::*;
    use crate::{inbox_adapter::queue, recorder::constants::*, snapshots::TELEMETRY_CAPACITY};

    impl Lane {
        #[inline(always)]
        fn send(
            &self,
            enqueue: impl FnOnce(&mut u32) -> bool,
            rejected: impl FnOnce(&mut Totals),
        ) -> bool {
            let depth = self.depth.fetch_add(1, Relaxed).wrapping_add(1);
            self.peak.fetch_max(depth.min(TELEMETRY_CAPACITY), Relaxed);
            let mut observed = 0;
            let sent = enqueue(&mut observed);
            // Once the queue has copied an event only the consumer may
            // release this reservation. A failed send never reached it.
            if !sent {
                self.release();
            }
            queue::locked(|state| {
                if sent {
                    state.queue_peak = state.queue_peak.max(observed);
                } else {
                    rejected(state);
                }
            });
            sent
        }
    }

    impl Loss {
        fn add(&mut self, count: u32, at: u64, first: u64, last: u64) {
            let first = if first == 0 { at } else { first };
            self.dropped = self.dropped.saturating_add(count.max(1));
            if self.first == 0 || first < self.first {
                self.first = first;
            }
            self.last = self.last.max(last.max(first));
        }
    }

    pub(crate) fn scale(event: &ScaleEvent) -> bool {
        if event.received_us == 0 || !matches!(event.kind, SCALE_SAMPLE | SCALE_QUALITY) {
            return false;
        }
        let sent = SCALE.send(
            |depth| queue::send_scale(event, depth),
            |state| {
                let count = if event.kind == SCALE_QUALITY {
                    event.count
                } else {
                    1
                };
                state.scale.add(
                    count,
                    event.received_us,
                    event.loss_first_us,
                    event.loss_last_us,
                );
            },
        );
        // The live scale snapshot may have changed even if the recorder
        // queue was full. Wake after releasing the data-plane lock.
        crate::wake_adapter::scale();
        sent
    }

    pub(crate) fn pressure(event: &PressureEvent) -> bool {
        if event.received_us == 0 {
            return false;
        }
        let count = match event.kind {
            PRESSURE_EVENT_SAMPLE if event.has_sample != 0 => 1,
            PRESSURE_EVENT_QUALITY if event.reason != PRESSURE_REASON_NONE => event.count,
            _ => return false,
        };
        PRESSURE.send(
            |depth| queue::send_pressure(event, depth),
            |state| {
                state.pressure.add(
                    count,
                    event.received_us,
                    event.loss_first_us,
                    event.loss_last_us,
                );
            },
        )
    }
}
