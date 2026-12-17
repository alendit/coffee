//! Independent, bounded reads of the stored streams. An absent value
//! stays distinguishable from a measured zero, also in pre-v2 history.
use super::*;
use crate::recorder::constants::{
    PRESSURE_EVENT_SAMPLE, PRESSURE_REASON_I2C_ERROR, SCALE_SAMPLE, SCALE_TAIL_OPEN,
};
use core::mem::MaybeUninit;

pub(in crate::storage) struct Window<'a> {
    pub(in crate::storage) id: &'a [u8],
    pub(in crate::storage) offset: u32,
    pub(in crate::storage) limit: u16,
}

impl Store {
    fn check_owner(&mut self, w: &Window<'_>, label: &CStr) -> Result {
        if w.offset > 100_000
            || w.limit == 0
            || usize::from(w.limit) > SamplePage::EMPTY.samples.len()
        {
            return Err(RANGE);
        }
        self.statement(c"SELECT 1 FROM shots WHERE id=?", label, label, |q| {
            q.text(1, w.id);
            q.one()
        })
        .map_err(|code| self.shot_error(code))
    }
    pub(in crate::storage) fn samples<'a>(
        &mut self,
        w: Window<'_>,
        output: impl FnOnce() -> &'a mut SamplePage,
    ) -> Result {
        self.check_owner(&w, c"check shot sample owner")?;
        let page = output();
        (page.count, page.eof) = self.statement(
            SAMPLES,
            c"prepare shot sample page",
            c"read shot sample page",
            |q| {
                q.page_key(&w);
                q.rows(&mut page.samples, w.limit, |q, s| {
                    s.index = q.column(0) as u16;
                    s.cycle_count = q.column(1) as u8;
                    s.temperature_observations = q.column(2) as u8;
                    s.heater_observations = q.column(3) as u8;
                    s.temperature_valid = q.present(4).into();
                    s.display_offset_valid = q.present(5).into();
                    s.heat_valid = q.present(6).into();
                    s.temperature_mean_c = q.number(4) as f32;
                    s.display_offset_c = q.number(5) as f32;
                    s.heater_percent = q.number(6) as f32;
                    s.quality_flags = q.column(7) as u32;
                    s.start_us = q.column(8) as u64;
                    s.end_us = q.column(9) as u64;
                    s.pump_strength_percent_valid = q.present(10).into();
                    s.pump_strength_percent = q.column(10) as u8;
                    Ok(())
                })
            },
        )?;
        page.next_offset = w.offset + u32::from(page.count);
        Ok(())
    }

    pub(in crate::storage) fn thermal_page(
        &mut self,
        w: Window<'_>,
        first: u32,
        history: bool,
        out: &mut [MaybeUninit<ThermalRecord>],
    ) -> Result<(u16, u8)> {
        self.check_owner(&w, c"check shot sample owner")?;
        self.statement(
            THERMAL,
            c"prepare shot thermal context page",
            c"read shot thermal context page",
            |q| {
                q.text(1, w.id);
                q.int(2, first.into());
                q.int(3, i64::from(w.limit) + 1);
                q.int(4, w.offset.into());
                // Only history limits context to loading and drip tail.
                // The temperature fit consumes the entire trace.
                q.int(5, if history { SCALE_TAIL_OPEN.into() } else { 0 });
                q.rows(out, w.limit, |q, dest| {
                    let r = dest.write(ThermalRecord::EMPTY);
                    r.trace_index = q.column(0) as u32;
                    r.at_us = q.column(1) as u64;
                    let s = &mut r.sample;
                    s.phase = q.column(2) as u8;
                    s.close_reason = q.column(3) as u8;
                    s.sensor_temperature_valid = q.present(4).into();
                    s.sensor_temperature_milli_c = q.column(4) as i32;
                    s.display_offset_valid = q.present(5).into();
                    s.display_offset_milli_c = q.column(5) as i32;
                    s.heater_request_valid = q.present(6).into();
                    s.heater_request_permille = q.column(6) as i32;
                    s.heater_actual_valid = q.present(7).into();
                    s.heater_actual_permille = q.column(7) as i32;
                    s.heater_owner_id = q.column(8) as u32;
                    s.pump_on = q.column(9) as u8;
                    s.valve_on = q.column(10) as u8;
                    s.path_owner_id = q.column(11) as u32;
                    s.reported_output_flow_at_us = q.column(12) as u64;
                    s.reported_output_flow_valid = q.present(13).into();
                    s.reported_output_flow_cg_s = q.column(13) as i32;
                    s.reported_output_flow_source = q.column(14) as u8;
                    s.pump_inlet_estimate_at_us = q.column(15) as u64;
                    s.pump_inlet_estimate_valid = q.present(16).into();
                    s.pump_inlet_estimate_milli_g_s = q.column(16) as i32;
                    s.pump_inlet_estimate_source = q.column(17) as u8;
                    s.water_load_valid = q.present(18).into();
                    s.water_load_milli_g_s = q.column(18) as i32;
                    s.water_load_source = q.column(19) as u8;
                    s.lost_before = q.column(20) as u32;
                    Ok(())
                })
            },
        )
    }

    pub(in crate::storage) fn scale_page<'a>(
        &mut self,
        w: Window<'_>,
        output: impl FnOnce() -> &'a mut ScalePage,
    ) -> Result {
        let page = output();
        self.check_owner(&w, c"check scale event owner")?;
        (page.count, page.eof) = self.statement(
            SCALE,
            c"prepare shot scale event page",
            c"read shot scale event page",
            |q| {
                q.page_key(&w);
                q.rows(&mut page.events, w.limit, |q, r| {
                    r.event_sequence = q.column(0) as u64;
                    let e = &mut r.event;
                    e.received_us = q.column(1) as u64;
                    e.kind = q.column(2) as u8;
                    e.reason = q.column(3) as u8;
                    e.address_type = q.column(4) as u8;
                    e.address = q.bytes(5).try_into().map_err(|_| CORRUPT)?;
                    e.generation = q.column(6) as u32;
                    e.scale_sequence = q.column(7) as u32;
                    if e.kind == SCALE_SAMPLE {
                        e.weight_cg = q.column(8) as i32;
                        e.filtered_weight_cg = q.column(9) as i32;
                        e.reported_flow_cg_s = q.column(10) as i32;
                        e.scale_timer_ms = q.column(11) as u32;
                        e.display_unit_code = q.column(12) as u8;
                        e.battery_percent = q.column(13) as u8;
                        e.smoothing = q.column(14) as u8;
                        e.raw_byte_18 = q.column(15) as u8;
                    }
                    e.count = q.column(16) as u32;
                    e.request_id = q.column(17) as u32;
                    e.detail_status = q.column(18) as i32;
                    e.quality_flags = q.column(19) as u32;
                    e.loss_first_us = q.column(20) as u64;
                    e.loss_last_us = q.column(21) as u64;
                    Ok(())
                })
            },
        )?;
        page.next_offset = w.offset + u32::from(page.count);
        Ok(())
    }

    pub(in crate::storage) fn pressure_page<'a>(
        &mut self,
        w: Window<'_>,
        output: impl FnOnce() -> &'a mut PressurePage,
    ) -> Result {
        let page = output();
        self.check_owner(&w, c"check pressure event owner")?;
        (page.count, page.eof) = self.statement(
            PRESSURE,
            c"prepare shot pressure event page",
            c"read shot pressure event page",
            |q| {
                q.page_key(&w);
                q.rows(&mut page.events, w.limit, |q, r| {
                    r.event_sequence = q.column(0) as u64;
                    let e = &mut r.event;
                    e.received_us = q.column(1) as u64;
                    e.kind = q.column(2) as u8;
                    e.reason = q.column(3) as u8;
                    e.generation = q.column(4) as u32;
                    e.sequence = q.column(5) as u32;
                    if e.kind == PRESSURE_EVENT_SAMPLE {
                        e.has_sample = 1;
                        e.adc_code = q.column(6) as i16;
                        e.sensor_voltage_uv = q.column(7) as i32;
                        e.raw_pressure_millibar = q.column(8) as i32;
                        e.has_filtered_pressure = q.present(9).into();
                        e.filtered_pressure_millibar = q.column(9) as i32;
                        e.pressure_valid = q.column(10) as u8;
                    } else if e.reason == PRESSURE_REASON_I2C_ERROR {
                        e.i2c_operation = q.column(16) as u8;
                        e.i2c_error_code = q.column(17) as i32;
                    }
                    e.calibration_version = q.column(11) as u16;
                    e.quality_flags = q.column(12) as u32;
                    e.count = q.column(13) as u32;
                    e.loss_first_us = q.column(14) as u64;
                    e.loss_last_us = q.column(15) as u64;
                    Ok(())
                })
            },
        )?;
        page.next_offset = w.offset + u32::from(page.count);
        Ok(())
    }
}
impl Cursor<'_> {
    fn page_key(&mut self, w: &Window<'_>) {
        self.text(1, w.id);
        self.int(2, i64::from(w.limit) + 1);
        self.int(3, w.offset.into());
    }
}

