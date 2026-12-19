//! Stable time ordering, including when a sample and an edge have the same timestamp.
use super::*;

pub(super) struct Pending<T, const N: usize> {
    items: [T; N],
    pub(super) count: u8,
}

impl<T: Copy, const N: usize> Pending<T, N> {
    fn insert(&mut self, sample: &T, time: impl Fn(&T) -> u64) -> bool {
        const {
            assert!(N <= u8::MAX as usize);
        }
        let Some(slots) = self.items.get_mut(..=usize::from(self.count)) else {
            return false;
        };
        let mut back = slots.iter_mut().rev();
        let Some(mut slot) = back.next() else {
            return false;
        };
        for previous in back {
            if time(previous) <= time(sample) {
                break;
            }
            *slot = *previous;
            slot = previous;
        }
        *slot = *sample;
        self.count += 1;
        true
    }

    fn remove_prefix(&mut self, n: u8) {
        if n == 0 {
            return;
        }
        let Some(rest) = self.count.checked_sub(n) else {
            return;
        };
        for i in 0..usize::from(rest) {
            let Some(copy) = self.items.get(i + usize::from(n)).copied() else {
                return;
            };
            let Some(dest) = self.items.get_mut(i) else {
                return;
            };
            *dest = copy;
        }
        self.count = rest;
    }
}

#[derive(Default)]
pub(super) struct Heater {
    pub(super) count: u8,
    pub(super) on: u8,
    pub(super) flags: u32,
    pub(super) invalid: bool,
}

impl Recorder {
    pub(super) fn collect_pending(&mut self, end: u64) -> Heater {
        let mut heat = Heater::default();
        if self.all_heat_unknown != 0 {
            heat.invalid = true;
            heat.flags = QUALITY_HEAT_LOSS | QUALITY_HEAT_UNKNOWN_ALL;
        }
        let mut n = 0;
        for observation in self
            .pending
            .items
            .iter()
            .take(usize::from(self.pending.count))
        {
            if observation.at_us > end {
                break;
            }
            n += 1;
            if observation.at_us < self.sample_interval_start_us
                || (self.sample_index != 0 && observation.at_us == self.sample_interval_start_us)
            {
                heat.invalid = true;
                heat.flags |= QUALITY_HEAT_LOSS | QUALITY_LATE_OBSERVATION;
            } else if observation.invalid != 0 {
                heat.invalid = true;
                heat.flags |= observation.quality_flags | QUALITY_HEAT_LOSS;
            } else {
                heat.count += 1;
                heat.on += u8::from(observation.heater_on != 0);
            }
        }
        self.pending.remove_prefix(n);
        heat
    }

    pub(super) fn insert_pending(&mut self, observation: &PendingObservation) -> bool {
        self.pending.insert(observation, |v| v.at_us)
    }

    #[inline(never)]
    pub(super) fn scale_event(&mut self, event: &ScaleEvent) {
        if event.received_us == 0
            || event.received_us > i64::MAX as u64
            || !matches!(event.kind, SCALE_SAMPLE | SCALE_QUALITY)
        {
            return;
        }
        if self.pending_scale.insert(event, |e| e.received_us) {
            self.pending_scale_high_water = self
                .pending_scale_high_water
                .max(self.pending_scale.count.into());
        } else {
            self.pending_scale_dropped = self.pending_scale_dropped.saturating_add(1);
            let count = if event.kind == SCALE_QUALITY && event.loss_first_us != 0 {
                event.count.max(1)
            } else {
                1
            };
            self.pending_scale_unreported = self.pending_scale_unreported.saturating_add(count);
            let first = if event.loss_first_us == 0 {
                event.received_us
            } else {
                event.loss_first_us
            };
            if self.pending_scale_drop_first_us == 0 || first < self.pending_scale_drop_first_us {
                self.pending_scale_drop_first_us = first;
            }
            self.pending_scale_drop_last_us = self
                .pending_scale_drop_last_us
                .max(first)
                .max(event.loss_last_us);
        }
        self.flush_pending_scale(self.last_machine_event_us);
    }

