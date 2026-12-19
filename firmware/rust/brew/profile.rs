//! Admission of the fixed-size v2 recipe program. Only active stages
//! and rules are decoded. Time masks may refer only to completed stages.
pub(crate) mod stages;

pub(crate) const OFF: u32 = 0;
pub(crate) const DRIVE: u32 = 1;
pub(crate) const FLOW: u32 = 2;
pub(crate) const PRESSURE: u32 = 3;
pub(crate) const TIME: u32 = 4;
pub(crate) const LITERAL: u32 = 0;
const ACTUAL: u32 = 1;
const PREVIOUS: u32 = 2;
pub(crate) const HOLD: u32 = 0;
pub(crate) const STAGE_TIME: u32 = 1;
const STAGE_WATER: u32 = 3;
const SHOT_WATER: u32 = 4;
const FROM_STAGE: u32 = 5;
const CUP_WEIGHT: u32 = 8;
pub(crate) const ADVANCE: u32 = 1;
pub(crate) const FINISH: u32 = 2;
pub(crate) const ABORT: u32 = 3;

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Exit {
    pub(crate) axis: u32,
    pub(crate) comparator: u32,
    pub(crate) action: u32,
    from: u32,
    pub(crate) value: f32,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Stage {
    pub(crate) pump: u32,
    pub(crate) source: u32,
    pub(crate) curve: u32,
    pub(crate) axis: u32,
    pub(crate) limited: u32,
    pub(crate) count: u32,
    start: f32,
    pub(crate) end: f32,
    pub(crate) span: f32,
    pub(crate) limit: f32,
    pub(crate) temperature: f32,
    pub(crate) exits: [Exit; 6],
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Program {
    pub(crate) version: u32,
    pub(crate) count: u32,
    finish_count: u32,
    finish: [Exit; 6],
    pub(crate) stages: [Stage; 16],
    scope: [u16; 16],
}

const _: () = {
    assert!(size_of::<Exit>() == 20);
    assert!(size_of::<Stage>() == 164);
    assert!(size_of::<Program>() == 2788);
    assert!(core::mem::offset_of!(Program, scope) == 2756);
};

fn objective(pump: u32, value: f32) -> bool {
    value.is_finite()
        && value >= 0.0
        && match pump {
            OFF => value == 0.0,
            DRIVE => value <= 100.0,
            FLOW | TIME => true,
            PRESSURE => value <= 12.0,
            _ => false,
        }
}

impl Exit {
    fn valid(&self, count: u32, global: bool) -> bool {
        if !(1..=9).contains(&self.axis)
            || self.comparator > 3
            || !(ADVANCE..=ABORT).contains(&self.action)
            || !self.value.is_finite()
            || self.value < 0.0
            || (self.axis == FROM_STAGE && self.from >= count)
        {
            return false;
        }
        if !global {
            return true;
        }
        self.action != ADVANCE
            && !matches!(self.axis, STAGE_TIME | STAGE_WATER)
            && (self.axis != CUP_WEIGHT
                || (self.action == FINISH && self.comparator == 0 && self.value > 0.0))
    }
}

impl Stage {
    fn valid(&self, previous: Option<u32>, index: usize, scope: u16) -> bool {
        if self.source > PREVIOUS
            || self.curve > 3
            || !objective(self.pump, self.start)
            || !objective(self.pump, self.end)
            || !(0.0..=150.0).contains(&self.temperature)
            || self.limited > 1
        {
            return false;
        }
        if self.source == PREVIOUS && previous != Some(self.pump) {
            return false;
        }
        let positive_span = self.span.is_finite() && self.span > 0.0;
        if self.curve == HOLD {
            if self.source == PREVIOUS || (self.source == ACTUAL && self.pump == OFF) {
                return false;
            }
        } else if !positive_span || !(STAGE_TIME..=SHOT_WATER).contains(&self.axis) {
            return false;
        }
        if self.pump == TIME {
            if self.curve != HOLD
                || self.source != LITERAL
                || self.axis != STAGE_TIME
                || self.end <= 0.0
                || !positive_span
                || (scope >> index) != 0
            {
                return false;
            }
        } else if scope != 0 {
            return false;
        }
        if self.limited != 0 {
            let guard = match self.pump {
                PRESSURE => FLOW,
                FLOW | TIME => PRESSURE,
                _ => return false,
            };
            if self.limit <= 0.0 || !objective(guard, self.limit) {
                return false;
            }
        }
        let Some(exits) = self.exits.get(..self.count as usize) else {
            return false;
        };
        exits.iter().all(|rule| rule.valid(index as u32 + 1, false))
    }
}

impl Program {
    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub(crate) fn executing_stage(&self, entries: u8) -> Option<(&Stage, u16)> {
        if self.version == 0 || u32::from(entries) > self.count {
            return None;
        }
        let index = usize::from(entries.checked_sub(1)?);
        Some((self.stages.get(index)?, *self.scope.get(index)?))
    }

    // The recipe's initial setting is the first requested drive value.
    // Other pump modes have no fixed drive percentage.
    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    pub(crate) fn initial_drive(&self) -> u8 {
        let first = &self.stages[0];
        if first.pump != DRIVE {
            0
        } else if first.curve == HOLD {
            first.end as u8
        } else {
            first.start as u8
        }
    }

    fn valid(&self) -> bool {
        if self.version != 2 || !(1..=16).contains(&self.count) {
            return false;
        }
        let Some(finish) = self.finish.get(..self.finish_count as usize) else {
            return false;
        };
        let mut predictive = false;
        for exit in finish {
            if !exit.valid(self.count, true) {
                return false;
            }
            if exit.axis == CUP_WEIGHT {
                if predictive {
                    return false;
                }
                predictive = true;
            }
        }
        let mut previous = None;
        for (index, (stage, &scope)) in self.stages.iter().zip(&self.scope).enumerate() {
            if index >= self.count as usize {
                if scope != 0 {
                    return false;
                }
            } else {
                if !stage.valid(previous, index, scope) {
                    return false;
                }
                previous = Some(stage.pump);
            }
        }
        true
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_profile_program_valid(program: Option<&Program>) -> bool {
    program.is_some_and(Program::valid)
}
#[inline(never)]
#[unsafe(no_mangle)]
pub extern "C" fn coffee_profile_yield_target(program: Option<&Program>) -> f32 {
    let Some(p) = program else { return 0.0 };
    p.finish
        .iter()
        .take(p.finish_count as usize)
        .find(|e| e.axis == CUP_WEIGHT)
        .map_or(0.0, |e| e.value)
}
