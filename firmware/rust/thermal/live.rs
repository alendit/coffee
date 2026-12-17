//! Live delayed-input model. Only the current temperature, heater and
//! water lags travel through the integration loop. The 320-slot history
//! remains in the brew owner's static storage.
use super::{CAPACITY, IDLE, INLET, expf, lrint, seconds};
use core::mem::MaybeUninit;
#[cfg(not(target_arch = "xtensa"))]
use core::mem::offset_of;

unsafe extern "C" {
    fn logf(x: f32) -> f32;
}

const STEP: u64 = 100_000;
const MAX_AGE: u64 = 500_000;
const SLOTS: usize = 320;

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
struct Slot {
    at: u64,
    heater: u16,
    water: u16,
    heater_valid: u8,
    water_valid: u8,
    #[cfg(not(target_arch = "xtensa"))]
    reserved: [u8; 2],
}

#[cfg_attr(not(target_arch = "xtensa"), repr(C))]
pub struct Model {
    history: [Slot; SLOTS],
    pub(crate) head: u16,
    pub(crate) len: u16,
    pub(crate) next: u64,
    pub(crate) updated: u64,
    pub(crate) sensor_at: u64,
    pub(crate) expires: u64,
    pub(crate) requested: u64,
    pub(crate) admission: u64,
    pub(crate) start: u64,
    pub(crate) end: u64,
    pub(crate) heater_delay: u32,
    pub(crate) heater_tau: u32,
    pub(crate) water_delay: u32,
    pub(crate) water_tau: u32,
    pub(crate) revision: u32,
    pub(crate) heater_lag: f32,
    pub(crate) water_lag: f32,
    pub(crate) temperature: f32,
    pub(crate) initial_heater: f32,
    pub(crate) initial_water: f32,
    pub(crate) planned_water: f32,
    pub(crate) projected: f32,
    pub(crate) gain: f32,
    pub(crate) target: f32,
    pub(crate) output: f32,
    pub(crate) time: f32,
    pub(crate) bloom: f32,
    pub(crate) previous_demand: f32,
    pub(crate) previous_duty: f32,
    pub(crate) base: f32,
    pub(crate) sensitivity: f32,
    pub(crate) recipe: [u8; 33],
    pub(crate) initialized: u8,
    #[cfg(not(target_arch = "xtensa"))]
    pub(crate) complete: u8,
    pub(crate) active: u8,
    pub(crate) loading: u8,
    pub(crate) latched: u8,
    pub(crate) previous_valid: u8,
    pub(crate) preinfusion: u8,
    pub(crate) cached: u8,
    pub(crate) configured: u8,
    pub(crate) learned: u8,
}

#[cfg(not(target_arch = "xtensa"))]
const _: () = {
    assert!(size_of::<Slot>() == 16);
    assert!(size_of::<Model>() == 5320);
    assert!(offset_of!(Model, next) == 5128);
    assert!(offset_of!(Model, heater_delay) == 5192);
    assert!(offset_of!(Model, heater_lag) == 5212);
    assert!(offset_of!(Model, recipe) == 5276);
    assert!(offset_of!(Model, initialized) == 5309);
};

struct Step {
    heater: f32,
    water: f32,
    temperature: f32,
}

#[derive(Copy, Clone)]
struct Bloom {
    start: u64,
    end: u64,
}

impl Slot {
    fn value(&self, heater: bool) -> Option<f32> {
        let (valid, value) = if heater {
            (self.heater_valid, self.heater)
        } else {
            (self.water_valid, self.water)
        };
        (valid != 0).then(|| f32::from(value) / 1000.0)
    }
}

