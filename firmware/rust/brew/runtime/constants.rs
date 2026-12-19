pub(super) const CMD_ARM: u8 = 3;
pub(super) const CMD_CONFIGURE: u8 = 2;
pub(super) const CMD_DISARM: u8 = 4;
pub(super) const CMD_OUTPUT_STOP: u8 = 10;
pub(super) const CMD_PREHEAT_CONFIGURE: u8 = 11;
pub(super) use crate::brew::CMD_RESET;
pub(super) const CMD_STEAM_CONFIGURE: u8 = 8;
pub(super) const CMD_WEIGHT_STOP: u8 = 9;
pub(super) const CONTROL_MAX_GAP_US: u64 = 500000;
pub(super) const GESTURE_FLUSH: u8 = 3;
pub(super) const GESTURE_TAP: u8 = 2;
pub(super) use crate::brew::recipes::{
    ADMISSION as LIFECYCLE_ADMISSION, CANCEL as LIFECYCLE_CANCEL, PUMP_ON as LIFECYCLE_PUMP_ON,
    REQUEST as LIFECYCLE_REQUEST, START as LIFECYCLE_START, STOP as LIFECYCLE_STOP,
    WEIGHT_STOP as LIFECYCLE_WEIGHT_STOP,
};
pub(super) const MACHINE_TIMER_CLEANING: u8 = 5;
pub(super) const MACHINE_TIMER_OFF: u8 = 0;
pub(super) const MACHINE_TIMER_SHOT: u8 = 3;
pub(super) const MAX_INPUT_AGE_US: u64 = 500000;
pub(super) const OWNER_ID: u32 = crate::snapshots::BREW_OWNER_ID;
pub(super) const PATH_RENEW_US: u64 = 200000;
pub(super) const PROFILE_ABORT: u8 = 3;
pub(super) const PROFILE_FINISH: u8 = 2;
pub(super) const RECIPE_STAGES: u8 = 1;
pub(super) const RENEW_MS: u32 = 200;
pub(super) const SESSION_RENEW_MS: u32 = 20000;
pub(super) const SHOT_COMPLETE: u8 = 2;
pub(super) const SHOT_INTERRUPTED: u8 = 4;
pub(super) const SHOT_LIVE_MACHINE: u8 = 1;
pub(super) const SHOT_THERMAL_CLOSE_NONE: u8 = 0;
pub(super) const THERMAL_HEATER_DELAY_SEED_US: u32 = 17470600;
pub(super) const THERMAL_HEATER_GAIN_C_S: f32 = 0.8474;
pub(super) const THERMAL_HEATER_TAU_SEED_US: u32 = 18440800;
pub(super) const THERMAL_IDLE_DUTY: f32 = 0.038938053;
pub(super) const THERMAL_MAX_INPUT_AGE_US: u64 = 500000;
pub(super) const THERMAL_WATER_DELAY_SEED_US: u32 = 7344000;
pub(super) const THERMAL_WATER_TAU_SEED_US: u32 = 19628800;
pub(super) const WEIGHT_STOP_PATH_REFUSED: i32 = -14;
pub(super) const WINDOW_US: u64 = 1000000;
