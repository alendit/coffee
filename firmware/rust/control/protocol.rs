// Generated from protocol_schema.json. Run tools/generate_protocol_schema.py --write.
use super::Descriptor;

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
pub const HEATER: (usize, u8) = (2, 8);
pub const BREW_PATH_PUMP: (usize, u8) = (2, 16);
pub const BREW_PATH_VALVE: (usize, u8) = (2, 32);
pub const BREW_BUTTON: (usize, u8) = (1, 8);
pub const STEAM_BUTTON: (usize, u8) = (1, 16);
pub const HOT_WATER_BUTTON: (usize, u8) = (1, 32);
