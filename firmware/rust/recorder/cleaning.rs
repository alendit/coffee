//! Only the original buttons and unmodified machine commands qualify a
//! cleaning cycle. Capture loss invalidates both the continuous lamp interval
//! and the pump edge baseline without erasing completed flushes.
#![forbid(unsafe_code)]
use super::{Cleaning, Recorder, Signals, constants::*};
use crate::{
    brew::input::{CLEANING, GESTURE_WINDOW, coffee_brew_gesture_observe, fresh},
    control::protocol::{BOTTOM_HOT_WATER_LED, BREW_PATH_PUMP, FRAMES, TOP_BREW_LED},
};
const BOTH_LAMPS_US: u64 = 2_000_000;
#[repr(u8)]
pub(super) enum Buttons {
    Ordinary,
    Entered,
    Held,
    Released,
}

impl Cleaning {
    pub(super) fn gap(&mut self) {
        self.lamps_on_since_us = 0;
        self.last_original_lcc_rx_us = 0;
        self.pump_level_known = 0;
        self.previous_pump_on = 0;
        if self.active != 0 {
            self.flush_count_uncertain = 1;
        }
        self.original_lcc_length = 0;
        self.original_lcc_buffer.fill(0);
    }
    pub(super) fn reset(&mut self, s: &mut Signals, brew: &mut i32) {
        self.brew_rise_us = 0;
        self.hot_water_rise_us = 0;
        s.brew_gesture = 0;
        s.brew_gesture_rx_us = 0;
        self.last_capture_sequence = 0;
        *brew = -1;
        self.hot_water_level_known = 0;
        self.hot_water_pressed = 0;
        self.gap();
    }
    pub(super) fn live(&mut self, phase: u8) {
        if self.active != 0 && phase != LIVE_TAIL {
            self.preserve_previous_tail = 0;
        }
    }
    pub(super) fn advance(&mut self, now: u64, drained: bool) {
        if drained {
            self.expire(now);
        }
    }
    fn expire(&mut self, at: u64) {
        if self.active == 0 {
            for edge in [&mut self.brew_rise_us, &mut self.hot_water_rise_us] {
                if at < *edge || at - *edge > GESTURE_WINDOW {
                    *edge = 0;
                }
            }
        }
    }
    pub(super) fn age(&mut self, now: u64) {
        let at = self.last_original_lcc_rx_us;
        if self.active != 0 && at != 0 && now > at && !fresh(now, at) {
            self.gap();
        }
    }
    pub(super) fn capture(&mut self, sequence: u32) {
        if self.active == 0 {
            return;
        }
        let last = self.last_capture_sequence;
        if sequence == 0 || (last != 0 && sequence != last.wrapping_add(1)) {
            self.gap();
        }
        self.last_capture_sequence = sequence;
    }

    fn chord(&mut self, brew: bool, water: bool, idle: bool, at: u64) -> bool {
        self.expire(at);
        if brew {
            self.brew_rise_us = if idle { at } else { 0 };
        }
        if water {
            self.hot_water_rise_us = at;
        }
        self.brew_rise_us != 0
            && self.hot_water_rise_us != 0
            && self.brew_rise_us.abs_diff(self.hot_water_rise_us) <= GESTURE_WINDOW
            && ((brew && idle) || (water && !brew))
    }

    pub(super) fn start(
        &mut self,
        s: &mut Signals,
        level: &mut i32,
        rec: &mut Recorder,
        start: u64,
        at: u64,
    ) {
        if self.active != 0 {
            return;
        }
        rec.native_close_thermal_recovery(at, THERMAL_CLOSE_CLEANING);
        self.active = 1;
        self.flushes_completed = 0;
        self.preserve_previous_tail = u8::from(start == 0 && rec.cup.tail_active != 0);
        s.cleaning_shot_id[0] = 0;
        if start != 0 {
            rec.discard_current(at, start, &mut s.cleaning_shot_id);
        }
        self.reset(s, level);
        s.timer_state = CLEANING;
        if s.original_lcc_known != 0 && fresh(at, s.original_lcc_rx_us) {
            self.pump_level_known = 1;
            self.previous_pump_on = u8::from(s.original_pump != 0);
            self.flush_count_uncertain = 0;
        }
    }

