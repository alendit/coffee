// Generated from protocol_schema.json. Run tools/generate_protocol_schema.py --write.
use super::{Descriptor, Signal};

#[rustfmt::skip]
pub const FRAMES: &[(Descriptor, &[u8])] = &[
    // lcc_command
    (Descriptor {
        length: 5, header: 128,
        checksum_start: 0, checksum_end: 3,
        checksum_offset: 4, checksum_mask: 127, hold_us: 10000,
        editable_mask: super::padded([0, 127, 127, 127, 0]),
    }, &[255, 127, 127, 127, 127]),
    // gicar_reply
    (Descriptor {
        length: 18, header: 129,
        checksum_start: 0, checksum_end: 16,
        checksum_offset: 17, checksum_mask: 127, hold_us: 25000,
        editable_mask: super::padded([0, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 0]),
    }, &[255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 127]),
];

#[rustfmt::skip]
pub const SIGNALS: [Signal; 11] = [
    Signal { id: 2, direction: 0, offset: 2, mask: 2, shift: 1, boolean: true, signed: false, min: 0, max: 1 }, // bottom_hot_water_led
    Signal { id: 8, direction: 1, offset: 1, mask: 8, shift: 3, boolean: true, signed: false, min: 0, max: 1 }, // brew_button
    Signal { id: 6, direction: 0, offset: 2, mask: 16, shift: 4, boolean: true, signed: false, min: 0, max: 1 }, // brew_path_pump
    Signal { id: 7, direction: 0, offset: 2, mask: 32, shift: 5, boolean: true, signed: false, min: 0, max: 1 }, // brew_path_valve
    Signal { id: 5, direction: 0, offset: 2, mask: 8, shift: 3, boolean: true, signed: false, min: 0, max: 1 }, // heater_request
    Signal { id: 10, direction: 1, offset: 1, mask: 32, shift: 5, boolean: true, signed: false, min: 0, max: 1 }, // hot_water_button
    Signal { id: 4, direction: 0, offset: 2, mask: 7, shift: 0, boolean: false, signed: false, min: 0, max: 7 }, // light_group
    Signal { id: 0, direction: 0, offset: 1, mask: 1, shift: 0, boolean: true, signed: false, min: 0, max: 1 }, // manometer_light
    Signal { id: 3, direction: 0, offset: 2, mask: 4, shift: 2, boolean: true, signed: false, min: 0, max: 1 }, // middle_steam_led
    Signal { id: 9, direction: 1, offset: 1, mask: 16, shift: 4, boolean: true, signed: false, min: 0, max: 1 }, // steam_button
    Signal { id: 1, direction: 0, offset: 2, mask: 1, shift: 0, boolean: true, signed: false, min: 0, max: 1 }, // top_brew_led
];
pub const TOP_BREW_LED: (usize, u8) = (2, 1);
pub const BOTTOM_HOT_WATER_LED: (usize, u8) = (2, 2);
pub const HEATER: (usize, u8) = (2, 8);
pub const BREW_PATH_PUMP: (usize, u8) = (2, 16);
pub const BREW_PATH_VALVE: (usize, u8) = (2, 32);
pub const BREW_BUTTON: (usize, u8) = (1, 8);
pub const STEAM_BUTTON: (usize, u8) = (1, 16);
pub const HOT_WATER_BUTTON: (usize, u8) = (1, 32);
