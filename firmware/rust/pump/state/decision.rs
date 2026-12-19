//! Exclusive brew-task workspace. A pending fit belongs to its original
//! shot, even across a rejected close and a later prepare.
use super::*;
use crate::{
    brew::profile::{
        self, Program,
        stages::{self, State as Profile},
    },
    pump::{
        Model,
        controller::Detector,
        learn::{self, Fit, Learner},
    },
    recorder::constants::LIVE_MACHINE,
    snapshots::{Live, Measurements, PumpDebug, PumpDecision, Snapshot, TraceEntry},
};

mod cycle;
mod observe;
#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
mod publication;
mod staged;

struct Input<'a> {
    shot: &'a Live,
    m: &'a Measurements,
    now: u64,
    fresh: bool,
}

pub(super) fn copy_id(out: &mut Id, src: &Id) -> bool {
    for (a, &b) in out.iter_mut().zip(src) {
        *a = b;
        if b == 0 {
            return src[0] != 0;
        }
    }
    false
}

// lroundf for nonnegative, bounded drive and mbar requests. Adding
// 0.5 before truncation would round some adjacent values twice.
fn nearest(value: f32) -> u32 {
    let n = value as u32;
    n.saturating_add(u32::from(value - n as f32 >= 0.5))
}

#[repr(C)]
struct Result {
    status: PumpDecision,
    debug: PumpDebug,
    trace: TraceEntry,
    completed_id: Id,
    completed_revision: u32,
    cancel_stop: u32,
    clear_id: Id,
    clear_generation: u32,
    pre_changed: u8,
    pre_enabled: u8,
    pre_clear: u8,
    debug_valid: u8,
    flow_valid: u8,
    promoted: u8,
    manual: u8,
    started: u8,
    ended: u8,
}

impl Result {
    #[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
    fn changes(&self) -> bool {
        self.started != 0 || self.ended != 0 || self.flow_valid != 0 || self.pre_changed != 0
    }

    fn reset(&mut self) {
        // Numeric fields only. Keep the 288-byte result in PSRAM.
        unsafe { core::ptr::write_bytes(self, 0, 1) };
        self.completed_revision = u32::MAX;
        self.pre_enabled = 1;
    }
}

#[repr(C)]
struct Pending {
    id: Id,
    revision: u32,
    model_revision: u32,
    manual: bool,
    promoted: bool,
}

impl Pending {
    const EMPTY: Self = Self {
        id: [0; 33],
        revision: u32::MAX,
        model_revision: u32::MAX,
        manual: false,
        promoted: false,
    };

    fn owns(&self, pump: &State) -> bool {
        self.id[0] != 0 && pump.shot_active != 0 && same(&self.id, &pump.shot_id)
    }

    fn disqualify(&mut self) {
        self.manual = true;
        self.promoted = false;
    }
}

pub(super) fn same(a: &Id, b: &Id) -> bool {
    for (&x, &y) in a.iter().zip(b) {
        if x != y {
            return false;
        }
        if x == 0 {
            return true;
        }
    }
    false
}

#[repr(C)]
pub(crate) struct Workspace {
    result: Result,
    pending: Pending,
    unrecorded: Live,
    measurements: Measurements,
    runtime: Runtime,
}

#[repr(C)]
struct Runtime {
    candidate: State,
    model: Model,
    learner: Learner,
    prior: Learning,
    promotion: Learning,
    completed: Fit,
    handoff: Detector,
    program: Program,
    profile: Profile,
    next_profile: Profile,
    model_revision: u32,
    settings_revision: u32,
    revision: u32,
    shot_revision: u32,
    model_changed: bool,
    manual: u8,
    start: u64,
    debug_slot: i8,
    id: Id,
}

const _: () = {
    assert!(size_of::<Workspace>() == 8776);
    assert!(core::mem::offset_of!(Workspace, pending) == 288);
    assert!(core::mem::offset_of!(Workspace, runtime) == 752);
    assert!(core::mem::offset_of!(Runtime, learner) + 752 == 1336);
    assert!(core::mem::offset_of!(Runtime, program) + 752 == 5368);
    assert!(core::mem::offset_of!(Runtime, id) + 752 == 8737);
};