    #[allow(clippy::too_many_arguments)]
    pub(super) fn buttons(
        &mut self,
        s: &mut Signals,
        level: &mut i32,
        rec: &mut Recorder,
        start: u64,
        pressed: bool,
        steam: bool,
    ) -> Buttons {
        let at = s.brew_button_rx_us;
        let water = s.hot_water_button != 0;
        let brew_rise = *level == 0 && pressed;
        let water_rise = self.hot_water_level_known != 0 && self.hot_water_pressed == 0 && water;
        self.hot_water_level_known = 1;
        self.hot_water_pressed = water.into();
        s.brew_button = pressed.into();
        if brew_rise {
            s.brew_rise_rx_us = at;
        }
        // Releasing Brew cancels eligibility even within the chord window.
        if !pressed {
            self.brew_rise_us = 0;
        }
        *level = pressed.into();
        if self.active != 0 {
            s.timer_state = CLEANING;
            s.timer_known = 1;
            return if pressed || water {
                Buttons::Held
            } else {
                Buttons::Released
            };
        }
        let idle = start == 0;
        if self.chord(brew_rise, water_rise, idle, at) {
            self.start(s, level, rec, start, at);
            s.timer_known = 1;
            return Buttons::Entered;
        }
        coffee_brew_gesture_observe(
            s,
            pressed,
            brew_rise,
            idle && !steam && s.steam_button == 0 && !water,
            at,
        );
        if water_rise {
            rec.native_close_thermal_recovery(at, THERMAL_CLOSE_WATER);
        }
        Buttons::Ordinary
    }

    fn frame(&mut self, at: u64) -> bool {
        let bit = |(i, mask): (usize, u8)| {
            self.original_lcc_buffer
                .get(i)
                .is_some_and(|b| *b & mask != 0)
        };
        let pump = bit(BREW_PATH_PUMP);
        if self.pump_level_known != 0 && self.previous_pump_on != 0 && !pump {
            self.flushes_completed = self.flushes_completed.saturating_add(1);
        }
        self.pump_level_known = 1;
        self.previous_pump_on = pump.into();
        if !bit(TOP_BREW_LED) || !bit(BOTTOM_HOT_WATER_LED) {
            self.lamps_on_since_us = 0;
        } else if self.lamps_on_since_us == 0 {
            self.lamps_on_since_us = at;
        } else if at.saturating_sub(self.lamps_on_since_us) > BOTH_LAMPS_US {
            return true;
        }
        false
    }

    pub(super) fn original(
        &mut self,
        s: &mut Signals,
        level: &mut i32,
        bytes: &[u8],
        at: u64,
        now: u64,
    ) -> bool {
        if self.active == 0 {
            return false;
        }
        if bytes.is_empty() || !fresh(now, at) || at < self.last_original_lcc_rx_us {
            self.gap();
            return false;
        }
        self.age(at);
        self.last_original_lcc_rx_us = at;
        let wire = &FRAMES[0].0;
        for &b in bytes {
            if usize::from(self.original_lcc_length) >= self.original_lcc_buffer.len() {
                self.gap();
            }
            if self.original_lcc_length == 0 && b != wire.header {
                self.gap();
                continue;
            }
            if let Some(slot) = self
                .original_lcc_buffer
                .get_mut(self.original_lcc_length as usize)
            {
                *slot = b;
                self.original_lcc_length += 1;
            }
            if self.original_lcc_length < wire.length {
                continue;
            }
            self.original_lcc_length = 0;
            if !self
                .original_lcc_buffer
                .get(..wire.length as usize)
                .is_some_and(|buf| wire.accepts(buf))
            {
                self.gap();
            } else if self.frame(at) {
                self.active = 0;
                self.preserve_previous_tail = 0;
                s.cleaning_shot_id[0] = 0;
                s.timer_state = 1; // warming
                s.timer_known = 0;
                self.reset(s, level);
                return true;
            }
        }
        false
    }
}
