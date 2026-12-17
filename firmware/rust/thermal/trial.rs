//! Replay one delay candidate. Preserve f32 dynamics and accumulate
//! the least-squares system in f64 in the same order as the live trace.
#![forbid(unsafe_code)]
use super::{CAPACITY, History, IDLE, INLET, Workspace, expf, llround, lrint, seconds, sqrt};
use crate::snapshots::{ModelFit, ThermalSample};
const HEATER_TAU: f32 = 18.4408;
const WATER_TAU: f32 = 19.6286;
const WATER_DELAY: u64 = 7_344_000;
pub(crate) const ACCEPTED: u8 = 1;
pub(crate) const INSUFFICIENT: u8 = 2;
pub(crate) const MISSING: u8 = 3;
pub(crate) const DEGENERATE: u8 = 5;
pub(crate) const UNPHYSICAL: u8 = 6;

impl ThermalSample {
    fn heater(&self) -> Option<f32> {
        if self.heater_request_valid != 0
            && self.heater_owner_id != 0
            && (0..=1000).contains(&self.heater_request_permille)
        {
            Some(self.heater_request_permille as f32 / 1000.0)
        } else if self.heater_actual_valid != 0 && (0..=1000).contains(&self.heater_actual_permille)
        {
            Some(self.heater_actual_permille as f32 / 1000.0)
        } else {
            None
        }
    }
}

impl History {
    fn value(&self, heater: bool) -> Option<f32> {
        if heater {
            (self.heater_valid != 0).then_some(self.heater)
        } else {
            (self.water_valid != 0).then_some(self.water)
        }
    }
}

impl Workspace {
    fn push(&mut self, at: u64, heater: Option<f32>, water: Option<f32>) {
        let index = if self.len < 32 {
            let index = (self.head as usize + self.len as usize) % 32;
            self.len += 1;
            index
        } else {
            let head = self.head as usize % 32;
            self.head = ((head + 1) % 32) as u16;
            head
        };
        let slot = &mut self.history[index];
        slot.at = at;
        slot.heater = heater.unwrap_or(0.0);
        slot.heater_valid = heater.is_some() as u8;
        slot.water = water.unwrap_or(0.0);
        slot.water_valid = water.is_some() as u8;
    }

    fn interpolate(&self, at: u64, heater: bool) -> Option<f32> {
        if self.len == 0 {
            return None;
        }
        let mut before = self.history.get(self.head as usize)?;
        if at <= before.at {
            return before.value(heater);
        }
        for offset in 1..self.len.min(32) {
            let after = &self.history[(self.head as usize + offset as usize) % 32];
            if at <= after.at {
                let a = before.value(heater)?;
                let b = after.value(heater)?;
                let fraction = (at - before.at) as f32 / (after.at - before.at) as f32;
                return Some(a + (b - a) * fraction);
            }
            before = after;
        }
        before.value(heater)
    }

    fn update_inputs(&mut self, at: u64, heater: Option<f32>, water: Option<f32>) {
        let dt = seconds(at - self.last);
        if self.heater_initialized == 0 {
            if let Some(duty) = heater {
                self.response = duty;
                self.heater_initialized = 1;
            }
        } else if self.last != 0 {
            let delayed = if heater.is_none() || self.delay == 0 {
                heater
            } else {
                self.interpolate(at.saturating_sub(u64::from(self.delay) * 1000), true)
            };
            if let Some(duty) = delayed {
                let a = expf(-dt / HEATER_TAU);
                self.response = a * self.response + (1.0 - a) * duty;
            } else {
                self.missing = 1;
            }
        }
        if self.water_initialized == 0 {
            if let Some(flow) = water {
                self.lag = flow;
                self.water_initialized = 1;
            }
        } else if self.last != 0 {
            let delayed =
                water.and_then(|_| self.interpolate(at.saturating_sub(WATER_DELAY), false));
            if let Some(flow) = delayed {
                let a = expf(-dt / WATER_TAU);
                self.lag = a * self.lag + (1.0 - a) * flow;
            } else {
                self.missing = 1;
            }
        }
    }

    fn accumulate(&mut self, dt: f32, temp: f32) {
        let decay = expf(-dt / HEATER_TAU);
        let cooling = expf(-4.18 / CAPACITY * self.lag * dt);
        self.initial *= decay;
        self.base = INLET + (self.base - INLET) * cooling;
        self.gain_basis = self.gain_basis * cooling + (self.response - IDLE) * dt;
        self.heat_basis = self.heat_basis * cooling + self.initial * dt;
        let y = f64::from(temp - self.base);
        let a = f64::from(self.gain_basis);
        let b = f64::from(self.heat_basis);
        self.aa += a * a;
        self.ab += a * b;
        self.bb += b * b;
        self.ay += a * y;
        self.by += b * y;
        self.yy += y * y;
        self.support = self.support.wrapping_add(1);
        self.count = self.count.wrapping_add(1);
    }
}

