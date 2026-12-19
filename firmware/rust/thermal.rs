//! Replay delayed heater and water inputs into a two-parameter thermal fit.
//! The storage owner supplies the history buffer. Preserve the sample order
//! and the C model's f32 dynamics followed by f64 least-squares accumulation.
pub(crate) mod live;

use crate::math::{expf, llround, lrint, sqrt};
use core::ffi::c_char;

const CAPACITY: f32 = 998.218_6;
const IDLE: f32 = 0.038_938_053;
const INLET: f32 = 22.0;
pub(crate) mod trial;
use crate::snapshots::{ModelFit as Fit, ThermalSample as Sample};
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;
use trial::*;
#[repr(C)]
struct History {
    at: u64,
    heater: f32,
    water: f32,
    heater_valid: u8,
    water_valid: u8,
    reserved: [u8; 2],
}

#[repr(C)]
pub struct Workspace {
    history: [History; 32],
    request: u64,
    last: u64,
    previous: u64,
    head: u16,
    len: u16,
    support: u16,
    count: u16,
    pub(crate) delay: u32,
    initialized: u8,
    heater_initialized: u8,
    water_initialized: u8,
    missing: u8,
    invalid_time: u8,
    reserved: u8,
    base: f32,
    response: f32,
    initial: f32,
    lag: f32,
    gain_basis: f32,
    heat_basis: f32,
    aa: f64,
    ab: f64,
    bb: f64,
    ay: f64,
    by: f64,
    yy: f64,
}

const _: () = {
    assert!(size_of::<Sample>() == 72);
    assert!(size_of::<Fit>() == 100);
    assert!(core::mem::offset_of!(Fit, heater_delay_ms) == 76);
    assert!(size_of::<Workspace>() == 888);
    assert!(core::mem::offset_of!(Workspace, aa) == 840);
};

#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_fit_reason_name(reason: u8) -> *const c_char {
    match reason {
        ACCEPTED => c"accepted",
        INSUFFICIENT => c"insufficient_support",
        MISSING => c"missing_input",
        4 => c"flat_heater_input",
        DEGENERATE => c"unidentifiable",
        UNPHYSICAL => c"unphysical_fit",
        7 => c"mode_preempted",
        8 => c"storage_error",
        9 => c"delay_unidentifiable_gain_updated",
        _ => c"not_fitted",
    }
    .as_ptr()
}

fn seconds(us: u64) -> f32 {
    us as f32 / 1_000_000.0
}

impl Workspace {
    pub(crate) fn configure(&mut self, delay: u32, request: u64) {
        // Called once on the fresh, zeroed PSRAM allocation.
        self.delay = delay;
        self.request = request;
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_temperature_model_fit_reset(
    out: Option<&mut MaybeUninit<Workspace>>,
    delay: u32,
    request: u64,
) {
    let Some(out) = out else { return };
    // The accumulator and its ring consist exclusively of numbers.
    let w = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    w.configure(delay, request);
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_temperature_model_fit_observe(
    w: Option<&mut Workspace>,
    at: u64,
    s: Option<&Sample>,
) {
    if let (Some(w), Some(s)) = (w, s) {
        observe(w, at, s);
    }
}
#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_temperature_model_fit_finish(
    w: Option<&Workspace>,
    fit: Option<&mut Fit>,
) -> bool {
    if let (Some(w), Some(fit)) = (w, fit) {
        finish(w, fit)
    } else {
        false
    }
}
