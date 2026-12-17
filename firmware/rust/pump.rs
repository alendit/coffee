//! Interpolate the monotone envelope of the two measured pump curves.
//! A pressure plateau saturates at its first drive. A requested flow above
//! the achievable maximum instead uses the entire drive range.
mod controller;
pub(crate) mod learn;
mod port;
pub(crate) mod state;
#[cfg(any(target_arch = "xtensa", feature = "sqlite-host"))]
pub(crate) mod wire;

#[derive(Copy, Clone, PartialEq)]
#[repr(C)]
pub struct Settings {
    enabled: u8,
    delay: u16,
    exponent: f32,
    coefficient: f32,
    rate: f32,
    noise: f32,
    window: u8,
    max_pressure: u16,
    handoff_pressure: u16,
}

#[derive(Default, Clone, Copy)]
#[repr(C)]
pub struct Error {
    log_ratio: f32,
    variance: f32,
    received: u64,
}

impl Settings {
    fn valid(&self) -> bool {
        self.enabled <= 1
            && self.delay <= 5000
            && (0.1..=10.0).contains(&self.exponent)
            && (0.0..=2.0).contains(&self.coefficient)
            && (0.0..=1.0).contains(&self.rate)
            && (0.005..=1.0).contains(&self.noise)
            && (1..=10).contains(&self.window)
            && (1000..=12000).contains(&self.max_pressure)
            && (500..=12000).contains(&self.handoff_pressure)
    }
}

unsafe extern "C" {
    fn powf(x: f32, y: f32) -> f32;
    fn expf(x: f32) -> f32;
}

#[derive(Default, Clone, Copy)]
#[repr(C)]
pub struct Model {
    pub(crate) flow_valid: u8,
    pressure_valid: u8,
    flow: [u16; 10],
    pressure: [u16; 10],
}

const _: () = assert!(size_of::<Model>() == 42);

impl Model {
    fn valid(&self) -> bool {
        self.flow_valid == 1 && self.pressure_valid == 1
    }

    fn flow_at(&self, drive: f32) -> f32 {
        if self.flow_valid == 0 || !drive.is_finite() {
            return f32::NAN;
        }
        if drive <= 0.0 {
            return 0.0;
        }
        let drive = if drive > 100.0 { 100.0 } else { drive };
        let mut previous = 0u16;
        let mut previous_drive = 0.0;
        for &measured in &self.flow {
            let point = previous_drive + 10.0;
            let value = measured.max(previous);
            if drive <= point {
                let fraction = (drive - previous_drive) / 10.0;
                return (f32::from(previous) + fraction * f32::from(value - previous)) / 100.0;
            }
            previous_drive = point;
            previous = value;
        }
        f32::from(previous) / 100.0
    }

    fn inverse(&self, target: f32, pressure: bool) -> f32 {
        let (curve, valid, scale) = if pressure {
            (&self.pressure, self.pressure_valid, 1.0)
        } else {
            (&self.flow, self.flow_valid, 100.0)
        };
        if valid == 0 || !target.is_finite() {
            return f32::NAN;
        }
        if target <= 0.0 {
            return 0.0;
        }
        let mut previous = 0u16;
        let mut drive = 0.0;
        let mut highest = 0.0;
        for &measured in curve {
            let value = previous.max(measured);
            if value > previous {
                highest = drive + 10.0;
            }
            let point = f32::from(value) / scale;
            if point >= target {
                let base = f32::from(previous) / scale;
                if point <= base {
                    return drive;
                }
                let fraction = (target - base) / (point - base);
                return drive + fraction * 10.0;
            }
            previous = value;
            drive += 10.0;
        }
        if pressure { highest } else { 100.0 }
    }

    fn ceiling(&self) -> i32 {
        if self.pressure_valid == 0 {
            return 0;
        }
        let mut maximum = 0;
        for &v in &self.pressure {
            maximum = maximum.max(v);
        }
        i32::from(maximum)
    }
}

fn accepts(m: &Model, pressure: f32, exponent: f32, coefficient: f32) -> bool {
    m.valid()
        && pressure.is_finite()
        && (0.1..=10.0).contains(&exponent)
        && (0.0..=2.0).contains(&coefficient)
}

fn factor(pressure: f32, coefficient: f32) -> f32 {
    let bar = if pressure > 0.0 {
        pressure / 1000.0
    } else {
        0.0
    };
    unsafe { expf(-coefficient * bar) }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_model_valid(m: Option<&Model>) -> bool {
    m.is_some_and(Model::valid)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_model_zero_flow_drive(m: &Model) -> u8 {
    if m.flow_valid == 0 {
        return 0;
    }
    let mut drive = 0;
    for &point in &m.flow {
        if point != 0 {
            break;
        }
        drive += 10;
    }
    drive
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_model_flow_at(m: Option<&Model>, drive: f32) -> f32 {
    m.map_or(f32::NAN, |m| m.flow_at(drive))
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_model_pressure_drive(m: Option<&Model>, pressure: f32) -> f32 {
    m.map_or(f32::NAN, |m| m.inverse(pressure, true))
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_model_inverse_flow(m: Option<&Model>, target: f32) -> f32 {
    m.map_or(f32::NAN, |m| m.inverse(target, false))
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_model_max_flow(m: Option<&Model>) -> f32 {
    coffee_pump_flow_model_flow_at(m, 100.0)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_model_predict(
    m: Option<&Model>,
    drive: f32,
    pressure: f32,
    exponent: f32,
    coefficient: f32,
) -> f32 {
    let Some(m) = m else { return f32::NAN };
    if !accepts(m, pressure, exponent, coefficient) {
        return f32::NAN;
    }
    let free = m.flow_at(drive);
    let maximum = m.flow_at(100.0);
    if !free.is_finite() || maximum <= 0.0 {
        return f32::NAN;
    }
    if free <= 0.0 {
        return 0.0;
    }
    let ratio = free / maximum;
    let normalized = if ratio < 1.0 { ratio } else { 1.0 };
    maximum * unsafe { powf(normalized, exponent) } * factor(pressure, coefficient)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_model_target_drive(
    m: Option<&Model>,
    target: f32,
    pressure: f32,
    exponent: f32,
    coefficient: f32,
) -> f32 {
    let Some(m) = m else { return f32::NAN };
    if !target.is_finite() || !accepts(m, pressure, exponent, coefficient) {
        return f32::NAN;
    }
    if target <= 0.0 {
        return 0.0;
    }
    let maximum = m.flow_at(100.0);
    if maximum <= 0.0 {
        return f32::NAN;
    }
    let limit = maximum * factor(pressure, coefficient);
    if limit <= 0.0 {
        return 100.0;
    }
    let ratio = target / limit;
    if ratio >= 1.0 {
        return 100.0;
    }
    let required = maximum * unsafe { powf(ratio, 1.0 / exponent) };
    m.inverse(required, false)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_model_estimated_opv_mbar(m: Option<&Model>) -> i32 {
    m.map_or(0, Model::ceiling)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_model_effective_pressure_limit_mbar(
    m: Option<&Model>,
    configured: u16,
) -> i32 {
    let configured = i32::from(configured);
    let Some(m) = m else { return configured };
    let mut limit = m.ceiling();
    if limit <= 0 {
        return configured;
    }
    // Only the trailing run of points near the ceiling counts.
    if i32::from(m.pressure[8]) + 100 >= limit && i32::from(m.pressure[9]) + 100 >= limit {
        limit -= 500;
    }
    limit.min(configured).max(1)
}