pub(crate) fn observe(w: &mut Workspace, at: u64, s: &ThermalSample) {
    if at == 0 || !(1..=4).contains(&s.phase) {
        return;
    }
    if at <= w.last {
        w.invalid_time = 1;
        return;
    }
    let heater = s.heater();
    let water = (s.water_load_valid != 0 && s.water_load_milli_g_s >= 0)
        .then(|| s.water_load_milli_g_s as f32 / 1000.0);
    let sensor = s.sensor_temperature_valid != 0 && s.display_offset_valid != 0;
    let temp = s.sensor_temperature_milli_c as f32 / 1000.0;
    if s.lost_before != 0 || heater.is_none() || water.is_none() {
        w.missing = 1;
    }
    w.update_inputs(at, heater, water);
    w.last = at;
    if w.initialized == 0 && w.request != 0 && at >= w.request && sensor {
        w.base = temp;
        w.initial = 1.0;
        w.gain_basis = 0.0;
        w.heat_basis = 0.0;
        w.previous = at;
        w.initialized = 1;
    } else if w.initialized != 0 && at > w.previous {
        let elapsed = at - w.previous;
        if !sensor || heater.is_none() || water.is_none() {
            w.missing = 1;
        } else if elapsed > 2_000_000 {
            w.invalid_time = 1;
        } else {
            w.accumulate(seconds(elapsed), temp);
        }
        w.previous = at;
    }
    w.push(at, heater, water);
}

impl Workspace {
    fn solve(&self) -> Result<(u32, i32), u8> {
        if self.invalid_time != 0 || self.missing != 0 {
            return Err(MISSING);
        }
        if self.initialized == 0 || self.count <= 2 {
            return Err(INSUFFICIENT);
        }
        let count = f64::from(self.count);
        let det = self.aa * self.bb - self.ab * self.ab;
        if self.aa <= 0.0 || self.bb <= 0.0 || det <= f64::EPSILON * self.aa * self.bb * count {
            return Err(DEGENERATE);
        }
        let mut gain = (self.ay * self.bb - self.by * self.ab) / det;
        let mut pending = (self.by * self.aa - self.ay * self.ab) / det;
        if !gain.is_finite() || !pending.is_finite() || gain <= 0.0 {
            return Err(UNPHYSICAL);
        }
        // Refit on a physical duty boundary if the unconstrained optimum
        // puts the heater outside its permitted interval.
        let duty = pending / gain;
        let mut constrained = false;
        if (!duty.is_finite() || duty < 0.0) && pending <= 0.0 {
            gain = self.ay / self.aa;
            pending = 0.0;
            constrained = true;
        } else if (!duty.is_finite() || duty > 1.0) && pending > 0.0 {
            gain = (self.ay + self.by) / (self.aa + 2.0 * self.ab + self.bb);
            pending = gain;
            constrained = true;
        }
        if !gain.is_finite()
            || gain <= 0.0
            || gain > u32::MAX as f64 / 1e6
            || !(0.0..=1.0).contains(&(pending / gain))
        {
            return Err(UNPHYSICAL);
        }
        let mut residual = self.yy - 2.0 * gain * self.ay - 2.0 * pending * self.by
            + gain * gain * self.aa
            + 2.0 * gain * pending * self.ab
            + pending * pending * self.bb;
        if residual < 0.0 {
            residual = 0.0;
        }
        let rmse = sqrt(residual / count);
        if !rmse.is_finite() || rmse > i32::MAX as f64 / 1000.0 {
            return Err(UNPHYSICAL);
        }
        let degrees = count - if constrained { 1.0 } else { 2.0 };
        let measured = residual / degrees;
        let floor = 0.0005 * 0.0005 / 3.0;
        let variance = if measured > floor { measured } else { floor };
        let gain_variance = variance
            * if constrained {
                1.0 / self.aa
            } else {
                self.bb / det
            };
        let error = sqrt(gain_variance);
        if !error.is_finite() || gain <= 1.96 * error {
            return Err(DEGENERATE);
        }
        let micro = gain * 1e6;
        if !(1.0..=u32::MAX as f64).contains(&micro) {
            return Err(UNPHYSICAL);
        }
        // Preserve the model's distinct rounding rules for gain and RMSE.
        Ok((llround(micro) as u32, lrint(rmse * 1000.0) as i32))
    }
}

pub(crate) fn finish(w: &Workspace, fit: &mut ModelFit) -> bool {
    fit.heater_delay_ms = w.delay;
    fit.delay_grid_index = w.delay / 1000;
    fit.sample_count = w.count.into();
    fit.support_count = w.support;
    match w.solve() {
        Ok((gain, rmse)) => {
            fit.heater_gain_micro_c_s = gain;
            fit.rmse_milli_c = rmse;
            fit.reason = ACCEPTED;
            true
        }
        Err(reason) => {
            fit.reason = reason;
            false
        }
    }
}
