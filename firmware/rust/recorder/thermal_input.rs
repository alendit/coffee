//! Control receives fresh measurements on every sample. The recorder gets
//! at most one observation per second, including during thermal recovery.
#![forbid(unsafe_code)]
use super::{
    Cycle, Inlet, MeterView, Recorder, Signals, Status, ThermalObservation, ThermalReading,
    constants::*,
};
use crate::{math::lrint, snapshots::TELEMETRY_FRESH_MS};

fn milli(value: f32) -> (i32, u8) {
    if (-1_000_000.0..=1_000_000.0).contains(&value) {
        (lrint(f64::from(value * 1000.0)) as i32, 1)
    } else {
        (0, 0)
    }
}

fn recent(now: u64, time: u64, budget: u64) -> bool {
    time != 0 && time <= now && now - time <= budget
}

impl ThermalReading {
    #[allow(clippy::too_many_arguments)]
    pub(super) fn observe(
        &self,
        c: &mut Cycle,
        s: &mut Signals,
        rec: &mut Recorder,
        brew: &Status,
        m: &MeterView,
        inlet: &Inlet,
    ) {
        let now = self.at_us;
        if now == 0 {
            return;
        }
        let mut observation = ThermalObservation::EMPTY;
        observation.at_us = now;
        let sample = &mut observation.sample;
        let (raw, valid) = milli(c.sensor_c);
        sample.sensor_temperature_milli_c = raw;
        sample.sensor_temperature_valid = (valid != 0
            && recent(now, s.sensor_rx_us, u64::from(TELEMETRY_FRESH_MS) * 1000))
        .into();
        (sample.display_offset_milli_c, sample.display_offset_valid) = milli(self.display_offset_c);
        if brew.engaged != 0
            && brew.control_mode == 1
            && brew.brew_override_enabled != 0
            && (0.0..=1.0).contains(&brew.total_demand)
        {
            sample.heater_request_permille = milli(brew.total_demand).0;
            sample.heater_request_valid = 1;
            sample.heater_owner_id = crate::snapshots::BREW_OWNER_ID;
        }
        sample.heater_actual_permille = m.heater_actual_permille.into();
        sample.heater_actual_valid = (m.heater_actual_rx_us != 0).into();
        s.heater_actual_rx_us = m.heater_actual_rx_us;
        s.heater_actual_permille = m.heater_actual_permille;
        s.heater_actual_valid = sample.heater_actual_valid;
        if brew.brew_path_owner_active != 0 {
            sample.path_owner_id = crate::snapshots::BREW_OUTPUT_OWNER_ID;
        }
        sample.pump_on = (brew.brew_path_pump_on != 0).into();
        sample.valve_on = (brew.brew_path_valve_on != 0).into();
        if self.output_valid != 0 {
            sample.reported_output_flow_valid = 1;
            sample.reported_output_flow_cg_s = self.output_flow;
            sample.reported_output_flow_at_us = self.output_us;
            sample.reported_output_flow_source = FLOW_SOURCE_SCALE_REPORTED;
        }
        s.reported_output_flow_rx_us = sample.reported_output_flow_at_us;
        s.reported_output_flow_cg_s = sample.reported_output_flow_cg_s;
        s.reported_output_flow_valid = sample.reported_output_flow_valid;
        let flowing = sample.pump_on != 0 && sample.valve_on != 0;
        if flowing && inlet.tracking_at(now) {
            (
                sample.pump_inlet_estimate_milli_g_s,
                sample.pump_inlet_estimate_valid,
            ) = milli(inlet.predicted_flow_g_s);
            sample.pump_inlet_estimate_at_us = inlet.last_sample_us;
            if sample.pump_inlet_estimate_valid != 0 {
                sample.pump_inlet_estimate_source = FLOW_SOURCE_PUMP_MODEL;
            }
        }
        s.pump_model_flow_rx_us = if sample.pump_inlet_estimate_valid != 0 {
            sample.pump_inlet_estimate_at_us
        } else {
            0
        };
        s.pump_model_flow_milli_g_s = sample.pump_inlet_estimate_milli_g_s;
        s.pump_model_flow_valid = sample.pump_inlet_estimate_valid;
        let onset = rec.thermal_cup_onset();
        let in_cup = onset != 0 && now >= onset;
        if !flowing {
            sample.water_load_valid = 1;
        } else if !in_cup && (rec.thermal_trace_active != 0 || self.pending != 0) {
            sample.water_load_valid = 1;
            sample.water_load_milli_g_s = 1300;
            sample.water_load_source = WATER_LOAD_INITIAL;
        } else if in_cup
            && sample.reported_output_flow_valid != 0
            && sample.reported_output_flow_at_us >= onset
            && (0..=i32::MAX / 10).contains(&sample.reported_output_flow_cg_s)
        {
            sample.water_load_valid = 1;
            sample.water_load_milli_g_s = sample.reported_output_flow_cg_s * 10;
            sample.water_load_source = WATER_LOAD_REPORTED_OUTPUT;
        }
        if recent(now, c.thermal_last_sample_us, 999_999) {
            return;
        }
        c.thermal_last_sample_us = now;
        rec.thermal_observation(&observation);
    }
}
