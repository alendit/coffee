//! Each staged operation names one private slot in the active session.
//! The order in this table is the preparation and teardown order.
#![forbid(unsafe_code)]
use super::sqlite_adapter::Store;
use core::ffi::CStr;

macro_rules! statements {
    ($($name:ident => ($sql:literal, $description:literal),)*) => {
        #[derive(Clone, Copy)]
        pub(super) enum Query { $($name,)* }
        const QUERIES: &[(Query, &CStr, &CStr)] = &[$((Query::$name,$sql,$description),)*];
    };
}

statements! {
    SampleInsert => (
        c"INSERT INTO temp.coffee_pending_samples(shot_id,sample_index,\
        interval_start_us,interval_end_us,cycle_count,temperature_mean_c,\
        temperature_observations,temperature_display_offset_c,heat_percent,\
        heater_observations,quality_flags,pump_strength_percent,event_sequence) \
        VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)",
        c"prepare staged machine interval"),
    ThermalInsertPending => (
        c"INSERT INTO temp.coffee_pending_thermal_samples(shot_id,trace_index,\
        at_us,phase,close_reason,sensor_temperature_milli_c,\
        display_offset_milli_c,heater_request_permille,heater_actual_permille,\
        heater_owner_id,pump_on,valve_on,path_owner_id,\
        reported_output_flow_at_us,reported_output_flow_cg_s,\
        reported_output_flow_source,pump_inlet_estimate_at_us,\
        pump_inlet_estimate_milli_g_s,pump_inlet_estimate_source,\
        water_load_milli_g_s,water_load_source,lost_before) \
        VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        c"prepare staged thermal context"),
    ThermalInsertDurable => (
        c"INSERT INTO main.shot_thermal_samples(shot_id,trace_index,\
        at_us,phase,close_reason,sensor_temperature_milli_c,\
        display_offset_milli_c,heater_request_permille,heater_actual_permille,\
        heater_owner_id,pump_on,valve_on,path_owner_id,\
        reported_output_flow_at_us,reported_output_flow_cg_s,\
        reported_output_flow_source,pump_inlet_estimate_at_us,\
        pump_inlet_estimate_milli_g_s,pump_inlet_estimate_source,\
        water_load_milli_g_s,water_load_source,lost_before) \
        VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        c"prepare durable thermal context"),
    ThermalOwnerCheck => (
        c"SELECT 1 FROM main.shots WHERE id=?",
        c"prepare durable thermal shot owner lookup"),
    ThermalOrphanDelete => (
        c"DELETE FROM main.shot_thermal_samples WHERE shot_id=? AND NOT EXISTS(\
        SELECT 1 FROM main.shots WHERE id=?)",
        c"prepare provisional thermal context deletion"),
    ThermalOrphanCheck => (
        c"SELECT 1 FROM main.shot_thermal_samples WHERE shot_id=? LIMIT 1",
        c"prepare provisional thermal context lookup"),
    ScaleInsert => (
        c"INSERT INTO temp.coffee_pending_scale_events(shot_id,event_sequence,\
        received_monotonic_us,kind,reason,address_type,address,\
        connection_generation,scale_sequence,weight_cg,filtered_weight_cg,\
        reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,\
        smoothing,raw_byte_18,count,request_id,detail_status,quality_flags,\
        loss_first_monotonic_us,loss_last_monotonic_us) \
        VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        c"prepare staged scale event"),
    PressureInsert => (
        c"INSERT INTO temp.coffee_pending_pressure_events(shot_id,event_sequence,\
        received_monotonic_us,kind,reason,sensor_generation,sensor_sequence,\
        adc_code,sensor_voltage_uv,raw_pressure_millibar,\
        filtered_pressure_millibar,pressure_valid,calibration_version,\
        quality_flags,count,loss_first_monotonic_us,loss_last_monotonic_us,\
        i2c_operation,i2c_error_code) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        c"prepare staged pressure event"),
    ShotInsert => (
        c"INSERT INTO main.shots(id,recipe_id,recipe_revision,runtime_id,\
        firmware_revision,profile_revision,start_monotonic_us,start_utc_us,\
        metric_definition_revision,requested_monotonic_us,admission_monotonic_us,\
        end_monotonic_us,status,quality_flags,last_sequence,sequence_contiguous,\
        scale_quality_flags,scale_policy_revision,scale_baseline_weight_cg,\
        scale_baseline_start_us,scale_baseline_end_us,cup_onset_us,scale_tail_end_us,\
        last_weight_delta_cg,final_yield_cg,cup_duration_us,scale_tail_reason,\
        bloom_start_us,bloom_end_us,normal_brew_start_us,preinfusion_failure_reason,\
        preinfusion_stop_request_failed,stop_reason,stage_trace) \
        VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        c"prepare completed shot summary"),
    SamplesCopy => (
        c"INSERT INTO main.shot_samples(shot_id,sample_index,interval_start_us,\
        interval_end_us,cycle_count,temperature_mean_c,temperature_observations,\
        temperature_display_offset_c,heat_percent,heater_observations,quality_flags,\
        pump_strength_percent) SELECT shot_id,sample_index,interval_start_us,\
        interval_end_us,cycle_count,temperature_mean_c,temperature_observations,\
        temperature_display_offset_c,heat_percent,heater_observations,quality_flags,\
        pump_strength_percent FROM temp.coffee_pending_samples \
        WHERE shot_id=? ORDER BY sample_index",
        c"prepare durable machine interval copy"),
    ThermalSamplesCopy => (
        c"INSERT INTO main.shot_thermal_samples SELECT * \
        FROM temp.coffee_pending_thermal_samples WHERE shot_id=? \
        ORDER BY trace_index",
        c"prepare durable thermal context copy"),
    LateSamplesCopy => (
        c"INSERT INTO temp.coffee_pending_samples \
        SELECT *,0 FROM main.shot_samples WHERE shot_id=? ORDER BY sample_index",
        c"prepare late pressure interval lookup"),
    // Only eligible readings join an interval. Ungrouped events keep their
    // sequence. MAX selects the latest reading for the bare metadata.
    PressureAggregate => (
        c"INSERT INTO main.shot_pressure_events(shot_id,event_sequence,\
        received_monotonic_us,kind,reason,sensor_generation,sensor_sequence,\
        adc_code,sensor_voltage_uv,raw_pressure_millibar,\
        filtered_pressure_millibar,pressure_valid,calibration_version,\
        quality_flags,count,loss_first_monotonic_us,loss_last_monotonic_us,\
        i2c_operation,i2c_error_code) \
        SELECT p.shot_id,p.event_sequence,MAX(p.received_monotonic_us),\
        p.kind,p.reason,p.sensor_generation,p.sensor_sequence,p.adc_code,\
        p.sensor_voltage_uv,ROUND(AVG(p.raw_pressure_millibar)),\
        ROUND(AVG(p.filtered_pressure_millibar)),p.pressure_valid,\
        p.calibration_version,p.quality_flags,p.count,\
        p.loss_first_monotonic_us,p.loss_last_monotonic_us,\
        p.i2c_operation,p.i2c_error_code \
        FROM temp.coffee_pending_pressure_events p \
        LEFT JOIN temp.coffee_pending_samples m ON m.shot_id=p.shot_id \
        AND p.kind=1 AND p.pressure_valid=1 AND p.quality_flags=0 \
        AND p.received_monotonic_us<=m.interval_end_us \
        AND (p.received_monotonic_us>m.interval_start_us OR \
        (m.sample_index=0 AND p.received_monotonic_us=m.interval_start_us)) \
        WHERE p.shot_id=?1 GROUP BY p.shot_id,m.sample_index,\
        CASE WHEN m.sample_index IS NULL THEN p.event_sequence END",
        c"prepare pressure history aggregation"),
    ScaleAggregate => (
        c"INSERT INTO main.shot_scale_events(shot_id,event_sequence,\
        received_monotonic_us,kind,reason,address_type,address,\
        connection_generation,scale_sequence,weight_cg,filtered_weight_cg,\
        reported_flow_cg_s,scale_timer_ms,display_unit_code,battery_percent,\
        smoothing,raw_byte_18,count,request_id,detail_status,quality_flags,\
        loss_first_monotonic_us,loss_last_monotonic_us) \
        SELECT p.shot_id,p.event_sequence,MAX(p.received_monotonic_us),\
        p.kind,p.reason,p.address_type,p.address,p.connection_generation,\
        p.scale_sequence,ROUND(AVG(p.weight_cg)),\
        ROUND(AVG(p.filtered_weight_cg)),ROUND(AVG(p.reported_flow_cg_s)),\
        p.scale_timer_ms,p.display_unit_code,p.battery_percent,p.smoothing,\
        p.raw_byte_18,p.count,p.request_id,p.detail_status,p.quality_flags,\
        p.loss_first_monotonic_us,p.loss_last_monotonic_us \
        FROM temp.coffee_pending_scale_events p \
        LEFT JOIN temp.coffee_pending_samples m ON m.shot_id=p.shot_id \
        AND p.kind=1 AND p.quality_flags=0 \
        AND p.received_monotonic_us<=m.interval_end_us \
        AND (p.received_monotonic_us>m.interval_start_us OR \
        (m.sample_index=0 AND p.received_monotonic_us=m.interval_start_us)) \
        LEFT JOIN main.shots s ON s.id=p.shot_id \
        AND p.kind=1 AND p.quality_flags=0 \
        AND s.end_monotonic_us IS NOT NULL \
        AND s.scale_tail_reason BETWEEN 3 AND 8 \
        AND s.scale_tail_end_us IS NOT NULL \
        AND p.received_monotonic_us>s.end_monotonic_us \
        AND p.received_monotonic_us<=s.scale_tail_end_us \
        AND ?2>0 \
        WHERE p.shot_id=?1 GROUP BY p.shot_id,m.sample_index,\
        CASE WHEN m.sample_index IS NULL AND s.id IS NOT NULL \
        THEN (p.received_monotonic_us-s.end_monotonic_us-1)/?2 END,\
        CASE WHEN m.sample_index IS NULL AND s.id IS NULL \
        THEN p.event_sequence END",
        c"prepare scale history aggregation"),
    TailCadence => (
        c"SELECT interval_end_us-interval_start_us \
        FROM temp.coffee_pending_samples WHERE shot_id=?1 \
        AND cycle_count=5 AND interval_end_us>interval_start_us \
        ORDER BY sample_index DESC LIMIT 1",
        c"prepare scale tail cadence"),
    ClearThermal => (
        c"DELETE FROM temp.coffee_pending_thermal_samples WHERE shot_id=?",
        c"prepare TEMP shot cleanup"),
    ClearPressure => (
        c"DELETE FROM temp.coffee_pending_pressure_events WHERE shot_id=?",
        c"prepare TEMP shot cleanup"),
    ClearScale => (
        c"DELETE FROM temp.coffee_pending_scale_events WHERE shot_id=?",
        c"prepare TEMP shot cleanup"),
    ClearSamples => (
        c"DELETE FROM temp.coffee_pending_samples WHERE shot_id=?",
        c"prepare TEMP shot cleanup"),
    ClearHeat => (
        c"DELETE FROM temp.coffee_pending_heat WHERE shot_id=?",
        c"prepare TEMP shot cleanup"),
    DurableSequence => (
        c"SELECT last_sequence,status,sequence_contiguous,start_monotonic_us,\
        end_monotonic_us,scale_tail_reason,scale_tail_end_us FROM main.shots WHERE id=?",
        c"prepare durable shot sequence"),
    DurablePressureSequenceUpdate => (
        c"UPDATE main.shots SET last_sequence=?,sequence_contiguous=? WHERE id=?",
        c"prepare durable pressure sequence update"),
    HeatInsert => (
        c"INSERT INTO temp.coffee_pending_heat VALUES(?,?,?,?,?)",
        c"prepare staged heat correction"),
    HeatRead => (
        c"SELECT event_sequence,at_us,quality_flags,invalidate_all \
        FROM temp.coffee_pending_heat WHERE shot_id=?",
        c"prepare staged heat correction lookup"),
    HeatInvalidate => (
        c"UPDATE temp.coffee_pending_samples SET heat_percent=NULL,\
        quality_flags=quality_flags|?3 WHERE shot_id=?1 AND event_sequence<?2 \
        AND (?4 OR ((interval_start_us<?5 OR (sample_index=0 AND interval_start_us=?5)) \
        AND interval_end_us>=?5))",
        c"prepare shot heat correction"),
    Recipe => (
        c"SELECT 1 FROM recipes r JOIN recipe_revisions rr ON rr.recipe_id=r.id \
        WHERE r.id=? AND rr.revision=?", c"read recipe revision"),
}

pub(super) const COUNT: usize = QUERIES.len();

impl Store {
    pub(super) fn prepare_stage(&mut self) -> i32 {
        for &(query, sql, operation) in QUERIES {
            let code = self.prepare_cached(query, sql);
            if code != 0 {
                return self.failed(operation, code);
            }
        }
        0
    }
}
