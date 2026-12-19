//! Pump publication. The task exchanges only its target and receipts.
//! A brew candidate is an independent snapshot, committed after its fence.
use super::{
    Settings,
    controller::{self as flow, Controller},
    learn::Learning,
    port,
};
use crate::{
    brew::preinfusion::{self as pre, Controller as Preinfusion},
    snapshots::{DriveRequest as Request, PumpTurn},
};
use core::mem::MaybeUninit;

#[cfg(any(target_arch = "xtensa", feature = "pump-host", feature = "record-host"))]
mod access;
#[cfg(any(target_arch = "xtensa", feature = "pump-host", feature = "record-host"))]
pub(crate) use access::Access;
#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
pub(crate) mod capture;
#[cfg(any(target_arch = "xtensa", feature = "pump-host"))]
pub(crate) mod capture_adapter;
pub(crate) mod decision;
mod owner;
pub(crate) use owner::Owner;
mod projection;
mod receipts;
mod shot;
mod startup;
mod stop;

mod op {
    include!(concat!(env!("OUT_DIR"), "/drive_commands.rs"));
}
const DEFAULT: u8 = 100;
const WAITING: u8 = 1;
const READY: u8 = 2;
const ERROR: u8 = 3;
const CALIBRATED: u8 = 6;
const VERIFYING: u8 = 4;
const RETRY: u8 = 5;

type Id = [u8; 33];

#[derive(Clone, Copy)]
#[repr(C)]
pub(crate) struct State {
    idle_generation: u32,
    desired_generation: u32,
    selected_recipe_revision: u32,
    pending_recipe_revision: u32,
    flow_revision: u32,
    flow_shot_revision: u32,
    worker_available: u8,
    shot_active: u8,
    selected_percent: u8,
    shot_recipe_percent: u8,
    pending_override: u8,
    pending_percent: u8,
    idle_request_valid: u8,
    idle_apply_pending: u8,
    active_override: u8,
    active_override_percent: u8,
    steam_mode: u8,
    brew_flush_override: u8,
    brew_flush_restore_percent: u8,
    set_ack_uncertain: u8,
    recovery_pending: u8,
    desired_valid: u8,
    desired_percent: u8,
    acknowledged_valid: u8,
    acknowledged_percent: u8,
    readiness: u8,
    frequency_valid: u8,
    frequency_hz: u8,
    calibration_ready: u8,
    reset_once: u8,
    interface_request_pending: u8,
    interface_request_active: u8,
    interface_request_mode: u8,
    interface_request_cancelled: u8,
    interface_switch_issued: u8,
    interface_request_idle_generation: u32,
    flow_enabled: u8,
    flow_delay_ms: u16,
    flow_settings: Settings,
    startup_calibration_state: u8,
    startup_calibration_valid: u8,
    startup_calibration_frequency_valid: u8,
    startup_calibration_frequency_hz: u8,
    startup_calibration_get_valid: u8,
    startup_calibration_get_percent: u8,
    flow: Controller,
    preinfusion: Preinfusion,
    selected_recipe_id: Id,
    pending_recipe_id: Id,
    shot_id: Id,
    error: [u8; 32],
    startup_calibration_error: [u8; 32],
}

const _: () = {
    assert!(size_of::<State>() == 536);
    assert!(core::mem::offset_of!(State, flow) == 104);
    assert!(core::mem::offset_of!(State, shot_id) == 434);
};

fn next(generation: &mut u32) {
    *generation = generation.wrapping_add(1).max(1);
}

