//! Serial observations on the telemetry task. A dropped record invalidates
//! button and heater evidence. A stale machine also ends thermal recovery.
//! A run boundary establishes a new epoch even when its counter wraps.
#![forbid(unsafe_code)]
use super::{Cycle, Recorder, RxFrame, Signals, constants::*};
use crate::snapshots::TELEMETRY_FRESH_MS;
use crate::temperature;

const STALE_US: u64 = TELEMETRY_FRESH_MS as u64 * 1_000;
const LOSS: u32 = QUALITY_TELEMETRY_GAP | QUALITY_HEAT_LOSS | QUALITY_HEAT_UNKNOWN_ALL;

impl Signals {
    fn forget_original(&mut self) {
        self.original_lcc_known = 0;
        self.original_pump = 0;
        self.original_valve = 0;
        self.original_lcc_rx_us = 0;
    }
    fn invalidate(&mut self) {
        self.telemetry_gap_generation = self.telemetry_gap_generation.wrapping_add(1);
        self.gicar_known = 0;
        self.lcc_known = 0;
        self.forget_original();
        self.brew_button = 0;
        self.steam_button = 0;
        self.hot_water_button = 0;
        self.pump = 0;
        self.valve = 0;
    }
}

impl Cycle {
    pub(super) fn receive(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        frame: &RxFrame,
        at: u64,
        mode: &super::MeterView,
    ) {
        self.sensor_c = frame.sensor;
        s.last_gicar_rx_us = at;
        s.sensor_rx_us = at;
        s.gicar_known = 1;
        s.brew_button_rx_us = at;
        s.steam_button_rx_us = at;
        s.hot_water_button_rx_us = at;
        s.steam_button = frame.steam;
        s.hot_water_button = frame.water;
        self.last_frame_us = self.last_frame_us.max(at);
        self.stale_gap_active = 0;
        let power_on = self.powered == 0;
        if power_on {
            self.powered = 1;
            self.powered_at_us = at;
        }
        if self.buttons(s, rec, frame.brew != 0, mode.steam_mode != 0, power_on) {
            return;
        }
        let offset = temperature::offset(mode.steam_mode_known != 0, mode.steam_mode != 0);
        self.sample(frame.sensor - offset, offset);
        self.sequence = self.sequence.wrapping_add(1);
    }

    pub(super) fn stale_gap(&mut self, s: &mut Signals, rec: &mut Recorder, at: u64) -> bool {
        if self.last_frame_us == 0 || at.saturating_sub(self.last_frame_us) <= STALE_US {
            self.stale_gap_active = 0;
            return false;
        }
        if self.stale_gap_active != 0 {
            return false;
        }
        rec.stale_machine(at);
        rec.native_close_thermal_recovery(at, super::cycle::POWER_OR_TELEMETRY);
        s.invalidate();
        self.stale_gap_active = 1;
        true
    }

    pub(super) fn dropped(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        count: u32,
        at: u64,
    ) -> bool {
        if self.telemetry_dropped_seen == count {
            return false;
        }
        self.telemetry_dropped_seen = count;
        rec.transport_gap(at, LOSS);
        s.invalidate();
        self.drop_count(s, at);
        self.stale_gap_active =
            (self.last_frame_us != 0 && at.wrapping_sub(self.last_frame_us) > STALE_US).into();
        true
    }

    pub(super) fn transport_loss(&mut self, s: &mut Signals, rec: &mut Recorder, at: u64) {
        rec.transport_gap(at, LOSS);
        s.telemetry_gap_generation = s.telemetry_gap_generation.wrapping_add(1).max(1);
        s.gicar_known = 0;
        s.lcc_known = 0;
        s.timer_known = 0;
        s.brew_button = 0;
        s.brew_button_rx_us = 0;
        s.brew_rise_rx_us = 0;
        s.last_gicar_rx_us = 0;
        s.last_lcc_rx_us = 0;
        s.forget_original();
        self.stale(s);
        self.last_frame_us = 0;
    }

    pub(super) fn new_run(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        at: u64,
        run: &super::StopRun,
    ) {
        let generation = s.telemetry_gap_generation.wrapping_add(1).max(1);
        let cleaning = s.cleaning_shot_id;
        self.run = *run;
        self.boundary(rec, at);
        self.stale(s);
        *s = Signals::EMPTY;
        s.telemetry_gap_generation = generation;
        s.steam_mode_known = 1;
        if self.cleaning.active != 0 {
            s.cleaning_shot_id = cleaning;
        }
        self.last_frame_us = 0;
        self.sensor_c = f32::NAN;
        self.stale_gap_active = 0;
    }
}
