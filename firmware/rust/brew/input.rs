//! Decode the machine snapshot once per admission decision. Safety
//! reasons follow the original priority, including the independent steam
//! policy that allows the hot water button while the machine is idle.
use core::{ffi::c_char, mem::offset_of};

const AGE: u64 = 500_000;
const SHOT: u8 = 3;
const CLEANING: u8 = 5;
const GESTURE_WINDOW: u64 = 1_000_000;
const PENDING: u8 = 1;
const TAP: u8 = 2;
const FLUSH: u8 = 3;
const NONE: u8 = 0;

use super::snapshots::Signals;

const _: () = {
    assert!(size_of::<Signals>() == 208);
    assert!(offset_of!(Signals, sensor_temperature_c) == 88);
    assert!(offset_of!(Signals, steam_mode_known) == 104);
    assert!(offset_of!(Signals, original_lcc_rx_us) == 120);
    assert!(offset_of!(Signals, heater_actual_rx_us) == 168);
};

#[repr(u32)]
pub enum Reason {
    Safe = 0,
    Clock = 1,
    Gicar = 2,
    Lcc = 3,
    Sensor = 4,
    Mode = 5,
    Steam = 6,
    SteamButton = 7,
    HotWater = 8,
    Cleaning = 9,
}

fn fresh(now: u64, at: u64) -> bool {
    at != 0 && at <= now && now - at <= AGE
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_rx_fresh(input: Option<&Signals>, at: u64) -> bool {
    input.is_some_and(|s| fresh(s.now_us, at))
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_timer_is_idle(timer: u8) -> bool {
    matches!(timer, 0..=2 | 4 | 6)
}

impl Signals {
    fn link(&self) -> Reason {
        if self.now_us == 0 {
            return Reason::Clock;
        }
        if self.gicar_known == 0 || !fresh(self.now_us, self.last_gicar_rx_us) {
            return Reason::Gicar;
        }
        if self.lcc_known == 0
            || !fresh(self.now_us, self.last_lcc_rx_us)
            || !fresh(self.now_us, self.pump_rx_us)
            || !fresh(self.now_us, self.valve_rx_us)
        {
            return Reason::Lcc;
        }
        if self.steam_mode_known == 0 {
            return Reason::Mode;
        }
        Reason::Safe
    }
    fn sensor(&self) -> bool {
        fresh(self.now_us, self.sensor_rx_us) && self.sensor_temperature_c.is_finite()
    }
    fn safety(&self) -> Reason {
        let link = self.link();
        if !matches!(link, Reason::Safe) {
            return link;
        }
        if self.steam_mode != 0 {
            return Reason::Steam;
        }
        if self.timer_state == CLEANING {
            return Reason::Cleaning;
        }
        if self.steam_button != 0 {
            return Reason::SteamButton;
        }
        if self.hot_water_button != 0 {
            return Reason::HotWater;
        }
        if !self.sensor() {
            return Reason::Sensor;
        }
        Reason::Safe
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_input_safety(input: Option<&Signals>) -> Reason {
    input.map_or(Reason::Clock, Signals::safety)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_input_safety_name(code: u32) -> *const c_char {
    match code {
        1 => c"missing_native_clock",
        2 => c"stale_gicar",
        3 => c"stale_lcc",
        4 => c"stale_temperature",
        5 => c"mode_uncertain",
        6 => c"steam_active",
        7 => c"steam_button_event",
        8 => c"hot_water_button_event",
        9 => c"cleaning_cycle",
        _ => c"safe",
    }
    .as_ptr()
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_steam_input_safe(input: Option<&Signals>) -> bool {
    input.is_some_and(|s| {
        matches!(s.link(), Reason::Safe)
            && s.sensor()
            && s.steam_mode != 0
            && s.timer_known != 0
            && coffee_brew_timer_is_idle(s.timer_state)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_steam_pump_exit_suppressed(input: Option<&Signals>, at: u64) -> bool {
    input.is_some_and(|s| {
        s.steam_mode_known != 0
            && s.steam_mode != 0
            && s.hot_water_button != 0
            && fresh(at, s.hot_water_button_rx_us)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_startup_prime_safe(
    input: Option<&Signals>,
    now: u64,
    shot: bool,
    idle: bool,
    manual: bool,
    reset: bool,
) -> bool {
    let Some(s) = input else { return false };
    now != 0
        && !shot
        && !idle
        && !manual
        && !reset
        && s.gicar_known != 0
        && s.lcc_known != 0
        && s.original_lcc_known != 0
        && s.steam_mode_known != 0
        && s.steam_mode == 0
        && s.brew_button == 0
        && s.steam_button == 0
        && s.hot_water_button == 0
        && s.original_pump == 0
        && s.original_valve == 0
        && !matches!(s.timer_state, SHOT | CLEANING)
        && fresh(now, s.last_gicar_rx_us)
        && fresh(now, s.last_lcc_rx_us)
        && fresh(now, s.original_lcc_rx_us)
        && fresh(now, s.brew_button_rx_us)
        && fresh(now, s.steam_button_rx_us)
        && fresh(now, s.hot_water_button_rx_us)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_path_active(input: Option<&Signals>, start: u64) -> bool {
    input.is_some_and(|s| {
        s.pump != 0
            && s.valve != 0
            && s.last_lcc_rx_us >= start
            && s.pump_rx_us >= start
            && s.valve_rx_us >= start
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_original_path_active(input: Option<&Signals>, start: u64) -> bool {
    input.is_some_and(|s| {
        s.original_lcc_known != 0
            && s.original_pump != 0
            && s.original_valve != 0
            && s.original_lcc_rx_us >= start
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_telemetry_gap_changed(input: Option<&Signals>, gap: u32) -> bool {
    input.is_some_and(|s| s.telemetry_gap_generation != gap)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_gesture_observe(
    s: &mut Signals,
    pressed: bool,
    rise: bool,
    eligible: bool,
    at: u64,
) {
    if !eligible || rise {
        s.brew_gesture = if eligible { PENDING } else { NONE };
        s.brew_gesture_rx_us = 0;
    } else if s.brew_gesture == FLUSH && !pressed {
        s.brew_gesture = NONE;
        s.brew_gesture_rx_us = 0;
    } else if s.brew_gesture == PENDING && at > s.brew_rise_rx_us {
        let duration = at - s.brew_rise_rx_us;
        if pressed && duration >= GESTURE_WINDOW {
            s.brew_gesture = FLUSH;
            s.brew_gesture_rx_us = at;
        } else if !pressed {
            let tap = duration <= GESTURE_WINDOW;
            s.brew_gesture = if tap { TAP } else { NONE };
            s.brew_gesture_rx_us = if tap { at } else { 0 };
        }
    }
}