fn valid(id: &Id) -> bool {
    id[0] != 0 && id[32] == 0
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
pub(super) extern "C" fn coffee_pump_initialize(out: &mut MaybeUninit<State>) {
    // All fields are fixed arrays and numbers. Initialize directly in
    // the publication slot, never a stack-sized copy of the controller.
    let s = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    s.initialize();
}

impl State {
    fn initialize(&mut self) {
        self.idle_generation = 1;
        self.desired_generation = 1;
        self.selected_percent = DEFAULT;
        self.desired_percent = DEFAULT;
        self.desired_valid = 1;
        self.flow_settings = *Settings::defaults(&mut MaybeUninit::uninit());
        self.flow_enabled = self.flow_settings.enabled;
        self.flow_delay_ms = self.flow_settings.delay;
        self.flow.initialize();
        self.flow.status(flow::WAIT_SHOT);
    }
    fn waiting(&mut self) {
        self.readiness = if self.worker_available != 0 {
            WAITING
        } else {
            0
        };
    }

    fn set_target(&mut self, percent: u8) {
        self.desired_percent = percent;
        self.desired_valid = 1;
        if self.set_ack_uncertain == 0 {
            self.waiting();
            self.error[0] = 0;
        }
        next(&mut self.desired_generation);
    }

    fn calibrated(&self) -> bool {
        self.startup_calibration_valid != 0
            && self.startup_calibration_frequency_valid != 0
            && (45..=65).contains(&self.startup_calibration_frequency_hz)
            && self.startup_calibration_get_valid != 0
            && self.startup_calibration_get_percent == 0
    }

    fn clear_pending(&mut self) {
        self.pending_override = 0;
        self.pending_percent = 0;
        self.pending_recipe_id[0] = 0;
        self.pending_recipe_revision = 0;
    }

    fn select(&mut self, r: &Request) -> bool {
        self.select_recipe(&r.recipe_id, r.revision, r.percent)
    }

    fn select_recipe(&mut self, id: &Id, revision: u32, percent: u32) -> bool {
        if revision == 0 || percent > 100 || !valid(id) {
            return false;
        }
        if self.selected_recipe_id != *id
            || self.selected_recipe_revision != revision
            || self.selected_percent != percent as u8
        {
            self.selected_recipe_id = *id;
            self.selected_recipe_revision = revision;
            self.selected_percent = percent as u8;
            self.clear_pending();
            next(&mut self.idle_generation);
        }
        true
    }

    fn flush(&mut self, active: bool) -> bool {
        if active == (self.brew_flush_override != 0) {
            return false;
        }
        if active {
            if self.steam_mode != 0
                || self.worker_available == 0
                || self.shot_active != 0
                || self.active_override != 0
                || self.idle_request_valid != 0
                || self.set_ack_uncertain != 0
            {
                return false;
            }
            self.brew_flush_restore_percent = if self.desired_valid != 0 {
                self.desired_percent
            } else {
                DEFAULT
            };
            self.desired_percent = DEFAULT;
        } else {
            self.desired_percent = self.brew_flush_restore_percent;
            self.idle_apply_pending = 1;
        }
        self.brew_flush_override = active as u8;
        self.desired_valid = 1;
        self.waiting();
        next(&mut self.desired_generation);
        true
    }

    fn current(&self, r: &Request) -> bool {
        if self.shot_active != 0 {
            r.revision == 0 && valid(&r.shot_id) && self.shot_id == r.shot_id
        } else {
            self.steam_mode == 0
                && r.shot_id[0] == 0
                && r.revision != 0
                && r.revision == self.idle_generation
        }
    }

    fn manual(&mut self, r: &Request) -> bool {
        if r.percent > 100
            || self.set_ack_uncertain != 0
            || self.brew_flush_override != 0
            || !self.current(r)
        {
            return false;
        }
        let percent = r.percent as u8;
        if self.shot_active != 0 {
            if self.preinfusion.enabled != 0 && self.preinfusion.phase != pre::BREW {
                return false;
            }
            if self.active_override != 0 && self.active_override_percent == percent {
                return true;
            }
            self.active_override = 1;
            self.active_override_percent = percent;
            self.flow.manual(percent);
        } else {
            if self.selected_recipe_id[0] == 0
                || self.selected_recipe_revision == 0
                || !self.calibrated()
            {
                return false;
            }
            self.clear_pending();
            self.idle_request_valid = 1;
            self.idle_apply_pending = 1;
            self.reset_once = 0;
            next(&mut self.idle_generation);
        }
        self.set_target(percent);
        true
    }

    fn reset_idle(&mut self) {
        self.clear_pending();
        self.idle_request_valid = 0;
        self.idle_apply_pending = 1;
        self.reset_once = 0;
        self.recovery_pending = (self.set_ack_uncertain != 0) as u8;
        self.set_target(DEFAULT);
        next(&mut self.idle_generation);
    }

    fn reset(&mut self, r: &Request) -> bool {
        if self.brew_flush_override != 0 || !self.current(r) {
            return false;
        }
        if self.shot_active == 0 {
            if self.set_ack_uncertain == 0 && !self.calibrated() {
                return false;
            }
            self.reset_idle();
            return true;
        }
        let restore = self.active_override != 0 && self.flow.enabled == 0;
        if self.active_override != 0 {
            self.active_override = 0;
            self.active_override_percent = 0;
            if restore {
                self.set_target(self.shot_recipe_percent);
            } else {
                self.flow.handback(self.desired_percent, r.at);
            }
        }
        if self.set_ack_uncertain != 0 {
            self.recovery_pending = 1;
            self.reset_once = 1;
            if !restore {
                next(&mut self.desired_generation);
            }
        }
        true
    }

    fn steam(&mut self, on: bool) -> bool {
        if on == (self.steam_mode != 0) {
            return false;
        }
        self.steam_mode = on as u8;
        // A live shot retains actuator authority until it ends.
        if !on || self.shot_active != 0 {
            return false;
        }
        if self.brew_flush_override != 0 {
            self.brew_flush_restore_percent = DEFAULT;
        }
        self.reset_idle();
        true
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(super) extern "C" fn coffee_pump_apply(
    s: &mut State,
    op: u8,
    r: &Request,
    settings: Option<&Settings>,
    learning: Option<&Learning>,
    effects: Option<&mut MaybeUninit<crate::snapshots::DriveEffects>>,
) -> bool {
    let previous = s.desired_generation;
    let accepted = match op {
        op::SELECT => s.select(r),
        op::OVERRIDE => s.manual(r),
        op::RELEASE => {
            s.flush(false);
            if s.shot_active != 0 {
                let shot = s.shot_id;
                s.end(&shot, DEFAULT as u32);
            } else if s.idle_request_valid != 0 {
                s.reset_idle();
            }
            previous != s.desired_generation
        }
        op::RESET => s.reset(r),
        #[cfg(not(target_arch = "xtensa"))]
        op::BEGIN => s.begin(r),
        #[cfg(not(target_arch = "xtensa"))]
        op::END => s.end(&r.shot_id, r.percent),
        op::CONFIGURE => settings.is_some_and(|v| s.configure(v, r.revision)),
        op::PROMOTE => {
            learning.is_some_and(|v| s.promote(&r.shot_id, r.revision, r.shot_revision, v))
        }
        op::FLUSH => s.flush(r.active != 0),
        op::STEAM => s.steam(r.active != 0),
        op::QUEUE_INTERFACE => {
            if !s.request(r.start_percent, r.revision) {
                return false;
            }
            s.readiness = WAITING;
            s.calibration(&PumpTurn::EMPTY);
            s.error[0] = 0;
            true
        }
        op::STOP_FAILED => {
            if s.shot_active == 0
                || !decision::same(&s.shot_id, &r.shot_id)
                || r.revision == 0
                || s.preinfusion.generation != r.revision
            {
                return false;
            }
            pre::coffee_preinfusion_stop_request_failed(Some(&mut s.preinfusion));
            true
        }
        #[cfg(not(target_arch = "xtensa"))]
        op::CHANGE_INTERFACE => s.request(r.start_percent, r.revision),
        #[cfg(not(target_arch = "xtensa"))]
        op::PREEMPT => {
            s.preempt();
            true
        }
        #[cfg(not(target_arch = "xtensa"))]
        op::BLOOM => s.bloom(r),
        #[cfg(not(target_arch = "xtensa"))]
        op::SET_BLOOM_DRIVE => s.bloom_drive(r.percent),
        _ => false,
    };
    if let Some(out) = effects {
        out.write(crate::snapshots::DriveEffects {
            notify: (accepted && previous != s.desired_generation) as u8,
            idle_started: (accepted && s.shot_active == 0 && s.idle_apply_pending != 0) as u8,
        });
    }
    accepted
}

#[cfg(any(target_arch = "xtensa", feature = "event-host"))]
impl State {
    pub(crate) fn sample(&self, id: &[u8; 33]) -> Option<u8> {
        (self.shot_active != 0
            && self.desired_valid != 0
            && self.desired_percent <= 100
            && crate::recorder::same_id(&self.shot_id, id))
        .then_some(self.desired_percent)
    }
}

#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
pub(crate) fn storage_busy() -> bool {
    let mut access = Access::enter();
    access.recipes().status().request.valid != 0 || access.drive().shot_active != 0
}

// Compute the profile target before taking the data-plane lock. Update
// the editable selection and idle pump target together. The requested
// and running programs stay in their own slots.
#[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
#[inline(never)]
#[cfg_attr(
    not(target_arch = "xtensa"),
    unsafe(export_name = "coffee_recipes_select")
)]
pub(crate) extern "C" fn select_recipe(
    recipe: &crate::snapshots::Recipe,
    program: &crate::brew::profile::Program,
) {
    let target = crate::brew::profile::coffee_profile_yield_target(Some(program));
    let percent = if recipe.preinfusion_enabled != 0 {
        recipe.preinfusion_start_percent
    } else {
        recipe.pump_strength_percent
    };
    let mut id = [0; 33];
    let valid = decision::copy_id(&mut id, &recipe.id);
    let mut access = Access::enter();
    let (owner, recipes, _, _) = access.parts();
    recipes.select(recipe, program, target);
    if valid {
        owner
            .drive
            .select_recipe(&id, recipe.revision, percent.into());
    }
}