const SAMPLES: &CStr = c"SELECT sample_index,cycle_count,temperature_observations,\
    heater_observations,temperature_mean_c,temperature_display_offset_c,\
    heat_percent,quality_flags,\
    interval_start_us,interval_end_us,pump_strength_percent \
    FROM shot_samples WHERE shot_id=? \
    ORDER BY sample_index LIMIT ? OFFSET ?";
const THERMAL: &CStr = c"SELECT trace_index,at_us,phase,close_reason,\
    sensor_temperature_milli_c,display_offset_milli_c,\
    heater_request_permille,heater_actual_permille,heater_owner_id,\
    pump_on,valve_on,path_owner_id,reported_output_flow_at_us,\
    reported_output_flow_cg_s,reported_output_flow_source,\
    pump_inlet_estimate_at_us,pump_inlet_estimate_milli_g_s,\
    pump_inlet_estimate_source,water_load_milli_g_s,\
    water_load_source,lost_before FROM shot_thermal_samples \
    JOIN shots s ON s.id=shot_id WHERE shot_id=?1 AND trace_index>=?2 \
    AND (?5=0 OR (at_us >= NULLIF(s.requested_monotonic_us,0) \
    AND at_us < s.start_monotonic_us) OR (at_us >= s.end_monotonic_us \
    AND (at_us <= s.scale_tail_end_us OR s.scale_tail_reason=?5))) \
    ORDER BY trace_index LIMIT ?3 OFFSET ?4";
const SCALE: &CStr = c"SELECT event_sequence,received_monotonic_us,kind,reason,address_type,\
    address,connection_generation,scale_sequence,weight_cg,\
    filtered_weight_cg,reported_flow_cg_s,scale_timer_ms,\
    display_unit_code,battery_percent,smoothing,raw_byte_18,count,\
    request_id,detail_status,quality_flags,loss_first_monotonic_us,\
    loss_last_monotonic_us FROM shot_scale_events \
    WHERE shot_id=? ORDER BY received_monotonic_us,event_sequence \
    LIMIT ? OFFSET ?";
const PRESSURE: &CStr = c"SELECT event_sequence,received_monotonic_us,kind,reason,\
    sensor_generation,sensor_sequence,adc_code,sensor_voltage_uv,\
    raw_pressure_millibar,filtered_pressure_millibar,pressure_valid,\
    calibration_version,quality_flags,count,loss_first_monotonic_us,\
    loss_last_monotonic_us,i2c_operation,i2c_error_code FROM shot_pressure_events \
    WHERE shot_id=? ORDER BY received_monotonic_us,event_sequence \
    LIMIT ? OFFSET ?";
