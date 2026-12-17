//! Public event rows and the more compact recording columns. Keep one
//! order for fields shared by both views.
#![forbid(unsafe_code)]
use super::{Value, Writer};
use crate::snapshots::{PressureRecord, ScaleRecord, ShotSample, ThermalRecord};

struct Address<'a>(&'a [u8; 6]);
impl Value for Address<'_> {
    fn write(self, w: &mut Writer) {
        w.byte(b'"');
        for (i, &byte) in self.0.iter().rev().enumerate() {
            if i != 0 {
                w.byte(b':');
            }
            w.hex(byte);
        }
        w.byte(b'"');
    }
}

fn scale_reason(reason: u8) -> &'static str {
    const REASONS: [&str; 18] = [
        "unknown",
        "malformed",
        "stale_generation",
        "handoff_loss",
        "callback_loss",
        "disconnect",
        "host_failure",
        "device_selection",
        "tare_request",
        "tare_transport_complete",
        "tare_verified",
        "tare_unknown",
        "ingress_loss",
        "generation_change",
        "stream_ready",
        "tare_submitted",
        "discontinuity",
        "gap",
    ];
    REASONS.get(reason as usize).copied().unwrap_or("unknown")
}

fn pressure_reason(reason: u8) -> &'static str {
    const REASONS: [&str; 7] = [
        "unknown",
        "i2c_error",
        "conversion_timeout",
        "bus_suspended",
        "bus_resumed",
        "ingress_loss",
        "recorder_overflow",
    ];
    REASONS.get(reason as usize).copied().unwrap_or("unknown")
}

