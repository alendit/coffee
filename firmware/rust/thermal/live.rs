//! Live delayed-input model. Only the current temperature, heater and
//! water lags travel through the integration loop. The 320-slot history
//! remains in the brew owner's static storage.
use super::{CAPACITY, IDLE, INLET, expf, lrint, seconds};
use core::mem::{MaybeUninit, offset_of};

unsafe extern "C" {
    fn logf(x: f32) -> f32;
}

const STEP: u64 = 100_000;
const MAX_AGE: u64 = 500_000;
const SLOTS: usize = 320;

#[repr(C)]
struct Slot {
    at: u64,
    heater: u16,
    water: u16,
    heater_valid: u8,
    water_valid: u8,
    reserved: [u8; 2],
}

#[repr(C)]
pub struct Model {
    history: [Slot; SLOTS],
    head: u16,
    len: u16,
    next: u64,
    updated: u64,
    sensor_at: u64,
    expires: u64,
    requested: u64,
    admission: u64,
    start: u64,
    end: u64,
    heater_delay: u32,
    heater_tau: u32,
    water_delay: u32,
    water_tau: u32,
    revision: u32,
    heater_lag: f32,
    water_lag: f32,
    temperature: f32,
    initial_heater: f32,
    initial_water: f32,
    planned_water: f32,
    projected: f32,
    gain: f32,
    target: f32,
    output: f32,
    time: f32,
    bloom: f32,
    previous_demand: f32,
    previous_duty: f32,
    base: f32,
    sensitivity: f32,
    recipe: [u8; 33],
    initialized: u8,
    complete: u8,
    active: u8,
    loading: u8,
    latched: u8,
    previous_valid: u8,
    preinfusion: u8,
    cached: u8,
    configured: u8,
    learned: u8,
}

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
        return false;
    }
    let last = m.slot(m.len as usize - 1).at;
    if now < last || now - last > 2 * STEP {
        return false;
    }
    let mut temperature = m.temperature;
    let mut highest = temperature;
    let mut lag = m.heater_lag;
    let mut elapsed = 0;
    while elapsed < horizon {
        let dt = (horizon - elapsed).min(STEP);
        elapsed += dt;
        let Some(heater) = m.interpolate(now - horizon + elapsed, true) else {
            return false;
        };
        let alpha = unsafe { expf(-(dt as f32) / m.heater_tau as f32) };
        lag = alpha * lag + (1.0 - alpha) * heater;
        temperature += m.gain * (lag - IDLE) * seconds(dt);
        if !temperature.is_finite() || !lag.is_finite() {
            return false;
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
            return false;
        }
        if future > highest {
            highest = future;
        }
    }
    peak.write(highest);
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_project(
    model: Option<&mut Model>,
    now: u64,
    start: u64,
    end: u64,
) -> f32 {
    let Some(m) = model else { return f32::NAN };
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

#[unsafe(no_mangle)]
pub extern "C" fn coffee_thermal_feedforward(
    model: Option<&Model>,
    now: u64,
    start: u64,
    end: u64,
) -> f32 {
    let Some(m) = model else { return 0.0 };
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