impl Workspace {
    fn prepare(&mut self, live: &State, model: &Model, revision: u32, prior: &Learning) {
        let fit = &mut self.pending;
        if fit.id[0] != 0 && (fit.revision != live.flow_revision || fit.model_revision != revision)
        {
            *fit = Pending::EMPTY;
        }
        if fit.owns(live) {
            self.runtime.id = fit.id;
            self.runtime.revision = fit.revision;
            self.runtime.shot_revision = live.flow_shot_revision;
            if fit.manual || live.active_override != 0 {
                fit.disqualify();
                self.runtime.manual = 1;
            }
        }
        self.runtime.candidate = *live;
        self.runtime.next_profile = self.runtime.profile;
        if !fit.promoted {
            self.runtime.prior = *prior;
        }
        self.runtime.model_changed = self.runtime.model_revision != revision;
        if self.runtime.model_changed {
            self.runtime.model = *model;
            self.runtime.model_revision = revision;
        }
    }

    fn retain(&mut self, original: &Id) {
        let r = &self.result;
        let fit = &mut self.pending;
        if r.completed_id[0] != 0 {
            if fit.revision != r.completed_revision
                || fit.model_revision != self.runtime.model_revision
                || !same(&fit.id, &r.completed_id)
            {
                *fit = Pending {
                    id: r.completed_id,
                    revision: r.completed_revision,
                    model_revision: self.runtime.model_revision,
                    ..Pending::EMPTY
                };
            }
            if r.manual != 0 {
                fit.disqualify();
            } else if r.promoted != 0 && !fit.manual {
                fit.promoted = true;
            }
        }
        if r.ended != 0 && r.promoted == 0 && fit.promoted && same(&fit.id, original) {
            fit.promoted = self.runtime.candidate.promote(
                &fit.id,
                fit.revision,
                fit.revision,
                &self.runtime.prior,
            );
        }
    }

    // Worker receipts and next-shot recipe changes can arrive during
    // calculation. Publish only the fields belonging to this turn.
    fn apply(&self, live: &mut State) -> bool {
        let c = &self.runtime.candidate;
        let r = &self.result;
        live.shot_active = c.shot_active;
        live.active_override = c.active_override;
        live.active_override_percent = c.active_override_percent;
        let transition = r.started != 0 || r.ended != 0;
        if transition {
            live.idle_request_valid = c.idle_request_valid;
            live.idle_apply_pending = c.idle_apply_pending;
            if r.ended != 0 {
                next(&mut live.idle_generation);
            }
            if r.started != 0 {
                next(&mut live.idle_generation);
            }
        }
        live.shot_recipe_percent = c.shot_recipe_percent;
        live.flow_shot_revision = c.flow_shot_revision;
        live.shot_id = c.shot_id;
        live.flow = c.flow;
        live.preinfusion = c.preinfusion;
        if live.flow_settings != c.flow_settings {
            live.flow_settings = c.flow_settings;
            live.flow_delay_ms = c.flow_delay_ms;
            live.flow_enabled = c.flow_enabled;
        }
        if !transition && r.pre_changed == 0 && c.desired_percent == live.desired_percent {
            return false;
        }
        live.desired_percent = c.desired_percent;
        live.desired_valid = c.desired_valid;
        live.desired_generation = c.desired_generation;
        if live.set_ack_uncertain == 0 {
            live.waiting();
            live.error[0] = 0;
        }
        true
    }
}

// Individual transaction phases for native host comparisons. On device
// only the Rust owner can advance a prepared decision to publication.
#[cfg(not(target_arch = "xtensa"))]
mod host {
    use super::*;
    #[unsafe(no_mangle)]
    extern "C" fn coffee_pump_prepare(
        w: &mut Workspace,
        p: &State,
        m: &Model,
        revision: u32,
        prior: &Learning,
    ) {
        w.prepare(p, m, revision, prior);
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_pump_retain(w: &mut Workspace, id: &Id) {
        w.retain(id);
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_pump_commit(w: &Workspace, p: &mut State) -> bool {
        w.apply(p)
    }
    #[unsafe(no_mangle)]
    extern "C" fn coffee_brew_pump_decision_calculate(
        w: Option<&mut Workspace>,
        input: Option<&Snapshot>,
    ) {
        if let (Some(w), Some(input)) = (w, input) {
            w.calculate(input);
        }
    }
}