    pub(super) fn flush_pending_scale(&mut self, watermark_us: u64) {
        let mut n = 0;
        while n < self.pending_scale.count {
            let Some(mut event) = self.pending_scale.items.get(usize::from(n)).copied() else {
                return;
            };
            let ready = if event.loss_last_us != 0 {
                event.loss_last_us
            } else {
                event.received_us
            };
            if ready > watermark_us {
                break;
            }
            n += 1;
            self.route_scale_event(&mut event);
        }
        self.pending_scale.remove_prefix(n);
        if self.pending_scale_unreported != 0
            && self.pending_scale_drop_last_us != 0
            && self.pending_scale_drop_last_us <= watermark_us
        {
            let mut loss = ScaleEvent {
                kind: SCALE_QUALITY,
                reason: SCALE_REASON_INGRESS_LOSS,
                quality_flags: SCALE_QUALITY_INGRESS_LOSS,
                count: self.pending_scale_unreported,
                received_us: self.pending_scale_drop_first_us,
                loss_first_us: self.pending_scale_drop_first_us,
                loss_last_us: self.pending_scale_drop_last_us,
                generation: self.cup.scale_generation,
                ..ScaleEvent::EMPTY
            };
            if self.cup.scale_device_known != 0 {
                loss.address_type = self.cup.scale_address_type;
                loss.address = self.cup.scale_address;
            }
            self.route_scale_event(&mut loss);
            self.pending_scale_unreported = 0;
            self.pending_scale_drop_first_us = 0;
            self.pending_scale_drop_last_us = 0;
        }
    }

    #[inline(never)]
    pub(super) fn pressure_event(&mut self, event: &PressureEvent) {
        if event.received_us == 0
            || event.received_us > i64::MAX as u64
            || !match event.kind {
                PRESSURE_EVENT_SAMPLE => event.has_sample != 0,
                PRESSURE_EVENT_QUALITY => event.reason != PRESSURE_REASON_NONE,
                _ => false,
            }
        {
            return;
        }
        if self.pending_pressure.insert(event, |e| e.received_us) {
            self.pending_pressure_high_water = self
                .pending_pressure_high_water
                .max(self.pending_pressure.count.into());
            self.flush_pending_pressure(self.last_machine_event_us);
        } else {
            self.pending_pressure_dropped = self.pending_pressure_dropped.saturating_add(1);
            let first = if event.loss_first_us != 0 {
                event.loss_first_us
            } else {
                event.received_us
            };
            self.route_pressure_event(&mut PressureEvent {
                kind: PRESSURE_EVENT_QUALITY,
                reason: PRESSURE_REASON_RECORDER_OVERFLOW,
                quality_flags: PRESSURE_QUALITY_RECORDER_OVERFLOW,
                count: if event.kind == PRESSURE_EVENT_QUALITY {
                    event.count.max(1)
                } else {
                    1
                },
                generation: event.generation,
                sequence: event.sequence,
                received_us: first,
                loss_first_us: first,
                loss_last_us: event.loss_last_us.max(first),
                ..PressureEvent::EMPTY
            });
        }
    }

    pub(super) fn flush_pending_pressure(&mut self, watermark_us: u64) {
        if watermark_us == 0 {
            return;
        }
        let mut n = 0;
        while n < self.pending_pressure.count {
            let Some(mut event) = self.pending_pressure.items.get(usize::from(n)).copied() else {
                return;
            };
            if event.received_us > watermark_us
                || (self.cup.active != 0 && event.received_us > self.latest_cycle_us)
                || (self.cup.active == 0
                    && self.cup.tail_active != 0
                    && event.received_us > self.last_machine_event_us)
            {
                break;
            }
            self.route_pressure_event(&mut event);
            n += 1;
        }
        self.pending_pressure.remove_prefix(n);
    }
}
