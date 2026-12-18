//! The telemetry worker is the sole writer of the shot clock. A native
//! start disarms forwarded button edges until a release after termination.
//! Transport gaps never synthesize a stop for an owned shot.
#![forbid(unsafe_code)]
use super::{Cycle, Record, Recorder, RxFrame, Signals, cleaning::Buttons, constants::*};
use crate::{
    brew::input::{CLEANING, fresh},
    control::protocol::{BREW_BUTTON, FRAMES},
};
#[cfg(any(target_arch = "xtensa", feature = "lifecycle-host"))]
mod events;
const SHOT: u8 = 3;
const LAST_SHOT: u8 = 4;
pub(super) const POWER_OR_TELEMETRY: u8 = 6;
const TX_ENQUEUED: u8 = 0x10;
const _: () = assert!(size_of::<Cycle>() <= 256);

impl Cycle {
    pub(super) fn boundary(&mut self, rec: &mut Recorder, at: u64) {
        rec.uart_run_boundary(at);
        self.native_shot_id[0] = 0;
    }
    pub(super) fn route(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        r: &Record,
        turn: &mut super::CaptureTurn,
    ) {
        turn.admission_us = self.run.admission_us;
        turn.cutoff = self.run.capture_sequence_cutoff;
        turn.run_active = self.run.run_active;
        turn.route(&mut self.cleaning, s, &mut self.brew_input_active, rec, r);
        if turn.gicar != 0 {
            self.gicar_bytes = self.gicar_bytes.wrapping_add(u32::from(r.length));
        }
        if turn.lcc != 0 {
            self.lcc_bytes = self.lcc_bytes.wrapping_add(u32::from(r.length));
        }
        if turn.finished != 0 {
            self.finish_cleaning(rec, turn.at_us);
        }
    }
    fn reset(&mut self) {
        self.shot_started_us = 0;
        self.last_shot_ms = 0;
        self.native_shot_start_us = 0;
        self.native_shot_stop_us = 0;
        self.native_shot_timer_owned = 0;
        self.suppress_egress_brew_edges = 0;
    }
    pub(super) fn machine_stop(&self, s: &Signals, start: u64) -> bool {
        if start != 0 && self.native_shot_start_us == start {
            self.native_shot_stop_us >= start
        } else {
            s.original_lcc_known != 0
                && s.original_lcc_rx_us >= start
                && s.original_pump == 0
                && s.original_valve == 0
        }
    }
    pub(super) fn timer(
        &self,
        now: u64,
        available: bool,
        temperature: f32,
        target: f32,
        seconds: &mut u32,
    ) -> u8 {
        if self.cleaning.active != 0 {
            return CLEANING;
        }
        if !available {
            return 0;
        }
        let start = if self.native_shot_timer_owned != 0 {
            self.native_shot_start_us
        } else {
            self.shot_started_us
        };
        if start != 0 && now >= start {
            *seconds = ((now - start) / 1_000_000) as u32;
            return SHOT;
        }
        if self.last_shot_ms != 0 {
            *seconds = self.last_shot_ms / 1000;
            return LAST_SHOT;
        }
        crate::temperature::state(true, temperature, target)
    }
    pub(super) fn discard(&mut self) {
        self.brew_active = -1;
        self.egress_used = 0;
        self.gicar_egress_gap_active = 1;
    }
    pub(super) fn reset_edges(&mut self, s: &mut Signals) {
        self.cleaning.reset(s, &mut self.brew_input_active);
    }
    pub(super) fn stale(&mut self, s: &mut Signals) {
        self.powered = 0;
        self.powered_at_us = 0;
        self.reset();
        self.discard();
        self.sample(f32::NAN, f32::NAN);
        self.shot_recorder_last_us = 0;
        self.reset_edges(s);
    }
    pub(super) fn drop_count(&mut self, s: &mut Signals, now: u64) {
        if self.native_shot_timer_owned == 0 {
            self.reset();
        }
        self.discard();
        self.shot_recorder_last_us = self.shot_recorder_last_us.max(now);
        self.reset_edges(s);
    }
    pub(super) fn sample(&mut self, temperature: f32, offset: f32) {
        self.shot_display_temperature_c = temperature;
        self.shot_display_offset_c = offset;
    }
    fn observe(&self, rec: &mut Recorder, at: u64) {
        rec.qualified_cycle(
            at,
            self.shot_display_temperature_c,
            self.shot_display_offset_c,
            self.shot_started_us != 0,
        );
    }
    pub(super) fn buttons(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        pressed: bool,
        steam: bool,
        power_on: bool,
    ) -> bool {
        if power_on {
            self.brew_input_active = -1;
        }
        match self.cleaning.buttons(
            s,
            &mut self.brew_input_active,
            rec,
            self.shot_started_us,
            pressed,
            steam,
        ) {
            Buttons::Ordinary => return false,
            Buttons::Entered => self.reset(),
            Buttons::Held => (),
            Buttons::Released => rec.qualified_cycle(
                s.brew_button_rx_us,
                self.shot_display_temperature_c,
                self.shot_display_offset_c,
                false,
            ),
        }
        true
    }
    pub(super) fn finish_cleaning(&mut self, rec: &mut Recorder, at: u64) {
        self.reset();
        self.discard();
        self.observe(rec, at);
    }

