//! Assemble detached observations before entering the publication lock.
//! Read-time freshness changes only the client's copy.
#![forbid(unsafe_code)]
use super::{Cycle, MachineSnapshot, MeterView, Signals};
use crate::{snapshots::TELEMETRY_FRESH_MS, temperature};

impl MachineSnapshot {
    pub(crate) fn unavailable(&mut self) {
        self.temperature_c = f32::NAN;
        self.sensor_temperature_c = f32::NAN;
        self.steam_mode = 0;
        self.steam_mode_known = 1;
        self.steam_mode_source = crate::meter::DEFAULT_SOURCE;
        self.effective_target_temperature_c = self.target_temperature_c;
        self.display_offset_c = temperature::offset(true, false);
    }

    pub(super) fn publish(&mut self, c: &Cycle, s: &mut Signals, m: &MeterView, now: u64) {
        self.sensor_temperature_c = c.sensor_c;
        self.steam_mode_known = (m.steam_mode_known != 0).into();
        self.steam_mode_on_us = m.steam_mode_on_us;
        self.steam_mode_source = m.steam_mode_source;
        self.cleaning_flush_count = c.cleaning.flushes_completed;
        self.cleaning_flush_count_uncertain = c.cleaning.flush_count_uncertain;
        self.sample_age_ms = if c.last_frame_us == 0 {
            u32::MAX
        } else {
            (now.wrapping_sub(c.last_frame_us) / 1000) as u32
        };
        self.sample_rx_us = c.last_frame_us;
        self.lcc_bytes = c.lcc_bytes;
        self.gicar_bytes = c.gicar_bytes;
        self.sequence = c.sequence;
        self.heater_percent = m.heater_percent;
        self.heater_samples = m.heater_count;
        self.graph_count = m.graph_count.min(m.graph.len() as u8);
        self.graph_epoch = m.graph_epoch;
        self.graph_sequence = m.graph_sequence;
        self.graph_head_us = m.graph_at_us;
        let n = usize::from(self.graph_count);
        for i in 0..n {
            self.graph_tenths[i] = m.graph[i];
            self.heater_graph_percent[i] = m.heater_graph[i];
            self.graph_timestamps_us[i] = m.graph_timestamps_us[i];
        }
        let fresh = self.sample_age_ms <= TELEMETRY_FRESH_MS;
        self.timer_state = c.timer(
            now,
            c.powered != 0 && fresh,
            self.temperature_c,
            self.effective_target_temperature_c,
            &mut self.timer_seconds,
        );
        s.now_us = now;
        s.sensor_temperature_c = c.sensor_c;
        s.steam_mode_known = self.steam_mode_known;
        s.steam_mode = (m.steam_mode != 0).into();
        s.timer_state = self.timer_state;
        s.timer_known = (fresh
            && (c.native_shot_timer_owned != 0
                || c.brew_active >= 0
                || c.brew_input_active >= 0
                || c.cleaning.active != 0))
            .into();
    }

    pub(super) fn refresh(&mut self, now: u64) {
        self.monotonic_us = now;
        let (target, offset, active) = temperature::profile(
            self.target_temperature_c,
            self.steam_target_temperature_c,
            self.steam_mode_known != 0,
            self.steam_mode != 0,
        );
        self.effective_target_temperature_c = target;
        self.display_offset_c = offset;
        self.steam_mode = active.into();
        self.sample_age_ms = if self.sample_rx_us == 0 {
            u32::MAX
        } else {
            (now.saturating_sub(self.sample_rx_us) / 1000).min(u64::from(u32::MAX)) as u32
        };
        if self.sample_age_ms > TELEMETRY_FRESH_MS {
            self.unavailable();
            self.steam_mode_on_us = 0;
        }
        if matches!(self.timer_state, 1 | 2 | 6) {
            self.timer_state = temperature::state(
                true,
                self.temperature_c,
                self.effective_target_temperature_c,
            );
        }
    }
}
