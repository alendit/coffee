//! Frame admission, sleep schedules and presentation receipts.
mod admit;
mod admit_adapter;
mod bindings;
pub(crate) mod calendar;
mod canvas;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod capture;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod capture_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use capture_adapter::reset as reset_capture;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod compose_adapter;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod goal;
mod graph;
mod handoff;
pub(crate) use handoff::ready as panel_ready;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod mailbox;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod mailbox_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use mailbox_adapter::coffee_layout_open as open_layout;
mod model;
mod model_adapter;
mod number;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod observe;
// Reduced host builds expose status readers without linking the worker.
#[cfg_attr(
    not(any(target_arch = "xtensa", feature = "screen-host")),
    allow(dead_code)
)]
mod presentation;
mod presentation_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use presentation_adapter::{
    coffee_data_plane_display_ui_error as ui_error, panel_status_locked,
};
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod projection;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod projection_adapter;
pub(crate) use number::json_real;
mod render;
mod rotation;
mod rotation_adapter;
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) use rotation_adapter::{overwritten_locked, reset_touch_locked};
mod settings;
mod signature;
#[cfg(any(test, target_arch = "xtensa", feature = "screen-host"))]
mod sound;
mod text;
mod touch;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
mod worker;
#[allow(dead_code)]
mod field {
    include!(concat!(env!("OUT_DIR"), "/display_fields.rs"));
}

// A retained layout stays installed until replacement or geometry reset.
// Publication age is a diagnostic only, even after the client disconnects.
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(crate) extern "C" fn coffee_display_ui_stale(available: bool) -> bool {
    !available
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_sound_settings_set(volume: i32, muted: bool) -> bool {
    settings::set_sound(volume, muted)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_data_plane_display_sleep_settings_set(
    enabled: i32,
    scheduled: i32,
    start: i32,
    end: i32,
) -> bool {
    settings::set_sleep(enabled, scheduled, start, end)
}

struct SleepSettings {
    enabled: bool,
    scheduled: bool,
    start: u16,
    end: u16,
}

#[derive(Default)]
pub struct Display {
    awake_until: u64,
    generation: u32,
    stale: bool,
    has_layout: bool,
    overlay: bool,
}

const _: () = assert!(size_of::<Display>() <= 16 && align_of::<Display>() <= 8);

#[repr(C)]
#[derive(Default)]
pub struct Input {
    now: u64,
    uart: u64,
    requested_until: u64,
    generation: u32,
    idle_ms: u32,
    button: bool,
    overlay: bool,
    awake: bool,
    stale: bool,
}

#[repr(u8)]
#[derive(Clone, Copy, PartialEq, Eq, Default)]
pub enum Reason {
    #[default]
    Idle,
    Uart,
    Manual,
    Ota,
    Restoring,
    #[cfg_attr(
        not(any(target_arch = "xtensa", feature = "screen-host")),
        allow(dead_code)
    )]
    KeptAwake,
}

#[repr(u8)]
#[derive(PartialEq, Eq)]
pub enum Draw {
    IfChanged,
    CompareSignature,
    Redraw,
    Overlay,
}

#[repr(C)]
pub struct Plan {
    reason: Reason,
    draw: Draw,
    manual: bool,
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_plan(state: &mut Display, snapshot: &Input) -> Plan {
    let idle = u64::from(snapshot.idle_ms) * 1000;
    if snapshot.button {
        state.awake_until = snapshot.now.saturating_add(idle);
    }
    let requested = snapshot.requested_until > snapshot.now;
    if requested {
        state.awake_until = state.awake_until.max(snapshot.requested_until);
    }
    let manual = requested || snapshot.button;
    let reason = if snapshot.overlay {
        Reason::Ota
    } else if state.overlay {
        Reason::Restoring
    } else if snapshot.now < state.awake_until {
        Reason::Manual
    } else if snapshot.uart != 0 && snapshot.now.saturating_sub(snapshot.uart) <= idle {
        Reason::Uart
    } else {
        Reason::Idle
    };

    let draw = if snapshot.overlay {
        Draw::Overlay
    } else if state.overlay
        || !state.has_layout
        || !snapshot.awake
        || manual
        || snapshot.stale != state.stale
    {
        Draw::Redraw
    } else if state.generation != snapshot.generation {
        Draw::CompareSignature
    } else {
        Draw::IfChanged
    };
    Plan {
        reason,
        draw,
        manual,
    }
}

// Accept only recognized panel acknowledgements at the device boundary.
const LAYOUT: u8 = 0;
const OVERLAY: u8 = 1;
const ROTATED: u8 = 2;

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_applied(
    state: &mut Display,
    event: u8,
    generation: u32,
    stale: bool,
) {
    match event {
        LAYOUT => {
            state.generation = generation;
            state.has_layout = true;
            state.stale = stale;
            state.overlay = false;
        }
        OVERLAY => state.overlay = true,
        ROTATED => state.has_layout = false,
        _ => (),
    }
}
