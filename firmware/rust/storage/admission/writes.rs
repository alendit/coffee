//! Bind each event using the same column order as the prepared query.
//! At the start of a loan all parameters are SQL NULL.
use super::*;
use crate::storage::{
    queries::Query::*,
    sqlite_adapter::{Cursor, Store},
};

type Written = Result<(), i32>;

impl Store {
    pub(super) fn sample(&mut self, e: &ShotEvent) -> Written {
        self.query(SampleInsert, c"write staged machine interval", |q| {
            q.text(1, &e.start.id);
            q.int(2, e.sample_index as i64);
            q.int(3, e.interval_start_us as i64);
            q.int(4, e.interval_end_us as i64);
            q.int(5, e.cycle_count as i64);
            if e.temperature_valid != 0 && e.temperature_observations != 0 {
                q.real(6, e.temperature_mean_c);
                q.real(8, e.display_offset_mean_c);
            }
            q.int(7, e.temperature_observations as i64);
            if e.heat_valid != 0 && e.heater_observations != 0 {
                q.real(9, e.heater_percent);
            }
            q.int(10, e.heater_observations as i64);
            q.int(11, e.quality_flags as i64);
            q.optional(
                12,
                e.pump_strength_percent_valid != 0 && e.pump_strength_percent <= 100,
                e.pump_strength_percent as i64,
            );
            q.int(13, e.sequence as i64);
            q.insert(1)
        })
    }

    pub(super) fn thermal(&mut self, e: &ShotEvent, pending: bool) -> Written {
        let s = e.thermal_sample().ok_or(MISUSE)?;
        let query = if pending {
            ThermalInsertPending
        } else {
            ThermalInsertDurable
        };
        self.query(query, c"write thermal context", |q| {
            q.text(1, &e.start.id);
            q.int(2, e.sequence as i64);
            q.int(3, e.event_at_us as i64);
            q.int(4, s.phase as i64);
            q.int(5, s.close_reason as i64);
            q.optional(
                6,
                s.sensor_temperature_valid != 0,
                s.sensor_temperature_milli_c as i64,
            );
            q.optional(
                7,
                s.display_offset_valid != 0,
                s.display_offset_milli_c as i64,
            );
            q.optional(
                8,
                s.heater_request_valid != 0,
                s.heater_request_permille as i64,
            );
            q.optional(
                9,
                s.heater_actual_valid != 0,
                s.heater_actual_permille as i64,
            );
            q.int(10, s.heater_owner_id as i64);
            q.int(11, (s.pump_on != 0) as i64);
            q.int(12, (s.valve_on != 0) as i64);
            q.int(13, s.path_owner_id as i64);
            if s.reported_output_flow_valid != 0 {
                q.int(14, s.reported_output_flow_at_us as i64);
                q.int(15, s.reported_output_flow_cg_s as i64);
                q.int(16, s.reported_output_flow_source as i64);
            } else {
                q.int(16, 0);
            }
            if s.pump_inlet_estimate_valid != 0 {
                q.int(17, s.pump_inlet_estimate_at_us as i64);
                q.int(18, s.pump_inlet_estimate_milli_g_s as i64);
                q.int(19, s.pump_inlet_estimate_source as i64);
            } else {
                q.int(19, 0);
            }
            q.optional(20, s.water_load_valid != 0, s.water_load_milli_g_s as i64);
            q.int(21, s.water_load_source as i64);
            q.int(22, s.lost_before as i64);
            q.insert(4)
        })
    }

    pub(super) fn scale(&mut self, e: &ShotEvent, flags: u32) -> Written {
        let s = e.scale_sample().ok_or(MISUSE)?;
        self.query(ScaleInsert, c"write staged scale event", |q| {
            q.text(1, &e.start.id);
            q.int(2, e.sequence as i64);
            q.int(3, s.received_us as i64);
            q.int(4, s.kind as i64);
            q.int(5, s.reason as i64);
            q.int(6, s.address_type as i64);
            q.blob(7, &s.address);
            q.int(8, s.generation as i64);
            q.int(9, s.scale_sequence as i64);
            if s.kind == SCALE_SAMPLE {
                q.int(10, s.weight_cg as i64);
                q.int(11, s.filtered_weight_cg as i64);
                q.int(12, s.reported_flow_cg_s as i64);
                q.int(13, s.scale_timer_ms as i64);
                q.int(14, s.display_unit_code as i64);
                q.int(15, s.battery_percent as i64);
                q.int(16, s.smoothing as i64);
                q.int(17, s.raw_byte_18 as i64);
            }
            q.int(18, s.count as i64);
            q.int(19, s.request_id as i64);
            q.int(20, s.detail_status as i64);
            q.int(21, flags as i64);
            if s.loss_first_us != 0 {
                q.int(22, s.loss_first_us as i64);
                q.int(23, s.loss_last_us as i64);
            }
            q.insert(2)
        })
    }