impl Model {
    #[cfg(any(
        target_arch = "xtensa",
        feature = "brew-host",
        feature = "machine-host"
    ))]
    // Model and its fixed history contain only integers and floats.
    pub(crate) const EMPTY: Self = unsafe { core::mem::zeroed() };

    fn slot(&self, offset: usize) -> &Slot {
        &self.history[(self.head as usize + offset) % SLOTS]
    }

    fn interpolate(&self, at: u64, heater: bool) -> Option<f32> {
        if self.len == 0 {
            return None;
        }
        let first = self.slot(0);
        if at <= first.at {
            return first.value(heater);
        }
        let mut low = 1;
        let mut high = self.len as usize;
        while low < high {
            let mid = low + (high - low) / 2;
            if self.slot(mid).at < at {
                low = mid + 1;
            } else {
                high = mid;
            }
        }
        let upper = low.min(self.len as usize - 1);
        let b = self.slot(upper);
        if at >= b.at || upper == 0 {
            return b.value(heater);
        }
        let a = self.slot(upper - 1);
        if b.at <= a.at || at < a.at {
            return None;
        }
        let before = a.value(heater)?;
        let after = b.value(heater)?;
        let fraction = (at - a.at) as f32 / (b.at - a.at) as f32;
        Some(before + (after - before) * fraction)
    }

    fn push(&mut self, at: u64, heater: f32, water: f32, heater_valid: bool, water_valid: bool) {
        if at == 0 || (self.len != 0 && at <= self.slot(self.len as usize - 1).at) {
            return;
        }
        let index = (self.head as usize + self.len as usize) % SLOTS;
        if self.len as usize >= SLOTS {
            self.head = ((self.head as usize + 1) % SLOTS) as u16;
        } else {
            self.len += 1;
        }
        let s = &mut self.history[index];
        s.at = at;
        // Round the already quantized f32 products using the same rounding
        // mode as the fit code. Widening a finite f32 to f64 is exact.
        s.heater = unsafe { lrint(f64::from(heater.clamp(0.0, 1.0) * 1000.0)) } as u16;
        s.water = unsafe { lrint(f64::from(water.clamp(0.0, 65.535) * 1000.0)) } as u16;
        s.heater_valid = heater_valid as u8;
        s.water_valid = water_valid as u8;
    }

    fn sample(&mut self, now: u64, heater: f32, water: f32, heater_valid: bool, water_valid: bool) {
        if self.len == 0 {
            self.push(now, heater, water, heater_valid, water_valid);
            self.next = now.wrapping_add(STEP);
            return;
        }
        if self.next == 0 {
            self.next = self.slot(self.len as usize - 1).at.wrapping_add(STEP);
        }
        // A gap longer than MAX_AGE resets the history before sampling.
        while now >= self.next {
            self.push(self.next, heater, water, heater_valid, water_valid);
            let Some(next) = self.next.checked_add(STEP) else {
                self.next = 0;
                break;
            };
            self.next = next;
        }
    }

    fn planned(&self, at: u64, bloom: Bloom) -> f32 {
        if self.active == 0
            || (bloom.start != 0 && at >= bloom.start && (bloom.end == 0 || at < bloom.end))
        {
            return 0.0;
        }
        let planned = if self.planned_water > 0.0 {
            self.planned_water
        } else {
            1.3
        };
        if self.loading != 0 {
            return planned;
        }
        if self.start == 0 {
            return if self.preinfusion != 0 { planned } else { 0.0 };
        }
        if at < self.start || (self.end != 0 && at >= self.end) {
            return 0.0;
        }
        planned
    }

    fn initial(&self) -> Step {
        Step {
            heater: self.heater_lag,
            water: self.water_lag,
            temperature: self.temperature,
        }
    }

    fn advance(&self, state: &mut Step, at: u64, dt_us: u64, future: Option<(u64, Bloom)>) -> f32 {
        let heater_at = at.saturating_sub(u64::from(self.heater_delay));
        let water_at = at.saturating_sub(u64::from(self.water_delay));
        let heater = self
            .interpolate(heater_at, true)
            .unwrap_or(self.initial_heater);
        let water = match future {
            Some((now, bloom)) if water_at > now => self.planned(water_at, bloom),
            None if self.len == 0 => self.initial_water,
            _ => self.interpolate(water_at, false).unwrap_or(0.0),
        };
        let dt = seconds(dt_us);
        let ha = unsafe { expf(-dt * 1_000_000.0 / self.heater_tau as f32) };
        let wa = unsafe { expf(-dt * 1_000_000.0 / self.water_tau as f32) };
        state.heater = ha * state.heater + (1.0 - ha) * heater;
        state.water = wa * state.water + (1.0 - wa) * water;
        let cooling = unsafe { expf(-4.18 / CAPACITY * state.water * dt) };
        let heat = self.gain * (state.heater - IDLE) * dt;
        state.temperature = INLET + (state.temperature - INLET) * cooling + heat;
        cooling
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_update(
    m: &mut Model,
    now: u64,
    sensor_at: u64,
    temperature: f32,
    heater: f32,
    water: f32,
    heater_valid: bool,
    water_valid: bool,
) {
    update(
        m,
        now,
        sensor_at,
        temperature,
        heater,
        water,
        heater_valid,
        water_valid,
    )
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn update(
    m: &mut Model,
    now: u64,
    sensor_at: u64,
    temperature: f32,
    heater: f32,
    water: f32,
    heater_valid: bool,
    water_valid: bool,
) {
    if now == 0
        || sensor_at == 0
        || sensor_at > now
        || now - sensor_at > MAX_AGE
        || !temperature.is_finite()
    {
        return;
    }
    if m.initialized == 0 || now.saturating_sub(m.updated) > MAX_AGE {
        if m.initialized != 0 {
            m.head = 0;
            m.len = 0;
            m.cached = 0;
        }
        m.temperature = temperature;
        m.heater_lag = heater;
        m.water_lag = water;
        m.initial_heater = heater;
        m.initial_water = water;
        m.updated = now;
        m.sensor_at = sensor_at;
        m.next = now.wrapping_add(STEP);
        m.initialized = 1;
        m.sample(now, heater, water, heater_valid, water_valid);
    } else if now > m.updated {
        let mut cursor = m.updated;
        let mut state = m.initial();
        while cursor < now {
            let dt_us = (now - cursor).min(STEP);
            cursor += dt_us;
            m.advance(&mut state, cursor, dt_us, None);
        }
        m.temperature = state.temperature;
        m.heater_lag = state.heater;
        m.water_lag = state.water;
        m.updated = now;
        m.sample(now, heater, water, heater_valid, water_valid);
    }
    if sensor_at > m.sensor_at {
        m.temperature = temperature;
        m.sensor_at = sensor_at;
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_history_value(
    m: &Model,
    at: u64,
    heater: bool,
    fallback: f32,
    out: &mut MaybeUninit<f32>,
) -> bool {
    if m.len == 0 {
        return false;
    }
    let value = m.interpolate(at, heater);
    out.write(value.unwrap_or(fallback));
    value.is_some()
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_coast(
    model: Option<&Model>,
    now: u64,
    peak: Option<&mut MaybeUninit<f32>>,
    end: Option<&mut MaybeUninit<f32>>,
) -> bool {
    let (Some(m), Some(peak)) = (model, peak) else {
        return false;
    };
    if let Some(value) = coast(m, now, end) {
        peak.write(value);
        return true;
    }
    false
}

pub(crate) fn coast(m: &Model, now: u64, end: Option<&mut MaybeUninit<f32>>) -> Option<f32> {
    let horizon = u64::from(m.heater_delay);
    if m.initialized == 0
        || m.configured == 0
        || now == 0
        || horizon > 30_000_000
        || m.heater_tau == 0
        || !m.temperature.is_finite()
        || !m.heater_lag.is_finite()
        || !m.gain.is_finite()
        || m.gain <= 0.0
        || m.len == 0
        || now < horizon
        || m.slot(0).at > now - horizon
    {
        return None;
    }
    let last = m.slot(m.len as usize - 1).at;
    if now < last || now - last > 2 * STEP {
        return None;
    }
    let mut temperature = m.temperature;
    let mut highest = temperature;
    let mut lag = m.heater_lag;
    let mut elapsed = 0;
    while elapsed < horizon {
        let dt = (horizon - elapsed).min(STEP);
        elapsed += dt;
        let heater = m.interpolate(now - horizon + elapsed, true)?;
        let alpha = unsafe { expf(-(dt as f32) / m.heater_tau as f32) };
        lag = alpha * lag + (1.0 - alpha) * heater;
        temperature += m.gain * (lag - IDLE) * seconds(dt);
        if !temperature.is_finite() || !lag.is_finite() {
            return None;
        }
        if temperature > highest {
            highest = temperature;
        }
    }
    if let Some(end) = end {
        end.write(temperature);
    }
    if lag > IDLE {
        let ratio = lag / IDLE;
        let tail = m.gain
            * seconds(u64::from(m.heater_tau))
            * (lag - IDLE - IDLE * unsafe { logf(ratio) });
        let future = temperature + tail;
        if !future.is_finite() {
            return None;
        }
        if future > highest {
            highest = future;
        }
    }
    Some(highest)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_project(
    model: Option<&mut Model>,
    now: u64,
    start: u64,
    end: u64,
) -> f32 {
    let Some(m) = model else { return f32::NAN };
    project(m, now, start, end)
}

pub(crate) fn project(m: &mut Model, now: u64, start: u64, end: u64) -> f32 {
    if m.initialized == 0 || now == 0 {
        return f32::NAN;
    }
    if m.cached != 0 && now < m.expires {
        return m.projected + m.sensitivity * (m.temperature - m.base);
    }
    let mut state = m.initial();
    let mut sensitivity = 1.0;
    let horizon = u64::from(m.heater_delay);
    let mut elapsed = 0;
    while elapsed < horizon {
        let dt = (horizon - elapsed).min(STEP);
        elapsed += dt;
        sensitivity *= m.advance(
            &mut state,
            now.wrapping_add(elapsed),
            dt,
            Some((now, Bloom { start, end })),
        );
    }
    m.projected = state.temperature;
    m.base = m.temperature;
    m.sensitivity = sensitivity;
    m.cached = 1;
    m.expires = now.wrapping_add(STEP);
    state.temperature
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_feedforward(
    model: Option<&Model>,
    now: u64,
    start: u64,
    end: u64,
) -> f32 {
    let Some(m) = model else { return 0.0 };
    feedforward(m, now, start, end)
}

pub(crate) fn feedforward(m: &Model, now: u64, start: u64, end: u64) -> f32 {
    if m.active == 0 || !m.target.is_finite() || m.gain <= 0.0 {
        return 0.0;
    }
    let (heater, water) = (u64::from(m.heater_delay), u64::from(m.water_delay));
    let at = if heater >= water {
        now.wrapping_add(heater - water)
    } else {
        now.saturating_sub(water - heater)
    };
    let past = if heater < water && at < now {
        m.interpolate(at, false)
    } else {
        None
    };
    let flow = past.unwrap_or_else(|| m.planned(at, Bloom { start, end }));
    let demand = 4.18 * (m.target - INLET).max(0.0) * flow / (CAPACITY * m.gain);
    if demand.is_finite() && demand > 0.0 {
        demand
    } else {
        0.0
    }
}
