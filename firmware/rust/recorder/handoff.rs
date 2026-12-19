//! Queue observations are accepted on the telemetry task. During cleaning,
//! original observations can still complete the previous shot's scale tail.
//! A loss marker follows the tail that is live at delivery time.
#![forbid(unsafe_code)]
use super::{
    Backlog, Cycle, DriveTelemetry, Live, PressureEvent, Recorder, Scale, ScaleEvent, StopSample,
    constants::*,
};

impl Cycle {
    fn observing(&self, rec: &Recorder, loss: bool) -> bool {
        self.cleaning.active == 0
            || if loss {
                rec.cup.tail_active != 0
            } else {
                self.cleaning.preserve_previous_tail != 0
            }
    }
    pub(super) fn scale(&self, rec: &mut Recorder, input: &ScaleEvent, loss: bool) {
        if !self.observing(rec, loss) {
            return;
        }
        if loss {
            let mut gap = *input;
            gap.kind = SCALE_QUALITY;
            gap.reason = SCALE_REASON_INGRESS_LOSS;
            gap.quality_flags = SCALE_QUALITY_INGRESS_LOSS;
            rec.scale_event(&gap);
        } else if self.run.run_active == 0 || input.received_us >= self.run.admission_us {
            rec.scale_event(input);
        }
    }
    pub(super) fn pressure(&self, rec: &mut Recorder, input: &PressureEvent, loss: bool) {
        if !self.observing(rec, loss) {
            return;
        }
        if loss {
            let mut gap = *input;
            gap.kind = PRESSURE_EVENT_QUALITY;
            gap.reason = PRESSURE_REASON_INGRESS_LOSS;
            gap.quality_flags = PRESSURE_QUALITY_INGRESS_LOSS;
            rec.pressure_event(&gap);
        } else {
            rec.pressure_event(input);
        }
    }
    pub(super) fn publish_live(
        &mut self,
        rec: &Recorder,
        live: &mut Live,
        sample: &mut StopSample,
        backlog: &mut Backlog,
    ) {
        rec.live_summary(live);
        rec.cup.stop_input_scale_sample(sample);
        *backlog = rec.depths();
        self.cleaning.live(live.phase);
    }
}

impl Recorder {
    pub(super) fn depths(&self) -> Backlog {
        Backlog {
            scale_depth: self.pending_scale.count.into(),
            scale_dropped: self.pending_scale_dropped,
            scale_high_water: self.pending_scale_high_water,
            pressure_depth: self.pending_pressure.count.into(),
            pressure_dropped: self.pending_pressure_dropped,
            pressure_high_water: self.pending_pressure_high_water,
        }
    }
    pub(super) fn progress(&mut self, drive: &DriveTelemetry, live: &mut Live) {
        if drive.update_preinfusion != 0 {
            self.cup.preinfusion_update(&drive.recorded);
            self.live_summary(live);
        }
    }
    pub(super) fn readiness(&mut self, ble: &Scale, at: u64) {
        if at == 0 {
            return;
        }
        let mut event = ScaleEvent {
            kind: SCALE_QUALITY,
            received_us: at,
            address_type: ble.address_type,
            address: ble.address,
            generation: ble.sample_generation,
            scale_sequence: ble.sample_sequence,
            count: 1,
            ..ScaleEvent::EMPTY
        };
        if ble.selected != 0 {
            event.reason = SCALE_REASON_DEVICE_SELECTION;
            event.quality_flags = SCALE_QUALITY_DEVICE_SELECTION;
            self.scale_event(&event);
        }
        if ble.selected != 0 && ble.connected != 0 && ble.ready != 0 {
            event.reason = SCALE_REASON_STREAM_READY;
            event.quality_flags = 0;
        } else {
            event.reason = SCALE_REASON_DISCONNECT;
            event.quality_flags = SCALE_QUALITY_DISCONNECT;
        }
        self.scale_event(&event);
        self.advance_scale_watermark(at);
    }
}