    pub(super) fn pressure(&mut self, e: &ShotEvent, flags: u32) -> Written {
        let p = &e.pressure;
        self.query(PressureInsert, c"write staged pressure event", |q| {
            q.text(1, &e.start.id);
            q.int(2, e.sequence as i64);
            q.int(3, p.received_us as i64);
            q.int(4, p.kind as i64);
            q.int(5, p.reason as i64);
            q.int(6, p.generation as i64);
            q.int(7, p.sequence as i64);
            if p.kind == PRESSURE_EVENT_SAMPLE && p.has_sample != 0 {
                q.int(8, p.adc_code as i64);
                q.int(9, p.sensor_voltage_uv as i64);
                q.int(10, p.raw_pressure_millibar as i64);
                q.optional(
                    11,
                    p.has_filtered_pressure != 0,
                    p.filtered_pressure_millibar as i64,
                );
                q.int(12, (p.pressure_valid != 0) as i64);
            }
            q.int(13, p.calibration_version as i64);
            q.int(14, (p.quality_flags | flags) as i64);
            q.int(15, p.count as i64);
            if p.loss_first_us != 0 && p.loss_last_us >= p.loss_first_us {
                q.int(16, p.loss_first_us as i64);
                q.int(17, p.loss_last_us as i64);
            }
            if p.i2c_operation != 0 {
                q.int(18, p.i2c_operation as i64);
                q.int(19, p.i2c_error_code as i64);
            }
            q.insert(3)
        })
    }

    pub(super) fn correction(&mut self, e: &ShotEvent) -> Written {
        let flags = e.quality_flags;
        let all = flags & QUALITY_HEAT_UNKNOWN_ALL != 0;
        if !all && flags & (QUALITY_HEAT_LOSS | QUALITY_LATE_OBSERVATION) == 0 {
            return Ok(());
        }
        self.query(HeatInsert, c"stage heat correction", |q| {
            q.text(1, &e.start.id);
            q.int(2, e.sequence as i64);
            q.int(3, e.event_at_us as i64);
            q.int(4, flags as i64);
            q.int(5, all as i64);
            q.write()
        })
    }

    pub(super) fn apply_heat(&mut self, id: &[u8]) -> Written {
        self.corrections(c"apply staged heat corrections", |read, update| {
            read.text(1, id);
            // A correction affects only samples already present when the
            // event was recorded, even if it invalidates a whole shot.
            while read.next()? {
                update.text(1, id);
                update.int(2, read.column(0));
                update.int(3, read.column(2));
                update.int(4, read.column(3));
                update.int(5, read.column(1));
                update.repeat()?;
            }
            Ok(())
        })
    }
}

impl StagedShot {
    pub(super) fn insert(&self, db: &mut Store) -> Written {
        db.query(ShotInsert, c"write completed shot summary", |q| {
            let s = &self.start;
            q.text(1, &s.id);
            q.text(2, &s.recipe_id);
            q.int(3, s.recipe_revision as i64);
            q.text(4, &s.runtime_id);
            q.text(5, &s.firmware_revision);
            q.text(6, &s.profile_revision);
            q.int(7, s.start_monotonic_us as i64);
            q.optional(8, s.start_utc_us > 0, s.start_utc_us);
            q.int(9, s.metric_definition_revision as i64);
            q.int(10, s.requested_monotonic_us as i64);
            q.int(11, s.admission_monotonic_us as i64);
            q.optional(12, self.has_end != 0, self.end_us as i64);
            q.int(13, self.status as i64);
            q.int(14, self.quality_flags as i64);
            q.int(15, self.last_sequence as i64);
            q.int(16, self.sequence_contiguous as i64);
            q.int(17, self.scale_quality_flags as i64);
            self.bind_scale(q);
            let p = &self.preinfusion;
            q.optional(28, p.has_bloom_start_us != 0, p.bloom_start_us as i64);
            q.optional(29, p.has_bloom_end_us != 0, p.bloom_end_us as i64);
            q.optional(
                30,
                p.has_normal_brew_start_us != 0,
                p.normal_brew_start_us as i64,
            );
            q.int(31, p.failure_reason as i64);
            q.int(32, (p.stop_request_failed != 0) as i64);
            if self.stop_reason[0] != 0 {
                q.text(33, &self.stop_reason);
            }
            if self.profile_trace_count != 0 {
                let trace = self
                    .profile_trace
                    .get(..self.profile_trace_count as usize)
                    .ok_or(MISUSE)?;
                q.blob(34, trace.as_flattened());
            }
            q.write()
        })
    }
    fn bind_scale(&self, q: &mut Cursor<'_>) {
        let s = &self.scale_metrics;
        q.optional(
            18,
            s.has_scale_policy_revision != 0,
            s.scale_policy_revision as i64,
        );
        q.optional(
            19,
            s.has_scale_baseline != 0,
            s.scale_baseline_weight_cg as i64,
        );
        q.optional(
            20,
            s.has_scale_baseline != 0,
            s.scale_baseline_start_us as i64,
        );
        q.optional(
            21,
            s.has_scale_baseline != 0,
            s.scale_baseline_end_us as i64,
        );
        q.optional(22, s.has_cup_onset != 0, s.cup_onset_us as i64);
        q.optional(23, s.has_scale_tail_end != 0, s.scale_tail_end_us as i64);
        q.optional(
            24,
            s.has_last_weight_delta != 0,
            s.last_weight_delta_cg as i64,
        );
        q.optional(25, s.has_final_yield != 0, s.final_yield_cg as i64);
        q.optional(26, s.has_cup_duration != 0, s.cup_duration_us as i64);
        q.optional(27, s.has_scale_tail_reason != 0, s.scale_tail_reason as i64);
    }
}
