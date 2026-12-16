//! Evaluate admitted stages on the brew owner. Check global exits first,
//! then allow at most one transition on each observation.
use super::{
    ABORT, ACTUAL, ADVANCE, CUP_WEIGHT, DRIVE, Exit, FINISH, FLOW, FROM_STAGE, HOLD, LITERAL,
    PRESSURE, PREVIOUS, Program, SHOT_WATER, STAGE_TIME, STAGE_WATER, Stage, TIME,
};
use crate::pump::{Model, coffee_pump_flow_model_predict};
#[cfg(not(target_arch = "xtensa"))]
use core::mem::MaybeUninit;
use core::mem::offset_of;

pub(crate) mod tracking;
pub(crate) const SHOT_TIME: u32 = 2;
const MAX_AGE: u64 = 500_000;

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Observation {
    pub(crate) now: u64,
    pub(crate) sampled: u64,
    pub(crate) pressure: f32,
    pub(crate) water: f32,
    pub(crate) flow: f32,
    pub(crate) weight: f32,
    pub(crate) drive: f32,
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
pub struct State {
    pub(crate) shot: u64,
    pub(crate) start: u64,
    sampled: u64,
    pub(crate) scale_at: u64,
    pub(crate) water: f32,
    last_flow: f32,
    entry: [f32; 16],
    duration: [u64; 16],
    counted: f32,
    completed: u8,
    seed: u8,
    filling: u8,
    anchor: f32,
    target: f32,
    pub(crate) drive: f32,
    pressure: f32,
    pressure_at: u64,
    pub(crate) generation: u32,
    pub(crate) stage: u8,
    pub(crate) terminal: u8,
    pub(crate) off: u8,
    pub(crate) unavailable: u8,
}

#[derive(Default)]
#[repr(C)]
pub struct Decision {
    pub(crate) target: f32,
    pub(crate) prior: f32,
    pub(crate) stage: u8,
    pub(crate) exited: u8,
    pub(crate) from: u8,
    pub(crate) rule: u8,
    pub(crate) action: u8,
    pub(crate) global: u8,
}

const _: () = {
    assert!(size_of::<State>() == 272);
    assert!(size_of::<Observation>() == 40);
    assert!(size_of::<Decision>() == 16);
    assert!(offset_of!(State, completed) == 236);
    assert!(offset_of!(State, anchor) == 240);
    assert!(offset_of!(State, pressure_at) == 256);
    assert!(offset_of!(State, stage) == 268);
};

pub(crate) fn seconds(from: u64, to: u64) -> f32 {
    to.saturating_sub(from) as f32 / 1_000_000.0
}

impl Exit {
    fn matches(&self, value: f32) -> bool {
        value.is_finite()
            && match self.comparator {
                0 => value >= self.value,
                1 => value <= self.value,
                2 => value > self.value,
                3 => value < self.value,
                _ => false,
            }
    }
}

impl Stage {
    fn actual(&self, o: &Observation) -> f32 {
        match self.pump {
            DRIVE => o.drive,
            FLOW => o.water,
            PRESSURE => o.pressure,
            _ => 0.0,
        }
    }
    fn curve(&self, anchor: f32, position: f32) -> f32 {
        // The native curve starts at the anchor for an unavailable axis.
        let fraction = position / self.span;
        let fraction = if fraction.is_nan() {
            0.0
        } else {
            fraction.clamp(0.0, 1.0)
        };
        let fraction = match self.curve {
            2 => {
                let remain = 1.0 - fraction;
                1.0 - remain * remain
            }
            3 => fraction * fraction * (3.0 - 2.0 * fraction),
            _ => fraction,
        };
        anchor + (self.end - anchor) * fraction
    }
}

// None means the deadline has passed or the required flow overflowed.
// Only this case needs a full-drive prediction from the calibrated pump.
fn time_target(done: &mut u8, goal: f32, duration: f32, elapsed: f32, grams: f32) -> Option<f32> {
    if *done != 0 {
        return Some(0.0);
    }
    if !grams.is_finite() {
        return Some(goal / duration);
    }
    let left = goal - grams;
    if left <= 0.0 {
        *done = 1;
        return Some(0.0);
    }
    let remaining = duration - elapsed;
    if remaining > 0.0 {
        let required = left / remaining;
        if required.is_finite() {
            return Some(required);
        }
    }
    None
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_profile_time_target(
    done: &mut u8,
    goal: f32,
    duration: f32,
    elapsed: f32,
    grams: f32,
    out: &mut MaybeUninit<f32>,
) -> bool {
    let Some(value) = time_target(done, goal, duration, elapsed, grams) else {
        return false;
    };
    out.write(value);
    true
}

struct Calibration<'a> {
    model: &'a Model,
    pressure: f32,
    exponent: f32,
    coefficient: f32,
}

impl State {
    pub(crate) fn value(&self, o: &Observation, axis: u32, from: u32) -> f32 {
        match axis {
            STAGE_TIME => seconds(self.start, o.now),
            SHOT_TIME => seconds(self.shot, o.now),
            STAGE_WATER => self
                .entry
                .get(self.stage as usize)
                .map_or(f32::NAN, |x| self.water - x),
            SHOT_WATER => self.water,
            FROM_STAGE if from <= u32::from(self.stage) => self
                .entry
                .get(from as usize)
                .map_or(f32::NAN, |x| self.water - x),
            6 => o.pressure,
            7 => o.water,
            CUP_WEIGHT => o.weight,
            9 => o.flow,
            _ => f32::NAN,
        }
    }

    fn enter(&mut self, p: &Program, o: &Observation) -> Option<()> {
        let index = self.stage as usize;
        let stage = p.stages.get(index)?;
        self.start = o.now;
        *self.entry.get_mut(index)? = self.water;
        *self.duration.get_mut(index)? = 0;
        self.counted = 0.0;
        if stage.pump == TIME {
            let mask = p.scope.get(index)?;
            let mut total = 0u64;
            for (i, &duration) in self.duration.iter().take(index).enumerate() {
                if mask & (1 << i) != 0 {
                    total = total.wrapping_add(duration);
                }
            }
            self.counted = seconds(0, total);
            self.completed = 0;
        }
        self.anchor = match stage.source {
            ACTUAL => stage.actual(o),
            PREVIOUS => self.target,
            _ => stage.start,
        };
        self.seed = (stage.pump == PRESSURE
            && (index == 0 || p.stages.get(index - 1)?.pump != PRESSURE)) as u8;
        self.drive = o.drive;
        self.pressure_at = 0;
        self.filling = 0;
        Some(())
    }

    fn target(&mut self, stage: &Stage, o: &Observation, c: &Calibration) -> f32 {
        if stage.pump == TIME {
            let elapsed = self.counted + seconds(self.start, o.now);
            if let Some(value) = time_target(
                &mut self.completed,
                stage.end,
                stage.span,
                elapsed,
                o.weight,
            ) {
                return value;
            }
            let full = coffee_pump_flow_model_predict(
                Some(c.model),
                100.0,
                c.pressure,
                c.exponent,
                c.coefficient,
            );
            return if full.is_finite() {
                full
            } else {
                stage.end / stage.span
            };
        }
        if stage.curve == HOLD && stage.source == LITERAL {
            return stage.end;
        }
        if !self.anchor.is_finite() && stage.source == ACTUAL {
            self.anchor = stage.actual(o);
        }
        if !self.anchor.is_finite() {
            return f32::NAN;
        }
        if stage.curve == HOLD {
            return self.anchor;
        }
        stage.curve(self.anchor, self.value(o, stage.axis, 0))
    }

    fn integrate(&mut self, o: &Observation) {
        if o.sampled == self.sampled {
            return;
        }
        if o.sampled > self.sampled
            && self.sampled != 0
            && self.last_flow.is_finite()
            && o.water.is_finite()
            && o.sampled - self.sampled <= MAX_AGE
        {
            self.water += seconds(self.sampled, o.sampled) * (o.water + self.last_flow) * 0.5;
        }
        self.sampled = o.sampled;
        self.last_flow = o.water;
    }

    fn exit(&self, p: &Program, stage: &Stage, o: &Observation, d: &mut Decision) {
        for (global, rules, count) in [
            (true, &p.finish, p.finish_count),
            (false, &stage.exits, stage.count),
        ] {
            for (i, rule) in rules.iter().take(count as usize).enumerate() {
                if global && rule.axis == CUP_WEIGHT {
                    continue;
                }
                if rule.matches(self.value(o, rule.axis, rule.from)) {
                    d.exited = 1;
                    d.from = self.stage;
                    d.rule = i as u8;
                    d.action = rule.action as u8;
                    d.global = global as u8;
                    d.prior = self.target;
                    return;
                }
            }
        }
    }

    fn step(
        &mut self,
        p: &Program,
        o: &Observation,
        start: u64,
        c: &Calibration,
    ) -> Option<Decision> {
        if self.shot == 0 {
            self.shot = start;
            let entry = Observation { now: start, ..*o };
            self.enter(p, &entry)?;
            self.target = self.target(&p.stages[0], &entry, c);
        }
        let index = self.stage as usize;
        let stage = p.stages.get(index)?;
        self.integrate(o);
        let mut d = Decision {
            stage: self.stage,
            target: self.target,
            ..Decision::default()
        };
        if self.terminal != 0 {
            return Some(d);
        }
        self.exit(p, stage, o, &mut d);
        if d.exited != 0 {
            if u32::from(d.action) == ADVANCE && u32::from(self.stage) + 1 < p.count {
                *self.duration.get_mut(index)? = o.now.saturating_sub(self.start);
                self.stage += 1;
                self.enter(p, o)?;
            } else {
                if u32::from(d.action) == ADVANCE {
                    d.action = FINISH as u8;
                }
                self.terminal = d.action;
                return Some(d);
            }
        }
        self.target = self.target(p.stages.get(self.stage as usize)?, o, c);
        d.stage = self.stage;
        d.target = self.target;
        Some(d)
    }
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_profile_value(
    state: &State,
    input: &Observation,
    axis: u32,
    from: u32,
) -> f32 {
    state.value(input, axis, from)
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_profile_step(
    p: &Program,
    s: &mut State,
    o: &Observation,
    start: u64,
    model: &Model,
    pressure: f32,
    exponent: f32,
    coefficient: f32,
    out: &mut MaybeUninit<Decision>,
) {
    out.write(advance(
        p,
        s,
        o,
        start,
        model,
        pressure,
        exponent,
        coefficient,
    ));
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn advance(
    p: &Program,
    s: &mut State,
    o: &Observation,
    start: u64,
    model: &Model,
    pressure: f32,
    exponent: f32,
    coefficient: f32,
) -> Decision {
    let calibration = Calibration {
        model,
        pressure,
        exponent,
        coefficient,
    };
    s.step(p, o, start, &calibration).unwrap_or_else(|| {
        s.terminal = ABORT as u8;
        Decision {
            action: ABORT as u8,
            ..Decision::default()
        }
    })
}
