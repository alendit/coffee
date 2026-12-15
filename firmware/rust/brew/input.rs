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

#[repr(C)]
pub struct Signals {
    now: u64,
    gicar_at: u64,
    lcc_at: u64,
    sensor_at: u64,
    brew_at: u64,
    rise: u64,
    gesture_at: u64,
    steam_at: u64,
    water_at: u64,
    pump_at: u64,
    valve_at: u64,
    temperature: f32,
    gap: u32,
    event: u32,
    lost: u32,
    mode_known: u8,
    steam: u8,
    gicar: u8,
    brew_button: u8,
    steam_button: u8,
    water_button: u8,
    lcc: u8,
    original_known: u8,
    original_pump: u8,
    original_valve: u8,
    pump: u8,
    valve: u8,
    heater_valid: u8,
    flow_valid: u8,
    model_valid: u8,
    gesture: u8,
    original_at: u64,
    timer: u8,
    timer_known: u8,
    cleaning_id: [u8; 33],
    heater_at: u64,
    flow_at: u64,
    model_at: u64,
    output: i32,
    model: i32,
    heater: u16,
}

const _: () = {
    assert!(size_of::<Signals>() == 208);
    assert!(offset_of!(Signals, temperature) == 88);
    assert!(offset_of!(Signals, mode_known) == 104);
    assert!(offset_of!(Signals, original_at) == 120);
    assert!(offset_of!(Signals, heater_at) == 168);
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
    input.is_some_and(|s| fresh(s.now, at))
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_timer_is_idle(timer: u8) -> bool {
    matches!(timer, 0..=2 | 4 | 6)
}

impl Signals {
    fn link(&self) -> Reason {
        if self.now == 0 {
            return Reason::Clock;
        }
        if self.gicar == 0 || !fresh(self.now, self.gicar_at) {
            return Reason::Gicar;
        }
        if self.lcc == 0
            || !fresh(self.now, self.lcc_at)
            || !fresh(self.now, self.pump_at)
            || !fresh(self.now, self.valve_at)
        {
            return Reason::Lcc;
        }
        if self.mode_known == 0 {
            return Reason::Mode;
        }
        Reason::Safe
    }
    fn sensor(&self) -> bool {
        fresh(self.now, self.sensor_at) && self.temperature.is_finite()
    }
    fn safety(&self) -> Reason {
        let link = self.link();
        if !matches!(link, Reason::Safe) {
            return link;
        }
        if self.steam != 0 {
            return Reason::Steam;
        }
        if self.timer == CLEANING {
            return Reason::Cleaning;
        }
        if self.steam_button != 0 {
            return Reason::SteamButton;
        }
        if self.water_button != 0 {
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
            && s.steam != 0
            && s.timer_known != 0
            && coffee_brew_timer_is_idle(s.timer)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_steam_pump_exit_suppressed(input: Option<&Signals>, at: u64) -> bool {
    input.is_some_and(|s| {
        s.mode_known != 0 && s.steam != 0 && s.water_button != 0 && fresh(at, s.water_at)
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
        && s.gicar != 0
        && s.lcc != 0
        && s.original_known != 0
        && s.mode_known != 0
        && s.steam == 0
        && s.brew_button == 0
        && s.steam_button == 0
        && s.water_button == 0
        && s.original_pump == 0
        && s.original_valve == 0
        && !matches!(s.timer, SHOT | CLEANING)
        && fresh(now, s.gicar_at)
        && fresh(now, s.lcc_at)
        && fresh(now, s.original_at)
        && fresh(now, s.brew_at)
        && fresh(now, s.steam_at)
        && fresh(now, s.water_at)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_path_active(input: Option<&Signals>, start: u64) -> bool {
    input.is_some_and(|s| {
        s.pump != 0
            && s.valve != 0
            && s.lcc_at >= start
            && s.pump_at >= start
            && s.valve_at >= start
    })
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_original_path_active(input: Option<&Signals>, start: u64) -> bool {
    input.is_some_and(|s| {
        s.original_known != 0
            && s.original_pump != 0
            && s.original_valve != 0
            && s.original_at >= start
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_brew_telemetry_gap_changed(input: Option<&Signals>, gap: u32) -> bool {
    input.is_some_and(|s| s.gap != gap)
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
        s.gesture = if eligible { PENDING } else { NONE };
        s.gesture_at = 0;
    } else if s.gesture == FLUSH && !pressed {
        s.gesture = NONE;
        s.gesture_at = 0;
    } else if s.gesture == PENDING && at > s.rise {
        let duration = at - s.rise;
        if pressed && duration >= GESTURE_WINDOW {
            s.gesture = FLUSH;
            s.gesture_at = at;
        } else if !pressed {
            let tap = duration <= GESTURE_WINDOW;
            s.gesture = if tap { TAP } else { NONE };
            s.gesture_at = if tap { at } else { 0 };
        }
    }
}