    pub(super) fn gap(&mut self, s: &mut Signals, rec: &mut Recorder, at: u64) {
        let at = at.max(self.shot_recorder_last_us);
        if self.gicar_egress_gap_active == 0 {
            if self.native_shot_timer_owned != 0 {
                rec.transport_gap(at, QUALITY_TELEMETRY_GAP);
            } else {
                s.telemetry_gap_generation = s.telemetry_gap_generation.wrapping_add(1);
                rec.stale_machine(at);
                rec.native_close_thermal_recovery(at, POWER_OR_TELEMETRY);
            }
            self.gicar_egress_gap_active = 1;
        }
        self.egress_used = 0;
        if self.native_shot_timer_owned == 0 {
            self.reset();
            self.brew_active = -1;
            self.reset_edges(s);
        }
        self.shot_recorder_last_us = at;
    }
    fn forwarded(&mut self, s: &mut Signals, rec: &mut Recorder, at: u64) {
        if at == 0 || at < self.shot_recorder_last_us {
            self.gap(s, rec, at);
            return;
        }
        let pressed = self
            .egress_bytes
            .get(BREW_BUTTON.0)
            .is_some_and(|b| *b & BREW_BUTTON.1 != 0);
        if self.cleaning.active == 0 {
            if self.native_shot_timer_owned == 0 {
                if self.suppress_egress_brew_edges != 0 {
                    if !pressed {
                        self.suppress_egress_brew_edges = 0;
                    }
                } else if self.brew_active == 0 && pressed {
                    if self.shot_started_us == 0 {
                        self.shot_started_us = at;
                    } else if at < self.shot_started_us {
                        self.gap(s, rec, at);
                        return;
                    } else {
                        self.last_shot_ms = ((at - self.shot_started_us) / 1000) as u32;
                        self.shot_started_us = 0;
                    }
                }
            }
            self.observe(rec, at);
        }
        self.brew_active = pressed.into();
        self.gicar_egress_gap_active = 0;
        self.shot_recorder_last_us = at;
    }

    pub(super) fn egress(&mut self, s: &mut Signals, rec: &mut Recorder, r: &Record, at: u64) {
        if r.direction != 1 {
            return;
        }
        let bytes = match r.record_type {
            1 | 2 => r.output_bytes.get(..usize::from(r.output_length)),
            0 if matches!(r.origin, 0 | 1) && r.output_length == 0 => {
                r.bytes.get(..usize::from(r.length))
            }
            _ => None,
        };
        let Some(bytes) = bytes.filter(|b| {
            !b.is_empty()
                && r.flags == 0
                && r.tx_fifo_enqueued_us != 0
                && r.timing_flags & TX_ENQUEUED != 0
                && usize::from(r.tx_fifo_enqueued) == b.len()
        }) else {
            self.gap(s, rec, at);
            return;
        };
        let wire = &FRAMES[1].0;
        for &b in bytes {
            if self.egress_used == 0 && b != wire.header {
                self.gap(s, rec, at);
                continue;
            }
            let Some(slot) = self.egress_bytes.get_mut(usize::from(self.egress_used)) else {
                self.gap(s, rec, at);
                continue;
            };
            *slot = b;
            self.egress_used += 1;
            if self.egress_used < wire.length {
                continue;
            }
            self.egress_used = 0;
            if wire.accepts(&self.egress_bytes) {
                self.forwarded(s, rec, at);
            } else {
                self.gap(s, rec, at);
            }
        }
    }

    #[allow(clippy::too_many_arguments)]
    pub(super) fn lcc(
        &mut self,
        s: &mut Signals,
        rec: &Recorder,
        r: Option<&Record>,
        frame: &RxFrame,
        at: u64,
        now: u64,
        steam: bool,
    ) {
        if frame.rejected != 0 {
            self.stock_idle_since_us = 0;
        }
        if frame.ready == 0 {
            return;
        }
        if self.shot_started_us != 0 && self.native_shot_timer_owned == 0 {
            // Original Victoria idle word 00 07 00 (heater may vary).
            // A pump pause alone does not establish a stock stop.
            let original = r.is_some_and(|r| {
                r.flags == 0
                    && r.rx_read_us == at
                    && r.timing_flags & 1 != 0
                    && (r.output_length == 0
                        || (r.length == u16::from(FRAMES[0].0.length)
                            && r.bytes.get(..usize::from(r.length))
                                == frame.bytes.get(..usize::from(r.length))))
            });
            let idle = frame.bytes[1] == 0 && frame.bytes[2] & !8 == 7 && frame.bytes[3] == 0;
            let released = self.brew_active == 0
                && s.gicar_known != 0
                && s.brew_button == 0
                && s.steam_button == 0
                && s.hot_water_button == 0
                && s.last_gicar_rx_us <= at
                && fresh(now, s.last_gicar_rx_us);
            if self.native_shot_id[0] != 0
                || rec.cup.active != 0
                || rec.cup.tail_active != 0
                || self.cleaning.active != 0
                || steam
                || !original
                || !released
                || !idle
                || at > now
                || at <= s.last_lcc_rx_us
            {
                self.stock_idle_since_us = 0;
            } else {
                if self.stock_idle_since_us < self.shot_started_us
                    || at - s.last_lcc_rx_us > 500_000
                {
                    self.stock_idle_since_us = at;
                }
                if at.saturating_sub(self.stock_idle_since_us) > 2_000_000 {
                    self.shot_started_us = 0;
                    self.last_shot_ms = 0;
                    self.stock_idle_since_us = 0;
                }
            }
        }
        s.last_lcc_rx_us = at;
        s.lcc_known = 1;
        s.pump = frame.pump;
        s.valve = frame.valve;
        s.original_pump = frame.pump;
        s.original_valve = frame.valve;
        s.pump_rx_us = at;
        s.valve_rx_us = at;
        s.original_lcc_known = 1;
        s.original_lcc_rx_us = at;
    }
}
