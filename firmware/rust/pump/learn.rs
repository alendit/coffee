//! Shot-local pump learning. Pressure and drive use separate bounded
//! histories. All 21 candidate delays must admit an observation before
//! any QR accumulator changes.
use super::{Error, Model, Settings};
use core::mem::MaybeUninit;

unsafe extern "C" {
    fn logf(x: f32) -> f32;
    fn hypotf(x: f32, y: f32) -> f32;
}

const HOLD: u64 = 150_000;
const GAP: u64 = 300_000;
const LEARNING_PERIOD: u64 = 500_000;
const AVERAGING_LEAD: u64 = 500_000;
const DELAYS: usize = 21;

#[derive(Copy, Clone, Default)]
#[repr(C)]
pub struct Learning {
    pub(super) valid: u8,
    pub(super) independent: u32,
    pub(super) observations: u32,
    pub(super) shots: u32,
    pub(super) delay: u16,
    pub(super) exponent: f32,
    pub(super) coefficient: f32,
    pub(super) nn: f32,
    pub(super) nk: f32,
    pub(super) kk: f32,
    pub(super) evidence: [f32; DELAYS],
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
pub(super) struct Fit {
    observations: u32,
    moments: [[f32; 6]; DELAYS],
}

#[repr(C)]
struct Prediction {
    at: u64,
    flow: f32,
    pressure: i32,
}

#[repr(C)]
struct Pressure {
    at: u64,
    pressure: i32,
    eligible: u8,
    blocked: u8,
}

#[repr(C)]
pub struct Learner {
    history: [Prediction; 64],
    pressures: [Pressure; 96],
    pub(super) candidate: Learning,
    pub(super) fit: Fit,
    next: u8,
    len: u8,
    pressure_next: u8,
    pressure_len: u8,
    last_history: u64,
    last_pressure: u64,
    last_observation: u64,
    last_update: u64,
    scale_seq: u32,
    pressure_seq: u32,
    generation: u32,
    epoch: u32,
    revision: u32,
    pub(super) updated: u8,
    valid: u8,
}

const _: () = {
    assert!(size_of::<Settings>() == 28);
    assert!(size_of::<Learning>() == 124);
    assert!(size_of::<Fit>() == 508);
    assert!(size_of::<Learner>() == 3256);
    assert!(core::mem::offset_of!(Learner, next) == 3192);
    assert!(core::mem::offset_of!(Learner, last_history) == 3200);
    assert!(size_of::<Error>() == 16);
};

impl Learning {
    pub(super) fn valid(&self) -> bool {
        if self.valid != 1
            || !(0.1..=10.0).contains(&self.exponent)
            || !(0.0..=2.0).contains(&self.coefficient)
            || self.delay > 5000
            || self.nn <= 0.0
            || self.nn > 100.0
            || self.kk <= 0.0
            || self.kk > 4.0
        {
            return false;
        }
        let det = self.nn * self.kk - self.nk * self.nk;
        det.is_finite()
            && det >= -0.00001
            && self.evidence.iter().all(|v| (-32.0..=0.0001).contains(v))
    }
    pub(super) fn revise(&mut self, old: &Settings, new: &Settings) {
        if !self.valid() {
            // Fixed-size numeric state. Drop stale statistics before installing
            // the prior for the new settings.
            *self = Self::default();
            self.configure(new);
            return;
        }
        if (old.exponent - new.exponent).abs() > 0.0001
            || (old.coefficient - new.coefficient).abs() > 0.0001
        {
            self.nn = 4.0;
            self.nk = 0.0;
            self.kk = 0.25;
        }
        if old.delay != new.delay {
            self.evidence = [0.0; DELAYS];
            self.observations = 0;
        }
        self.exponent = new.exponent;
        self.coefficient = new.coefficient;
        self.delay = new.delay;
    }

