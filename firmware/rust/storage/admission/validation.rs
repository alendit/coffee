//! Validation on entry to the storage task, before values reach SQLite.
use super::*;

pub(super) fn start(s: &Start) -> bool {
    fn text(value: &[u8], id: bool) -> bool {
        for (index, &b) in value.iter().enumerate() {
            if b == 0 {
                return index != 0;
            }
            if b < 0x20
                || b == 0x7f
                || (id && !matches!(b, b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_'))
            {
                return false;
            }
        }
        false
    }
    text(&s.id, true)
        && text(&s.recipe_id, true)
        && s.recipe_revision != 0
        && text(&s.runtime_id, false)
        && text(&s.firmware_revision, false)
        && text(&s.profile_revision, false)
        && s.preinfusion_enabled <= 1
        && s.requested_monotonic_us <= s.start_monotonic_us
        && s.admission_monotonic_us <= s.start_monotonic_us
        && s.start_monotonic_us <= MAX_TIME
}

pub(super) fn preinfusion(e: &ShotEvent, p: &Preinfusion) -> bool {
    if p.has_bloom_start_us > 1
        || p.has_bloom_end_us > 1
        || p.has_normal_brew_start_us > 1
        || p.stop_request_failed > 1
        || p.failure_reason > PREINFUSION_FAILURE_CONTROL_CONFLICT
    {
        return false;
    }
    if e.start.preinfusion_enabled == 0 {
        return p.has_bloom_start_us == 0
            && p.has_bloom_end_us == 0
            && p.has_normal_brew_start_us == 0
            && p.failure_reason == 0
            && p.stop_request_failed == 0;
    }
    (p.has_bloom_start_us == 0
        || (e.start.start_monotonic_us..=e.event_at_us).contains(&p.bloom_start_us))
        && (p.has_bloom_end_us == 0
            || p.has_bloom_start_us != 0
                && (p.bloom_start_us..=e.event_at_us).contains(&p.bloom_end_us))
        && (p.has_normal_brew_start_us == 0
            || p.has_bloom_end_us != 0
                && (p.bloom_end_us..=e.event_at_us).contains(&p.normal_brew_start_us))
        && (p.stop_request_failed == 0 || p.failure_reason != 0)
}

pub(super) fn pressure(e: &ShotEvent) -> bool {
    let p = &e.pressure;
    if p.received_us != e.event_at_us
        || !(1..=MAX_TIME).contains(&p.received_us)
        || (p.loss_first_us == 0) != (p.loss_last_us == 0)
        || p.loss_last_us < p.loss_first_us
        || (p.i2c_operation == 0) != (p.i2c_error_code == 0)
        || p.i2c_operation > PRESSURE_I2C_READ
        || (p.i2c_operation != 0 && p.reason != PRESSURE_REASON_I2C_ERROR)
    {
        return false;
    }
    match p.kind {
        PRESSURE_EVENT_SAMPLE => {
            p.reason == PRESSURE_REASON_NONE
                && p.has_sample != 0
                && p.sequence != 0
                && p.calibration_version != 0
                && (p.pressure_valid != 0) == (p.has_filtered_pressure != 0)
        }
        PRESSURE_EVENT_QUALITY => {
            p.reason != PRESSURE_REASON_NONE
                && p.reason <= PRESSURE_REASON_RECORDER_OVERFLOW
                && p.count != 0
                && p.has_sample == 0
                && p.pressure_valid == 0
                && p.has_filtered_pressure == 0
        }
        _ => false,
    }
}

pub(super) fn scale(e: &ShotEvent, s: &ScaleEvent) -> bool {
    if s.received_us != e.event_at_us
        || s.received_us == 0
        || s.address_type > 1
        || (s.loss_first_us == 0) != (s.loss_last_us == 0)
        || s.loss_last_us < s.loss_first_us
        || (s.loss_first_us != 0
            && !matches!(
                s.reason,
                SCALE_REASON_HANDOFF_LOSS | SCALE_REASON_CALLBACK_LOSS | SCALE_REASON_INGRESS_LOSS
            ))
    {
        return false;
    }
    match s.kind {
        SCALE_SAMPLE => {
            s.reason == 0
                && s.quality_flags == 0
                && s.count == 0
                && s.request_id == 0
                && s.battery_percent <= 100
                && s.loss_first_us == 0
        }
        SCALE_QUALITY => {
            s.reason != 0
                && s.reason <= SCALE_REASON_GAP
                && s.count != 0
                && (s.quality_flags != 0
                    || matches!(
                        s.reason,
                        SCALE_REASON_STREAM_READY | SCALE_REASON_TARE_REQUEST
                    ))
        }
        _ => false,
    }
}

pub(super) fn sample(e: &ShotEvent) -> bool {
    (1..=5).contains(&e.cycle_count)
        && e.temperature_observations <= e.cycle_count
        && e.interval_start_us <= e.interval_end_us
        && e.interval_end_us <= MAX_TIME
        && (e.temperature_valid == 0
            || (e.temperature_mean_c.is_finite() && e.display_offset_mean_c.is_finite()))
        && (e.heat_valid == 0 || (0.0..=100.0).contains(&e.heater_percent))
}

pub(super) fn thermal(e: &ShotEvent, s: &ThermalSample) -> bool {
    if !start(&e.start)
        || e.sequence > MAX_TIME
        || !(1..=MAX_TIME).contains(&e.event_at_us)
        || !(THERMAL_PRE_CONTEXT..=THERMAL_CLOSE).contains(&s.phase)
        || s.close_reason > THERMAL_CLOSE_OWNER_REVOKED
        || (s.phase == THERMAL_CLOSE) != (s.close_reason != THERMAL_CLOSE_NONE)
        || s.sensor_temperature_valid > 1
        || s.display_offset_valid > 1
        || s.heater_request_valid > 1
        || s.heater_actual_valid > 1
        || s.reported_output_flow_valid > 1
        || s.pump_inlet_estimate_valid > 1
        || s.water_load_valid > 1
        || s.pump_on > 1
        || s.valve_on > 1
        || !(0..=1000).contains(&s.heater_request_permille)
        || !(0..=1000).contains(&s.heater_actual_permille)
        || s.heater_owner_id > i32::MAX as u32
        || s.path_owner_id > i32::MAX as u32
    {
        return false;
    }
    let valid_flow = |valid, source, expected, time| {
        if valid == 0 {
            source == FLOW_SOURCE_NONE
        } else {
            source == expected && (1..=e.event_at_us).contains(&time)
        }
    };
    if !valid_flow(
        s.reported_output_flow_valid,
        s.reported_output_flow_source,
        FLOW_SOURCE_SCALE_REPORTED,
        s.reported_output_flow_at_us,
    ) || !valid_flow(
        s.pump_inlet_estimate_valid,
        s.pump_inlet_estimate_source,
        FLOW_SOURCE_PUMP_MODEL,
        s.pump_inlet_estimate_at_us,
    ) {
        return false;
    }
    let active = s.pump_on != 0 && s.valve_on != 0;
    let valid_load = match s.water_load_source {
        WATER_LOAD_NONE => s.water_load_milli_g_s == 0 && (s.water_load_valid == 0 || !active),
        WATER_LOAD_INITIAL => s.water_load_valid != 0 && active && s.water_load_milli_g_s == 1300,
        WATER_LOAD_REPORTED_OUTPUT => {
            s.water_load_valid != 0
                && active
                && s.reported_output_flow_valid != 0
                && s.reported_output_flow_cg_s >= 0
        }
        _ => false,
    };
    valid_load
        && match s.phase {
            THERMAL_PRE_CONTEXT | THERMAL_LOADING => e.event_at_us < e.start.start_monotonic_us,
            THERMAL_EXTRACTION => e.event_at_us >= e.start.start_monotonic_us,
            _ => true,
        }
}
