//! Steam and preheat share a filtered derivative, while their sampling
//! owners choose the time constant. Their integral only stores heat.
use super::Pid;
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;

#[derive(Default, Clone, Copy)]
#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Gains {
    pub(super) target: f32,
    pub(super) kp: f32,
    pub(super) ki: f32,
    pub(super) kd: f32,
}

#[cfg(any(
    target_arch = "xtensa",
    feature = "brew-host",
    feature = "machine-host"
))]
impl Gains {
    pub(super) const STEAM: Self = Self {
        target: 140.0,
        kp: 0.2,
        ki: 0.07,
        kd: 12.0,
    };
    pub(super) const PREHEAT: Self = Self {
        target: 0.0,
        kp: 0.022,
        ki: 0.000075,
        kd: 0.0,
    };
}

const _: () = {
    assert!(size_of::<Gains>() == 16);
    assert!(size_of::<Pid>() == 24);
};

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_steam_pid_config_valid(config: Option<&Gains>) -> bool {
    config.is_some_and(valid)
}

pub(super) fn valid(c: &Gains) -> bool {
    (0.0..=150.0).contains(&c.target)
        && (0.0..=5.0).contains(&c.kp)
        && (0.0..=2.0).contains(&c.ki)
        && (0.0..=120.0).contains(&c.kd)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_steam_pid_step_filtered(
    state: Option<&mut Pid>,
    config: Option<&Gains>,
    at: u64,
    temperature: f32,
    filter: f32,
    out: Option<&mut MaybeUninit<f32>>,
) -> i32 {
    let (Some(s), Some(c), Some(out)) = (state, config, out) else {
        return -1;
    };
    let mut value = 0.0;
    let code = step_filtered(s, c, at, temperature, filter, &mut value);
    if code == 0 {
        out.write(value);
    }
    code
}

pub(super) fn step_filtered(
    s: &mut Pid,
    c: &Gains,
    at: u64,
    temperature: f32,
    filter: f32,
    out: &mut f32,
) -> i32 {
    if at == 0 || !temperature.is_finite() {
        return -1;
    }
    let error = c.target - temperature;
    let proportional = c.kp * error;
    let total = if s.initialized == 0 {
        s.integral = 0.0;
        s.filtered_derivative = 0.0;
        s.initialized = 1;
        proportional
    } else {
        let elapsed = at.saturating_sub(s.previous_rx_us);
        if !(1..=500_000).contains(&elapsed) {
            return -2;
        }
        let dt = elapsed as u32 as f32 / 1_000_000.0;
        let rate = -(temperature - s.previous_temperature_c) / dt;
        s.filtered_derivative += dt / (filter + dt) * (rate - s.filtered_derivative);
        if c.ki > 0.0 {
            let mut candidate = s.integral + error * dt;
            if candidate < 0.0 {
                candidate = 0.0;
            }
            if c.ki * candidate > 1.0 {
                candidate = 1.0 / c.ki;
            }
            // Test PI headroom before derivative braking. Allow overshoot
            // to unwind heat even if the proportional term is saturated.
            if error <= 0.0 || proportional + c.ki * candidate <= 1.0 {
                s.integral = candidate;
            }
        } else {
            s.integral = 0.0;
        }
        proportional + c.ki * s.integral + c.kd * s.filtered_derivative
    };
    s.previous_rx_us = at;
    s.previous_temperature_c = temperature;
    // Both signs of zero mean a positive zero duty on the wire.
    *out = if total == 0.0 {
        0.0
    } else {
        total.clamp(0.0, 1.0)
    };
    0
}