    pub(super) fn configure(&mut self, settings: &Settings) {
        self.valid = 1;
        self.delay = settings.delay;
        self.exponent = settings.exponent;
        self.coefficient = settings.coefficient;
        self.nn = 4.0;
        self.kk = 0.25;
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_settings_valid(s: Option<&Settings>) -> bool {
    s.is_some_and(Settings::valid)
}
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_learning_state_valid(s: Option<&Learning>) -> bool {
    s.is_some_and(Learning::valid)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_learning_state_default(
    s: Option<&Settings>,
    out: Option<&mut MaybeUninit<Learning>>,
) {
    if let (Some(s), Some(out)) = (s, out) {
        // Both learning buffers contain only numbers and arrays of numbers.
        let prior = unsafe {
            out.as_mut_ptr().write_bytes(0, 1);
            out.assume_init_mut()
        };
        prior.configure(s);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_learner_reset(
    out: Option<&mut MaybeUninit<Learner>>,
    revision: u32,
    generation: u32,
    epoch: u32,
    prior: Option<&Learning>,
    s: Option<&Settings>,
) {
    let Some(out) = out else { return };
    let learner = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    learner.reset(revision, generation, epoch, prior, s);
}

impl Learner {
    pub(super) fn reset(
        &mut self,
        revision: u32,
        generation: u32,
        epoch: u32,
        prior: Option<&Learning>,
        s: Option<&Settings>,
    ) {
        // Reset the owner's bounded history in place, never via a stack copy.
        unsafe {
            core::ptr::write_bytes(self, 0, 1);
        }
        if let Some(prior) = prior.filter(|p| p.valid()) {
            self.candidate = *prior;
        } else if let Some(s) = s {
            self.candidate.configure(s);
        }
        self.context(revision, generation, epoch);
    }
}

impl Learner {
    fn context(&mut self, revision: u32, generation: u32, epoch: u32) {
        self.revision = revision;
        self.generation = generation;
        self.epoch = epoch;
        self.valid = 1;
    }
    fn matches(&self, revision: u32, generation: u32, epoch: u32) -> bool {
        self.valid != 0
            && self.revision == revision
            && self.generation == generation
            && self.epoch == epoch
    }
    fn clear(&mut self, revision: u32, generation: u32, epoch: u32) {
        // Keep the candidate and all per-shot QR statistics in place.
        self.next = 0;
        self.len = 0;
        self.pressure_next = 0;
        self.pressure_len = 0;
        self.last_history = 0;
        self.last_pressure = 0;
        self.last_observation = 0;
        self.last_update = 0;
        self.scale_seq = 0;
        self.pressure_seq = 0;
        self.context(revision, generation, epoch);
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_learner_clear_history(
    l: Option<&mut Learner>,
    revision: u32,
    generation: u32,
    epoch: u32,
) {
    if let Some(l) = l {
        l.clear(revision, generation, epoch);
    }
}

fn interrupted(at: u64, previous: u64) -> bool {
    previous != 0 && (at <= previous || at - previous > 500_000)
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_learner_record_prediction(
    l: Option<&mut Learner>,
    flow: f32,
    pressure: i32,
    at: u64,
    seq: u32,
    revision: u32,
    generation: u32,
    epoch: u32,
    valid: bool,
    ramp: bool,
    excluded: bool,
) -> bool {
    let Some(l) = l else { return false };
    if !valid || at == 0 || !flow.is_finite() || flow < 0.0 || pressure < 0 {
        l.clear(revision, generation, epoch);
        return false;
    }
    let same = l.matches(revision, generation, epoch);
    if same && ((seq != 0 && seq == l.pressure_seq) || at == l.last_pressure) {
        return false;
    }
    if !same || interrupted(at, l.last_pressure) {
        l.clear(revision, generation, epoch);
    }
    if seq != 0 {
        l.pressure_seq = seq;
    }
    l.last_pressure = at;
    let Some(slot) = l.pressures.get_mut(l.pressure_next as usize) else {
        return false;
    };
    slot.at = at;
    slot.pressure = pressure;
    slot.eligible = ramp as u8;
    slot.blocked = excluded as u8;
    l.pressure_next = (l.pressure_next + 1) % 96;
    if l.pressure_len < 96 {
        l.pressure_len += 1;
    }
    if !ramp || excluded || (l.last_history != 0 && at.wrapping_sub(l.last_history) < 100_000) {
        return false;
    }
    let Some(slot) = l.history.get_mut(l.next as usize) else {
        return false;
    };
    *slot = Prediction { at, flow, pressure };
    l.next = (l.next + 1) % 64;
    if l.len < 64 {
        l.len += 1;
    }
    l.last_history = at;
    true
}

// Iterate oldest to newest without copying either ring onto the caller's stack.
fn samples<T, const N: usize>(ring: &[T; N], next: u8, len: u8) -> impl Iterator<Item = &T> {
    let count = (len as usize).min(N);
    let first = next as usize + N - count;
    (0..count).map(move |i| &ring[(first + i) % N])
}

trait Timed {
    fn at(&self) -> u64;
}
impl Timed for Prediction {
    fn at(&self) -> u64 {
        self.at
    }
}
impl Timed for Pressure {
    fn at(&self) -> u64 {
        self.at
    }
}

fn bracket<'a, T: Timed + 'a>(
    samples: impl Iterator<Item = &'a T>,
    at: u64,
) -> Option<(&'a T, Option<&'a T>)> {
    let mut before = None;
    let mut after = None;
    for sample in samples {
        if sample.at() <= at {
            before = Some(sample);
        }
        if sample.at() >= at {
            after = Some(sample);
            break;
        }
    }
    Some((before?, after))
}

impl Pressure {
    fn eligible(&self) -> bool {
        self.eligible != 0 && self.blocked == 0
    }
}

#[derive(Default)]
struct Lookup {
    flow: Option<f32>,
    pressure: Option<f32>,
    valid: bool,
}

impl Learner {
    fn pressure_samples(&self) -> impl Iterator<Item = &Pressure> {
        samples(&self.pressures, self.pressure_next, self.pressure_len)
    }
    fn eligible(&self, at: u64) -> bool {
        let Some((before, after)) = bracket(self.pressure_samples(), at) else {
            return false;
        };
        before.eligible() && after.is_none_or(Pressure::eligible)
    }
    fn pressure(&self, at: u64) -> Option<f32> {
        let (before, after) = bracket(self.pressure_samples(), at)?;
        let value = before.pressure as f32;
        let Some(after) = after else {
            return (at - before.at <= HOLD).then_some(value);
        };
        let span = after.at - before.at;
        if span == 0 {
            return Some(value);
        }
        if span > GAP {
            return None;
        }
        let fraction = (at - before.at) as f32 / span as f32;
        Some(value + fraction * after.pressure.wrapping_sub(before.pressure) as f32)
    }

    fn clear_window(&self, from: u64, to: u64, limit: i32) -> bool {
        if from > to || !self.eligible(from) || !self.eligible(to) {
            return false;
        }
        let (Some(a), Some(b)) = (self.pressure(from), self.pressure(to)) else {
            return false;
        };
        if limit > 0 && (a >= limit as f32 || b >= limit as f32) {
            return false;
        }
        let mut previous: Option<u64> = None;
        for p in self.pressure_samples() {
            if previous
                .is_some_and(|last| p.at > from && last < to && p.at.wrapping_sub(last) > GAP)
            {
                return false;
            }
            previous = Some(p.at);
            if (from..=to).contains(&p.at) && (!p.eligible() || (limit > 0 && p.pressure >= limit))
            {
                return false;
            }
        }
        true
    }

    fn lookup(&self, at: u64) -> Lookup {
        let Some((before, after)) = bracket(samples(&self.history, self.next, self.len), at) else {
            return Lookup::default();
        };
        let Some(after) = after else {
            if at - before.at > HOLD {
                return Lookup::default();
            }
            let pressure = self.pressure(at);
            return Lookup {
                flow: Some(before.flow),
                pressure,
                valid: pressure.is_some() && self.clear_window(before.at, at, 0),
            };
        };
        let span = after.at - before.at;
        if span == 0 {
            return Lookup {
                flow: Some(before.flow),
                pressure: Some(before.pressure as f32),
                valid: self.clear_window(at, at, 0),
            };
        }
        if span > GAP || !self.clear_window(before.at, after.at, 0) {
            return Lookup::default();
        }
        let fraction = (at - before.at) as f32 / span as f32;
        Lookup {
            flow: Some(before.flow + fraction * (after.flow - before.flow)),
            pressure: Some(
                before.pressure as f32
                    + fraction * after.pressure.wrapping_sub(before.pressure) as f32,
            ),
            valid: true,
        }
    }

    fn delayed(&self, received: u64, delay: u64, minimum: u64, limit: i32) -> Option<(f32, f32)> {
        let source = received.checked_sub(delay)?;
        if source < minimum
            || !self.clear_window(source.checked_sub(AVERAGING_LEAD)?, received, limit)
        {
            return None;
        }
        let data = self.lookup(source);
        if !data.valid {
            return None;
        }
        Some((data.flow?, data.pressure?))
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_pressure_at(
    l: Option<&Learner>,
    at: u64,
    out: Option<&mut MaybeUninit<f32>>,
) -> bool {
    let (Some(out), Some(value)) = (out, l.and_then(|l| l.pressure(at))) else {
        return false;
    };
    out.write(value);
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_pressure_window_clear(
    l: Option<&Learner>,
    from: u64,
    to: u64,
    limit: i32,
) -> bool {
    l.is_some_and(|l| l.clear_window(from, to, limit))
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_history_at(
    l: Option<&Learner>,
    at: u64,
    flow: Option<&mut MaybeUninit<f32>>,
    pressure: Option<&mut MaybeUninit<f32>>,
) -> bool {
    let (Some(l), Some(flow), Some(pressure)) = (l, flow, pressure) else {
        return false;
    };
    // Keep the original partial output contract for a blocked window.
    let result = l.lookup(at);
    if let Some(value) = result.flow {
        flow.write(value);
    }
    if let Some(value) = result.pressure {
        pressure.write(value);
    }
    result.valid
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_error_observe(
    error: Option<&mut Error>,
    history: Option<&Learner>,
    model: Option<&Model>,
    settings: Option<&Settings>,
    prior: Option<&Learning>,
    observed: f32,
    received: u64,
    minimum: u64,
    limit: i32,
) -> bool {
    let (Some(e), Some(l), Some(m), Some(s)) = (error, history, model, settings) else {
        return false;
    };
    if !observed.is_finite()
        || observed <= 0.05
        || observed > 10.0
        || received == 0
        || (e.received != 0 && received.saturating_sub(e.received) < LEARNING_PERIOD)
    {
        return false;
    }
    let Some((free, pressure)) = l.delayed(received, u64::from(s.delay) * 1000, minimum, limit)
    else {
        return false;
    };
    let maximum = m.flow_at(100.0);
    if free <= 0.0 || !maximum.is_finite() || maximum <= 0.0 {
        return false;
    }
    let x = unsafe { logf(free / maximum) };
    let z = -pressure / 1000.0;
    let obs = unsafe { logf(observed / maximum) } - (s.exponent * x + s.coefficient * z);
    let noise = s.noise * s.noise;
    let mut variance = 0.15 * 0.15;
    if e.received == 0 {
        if let Some(p) = prior.filter(|p| p.valid != 0) {
            let cov = x * x * p.nn + 2.0 * x * z * p.nk + z * z * p.kk;
            if cov > 0.0 {
                variance += cov;
            }
        }
    } else {
        variance = e.variance + 0.05 * 0.05 * ((received - e.received) as f32 / 1_000_000.0);
    }
    if !obs.is_finite()
        || !variance.is_finite()
        || !noise.is_finite()
        || variance <= 0.0
        || noise <= 0.0
    {
        return false;
    }
    let gain = variance / (variance + noise);
    e.log_ratio += gain * (obs - e.log_ratio);
    e.variance = (noise / (variance + noise)) * variance;
    e.received = received;
    true
}
// Keep the triangular factor in its packed order. A Givens rotation
// eliminates one coordinate of the new row without allocating a matrix.
fn rotate(diagonal: &mut f32, incoming: f32) -> Option<(f32, f32)> {
    let norm = unsafe { hypotf(*diagonal, incoming) };
    if norm == 0.0 {
        return None;
    }
    let cos = *diagonal / norm;
    *diagonal = norm;
    Some((cos, incoming / norm))
}

fn project((cos, sin): (f32, f32), entry: &mut f32, incoming: &mut f32) {
    let previous = *entry;
    *entry = cos * previous + sin * *incoming;
    *incoming = -sin * previous + cos * *incoming;
}

fn accumulate([aa, ab, ay, bb, by, yy]: &mut [f32; 6], x: f32, mut z: f32, mut y: f32) {
    if let Some(first) = rotate(aa, x) {
        project(first, ab, &mut z);
        project(first, ay, &mut y);
    }
    if let Some(second) = rotate(bb, z) {
        project(second, by, &mut y);
    }
    let _ = rotate(yy, y);
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_pump_flow_learner_update(
    learner: Option<&mut Learner>,
    settings: Option<&Settings>,
    observed: f32,
    received: u64,
    minimum: u64,
    limit: i32,
    maximum: f32,
    revision: u32,
    generation: u32,
    epoch: u32,
    seq: u32,
    valid: bool,
    manual: bool,
) -> bool {
    let (Some(l), Some(s)) = (learner, settings.filter(|s| s.valid())) else {
        return false;
    };
    if !valid || manual || received == 0 || seq == 0 || !(0.0..=10.0).contains(&observed) {
        return false;
    }
    if !l.matches(revision, generation, epoch) || interrupted(received, l.last_observation) {
        l.clear(revision, generation, epoch);
    }
    if seq == l.scale_seq {
        return false;
    }
    l.scale_seq = seq;
    l.last_observation = received;
    if observed <= 0.05
        || !maximum.is_finite()
        || maximum <= 0.0
        || (l.last_update != 0 && received.saturating_sub(l.last_update) < LEARNING_PERIOD)
    {
        return false;
    }
    let y = unsafe { logf(observed / maximum) };
    let variance = s.noise * s.noise;
    if !y.is_finite() || !variance.is_finite() || variance <= 0.0 {
        return false;
    }
    // Gate the whole row set before touching any factor. This is the only
    // scratch buffer. The larger rolling histories stay in caller storage.
    let mut delayed = [(0.0, 0.0); DELAYS];
    for (index, row) in delayed.iter_mut().enumerate() {
        let Some((flow, pressure)) = l.delayed(received, index as u64 * 250_000, minimum, limit)
        else {
            return false;
        };
        if flow <= 0.0 || flow > maximum || pressure < 0.0 {
            return false;
        }
        let x = unsafe { logf(flow / maximum) };
        let z = -pressure / 1000.0;
        if !x.is_finite() || !z.is_finite() {
            return false;
        }
        *row = (x, z);
    }
    for (factor, &(x, z)) in l.fit.moments.iter_mut().zip(&delayed) {
        accumulate(factor, x, z, y);
    }
    l.fit.observations = l.fit.observations.wrapping_add(1);
    l.candidate.observations = l.candidate.observations.saturating_add(1);
    l.candidate.independent = l.candidate.independent.saturating_add(1);
    l.last_update = received;
    l.updated = 1;
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_pump_flow_learner_promote(
    learner: Option<&Learner>,
    settings: Option<&Settings>,
    out: Option<&mut MaybeUninit<Learning>>,
) -> bool {
    let (Some(l), Some(_), Some(out)) = (learner, settings, out) else {
        return false;
    };
    let Some(promoted) = l.promote() else {
        return false;
    };
    out.write(promoted);
    true
}

impl Learner {
    pub(super) fn promote(&self) -> Option<Learning> {
        if self.updated == 0 || !self.candidate.valid() {
            return None;
        }
        let mut promoted = self.candidate;
        promoted.shots = promoted.shots.saturating_add(1);
        Some(promoted)
    }
}