impl Writer<'_> {
    pub(super) fn sample(&mut self, s: &ShotSample, columns: bool) {
        self.begin(columns);
        self.field("sample_index", s.index);
        self.field("interval_start_us", s.start_us);
        self.field("interval_end_us", s.end_us);
        self.field("cycle_count", s.cycle_count);
        self.field(
            "temperature_mean_c",
            (s.temperature_valid != 0).then_some(s.temperature_mean_c),
        );
        self.field(
            "display_offset_c",
            (s.display_offset_valid != 0).then_some(s.display_offset_c),
        );
        self.field("temperature_observations", s.temperature_observations);
        self.field(
            "heat_percent",
            (s.heat_valid != 0).then_some(s.heater_percent),
        );
        self.field("heater_observations", s.heater_observations);
        self.field(
            "pump_strength_percent",
            (s.pump_strength_percent_valid != 0 && s.pump_strength_percent <= 100)
                .then_some(s.pump_strength_percent),
        );
        self.field("quality_flags", s.quality_flags);
        self.end();
    }

    fn column(&mut self, value: impl Value) {
        self.field("", value);
    }

    pub(super) fn thermal(&mut self, r: &ThermalRecord) {
        let s = &r.sample;
        self.begin(true);
        self.column(r.trace_index);
        self.column(r.at_us);
        self.column(s.phase);
        self.column(s.close_reason);
        self.column(s.lost_before);
        self.column((s.sensor_temperature_valid != 0).then_some(s.sensor_temperature_milli_c));
        self.column((s.display_offset_valid != 0).then_some(s.display_offset_milli_c));
        self.column((s.heater_request_valid != 0).then_some(s.heater_request_permille));
        self.column((s.heater_actual_valid != 0).then_some(s.heater_actual_permille));
        self.column(s.heater_owner_id);
        self.column(s.pump_on);
        self.column(s.valve_on);
        self.column(s.path_owner_id);
        let flow = s.reported_output_flow_valid != 0;
        self.column(flow.then_some(s.reported_output_flow_cg_s));
        self.column(flow.then_some(s.reported_output_flow_at_us));
        self.column(s.reported_output_flow_source);
        let inlet = s.pump_inlet_estimate_valid != 0;
        self.column(inlet.then_some(s.pump_inlet_estimate_milli_g_s));
        self.column(inlet.then_some(s.pump_inlet_estimate_at_us));
        self.column(s.pump_inlet_estimate_source);
        self.column((s.water_load_valid != 0).then_some(s.water_load_milli_g_s));
        self.column(s.water_load_source);
        self.end();
    }

    fn event(&mut self, sequence: u64, sample: bool, columns: bool) {
        let kind = if sample { "sample" } else { "quality" };
        self.begin(columns);
        if columns {
            self.column(kind);
            self.column(sequence);
        } else {
            self.field("event_sequence", sequence);
            self.field("kind", kind);
        }
    }

    fn losses(&mut self, first: u64, last: u64) {
        self.field("loss_first_received_us", (first != 0).then_some(first));
        self.field("loss_last_received_us", (last != 0).then_some(last));
    }

    pub(super) fn scale(&mut self, r: &ScaleRecord, columns: bool) {
        let e = &r.event;
        let sample = e.kind == 1;
        self.event(r.event_sequence, sample, columns);
        self.field("received_us", e.received_us);
        self.field("connection_generation", e.generation);
        self.field("scale_sequence", e.scale_sequence);
        self.field("address_type", e.address_type);
        self.field("address", Address(&e.address));
        self.field("quality_flags", e.quality_flags);
        self.losses(e.loss_first_us, e.loss_last_us);
        if sample {
            self.field("weight_cg", e.weight_cg);
            self.field("filtered_weight_cg", e.filtered_weight_cg);
            self.field("reported_flow_cg_s", e.reported_flow_cg_s);
            self.field("scale_timer_ms", e.scale_timer_ms);
            self.field("display_unit_code", e.display_unit_code);
            self.field("battery_percent", e.battery_percent);
            self.field("smoothing", e.smoothing);
            self.field("raw_byte_18", e.raw_byte_18);
        } else {
            self.field("reason", scale_reason(e.reason));
            self.field("count", e.count);
            self.field("request_id", e.request_id);
            self.field("detail_status", e.detail_status);
        }
        self.end();
    }

    fn i2c(&mut self, operation: u8, code: i32) {
        let name = match operation {
            1 => Some("start_conversion"),
            2 => Some("read_conversion"),
            _ => None,
        };
        self.field("i2c_operation", name);
        self.field("i2c_error_code", name.map(|_| code));
    }

    pub(super) fn pressure(&mut self, r: &PressureRecord, columns: bool) {
        let e = &r.event;
        let sample = e.kind == 1;
        self.event(r.event_sequence, sample, columns);
        self.field("received_us", e.received_us);
        self.field("generation", e.generation);
        self.field("sequence", e.sequence);
        self.field("quality_flags", e.quality_flags);
        if !columns || sample {
            if !columns {
                self.field("has_sample", e.has_sample != 0);
            }
            let valid = columns || e.has_sample != 0;
            self.field("pressure_valid", e.pressure_valid != 0);
            self.field("adc_code", valid.then_some(e.adc_code));
            self.field("sensor_voltage_uv", valid.then_some(e.sensor_voltage_uv));
            self.field(
                "raw_pressure_millibar",
                valid.then_some(e.raw_pressure_millibar),
            );
            self.field(
                "filtered_pressure_millibar",
                (e.has_filtered_pressure != 0).then_some(e.filtered_pressure_millibar),
            );
        }
        if columns {
            if !sample {
                self.column(pressure_reason(e.reason));
                self.column(e.count);
                self.losses(e.loss_first_us, e.loss_last_us);
            }
            self.column(e.calibration_version);
            if sample {
                self.column(e.has_filtered_pressure != 0);
            } else {
                self.i2c(e.i2c_operation, e.i2c_error_code);
            }
        } else {
            self.field("has_filtered_pressure", e.has_filtered_pressure != 0);
            self.field("calibration_version", e.calibration_version);
            let reason = match e.reason {
                0 if e.quality_flags & 1 != 0 => Some("out_of_range"),
                0 => None,
                code => Some(pressure_reason(code)),
            };
            self.field("reason", reason);
            if e.kind == 2 {
                self.i2c(e.i2c_operation, e.i2c_error_code);
            }
            self.field("count", e.count);
            self.losses(e.loss_first_us, e.loss_last_us);
        }
        self.end();
    }
}
