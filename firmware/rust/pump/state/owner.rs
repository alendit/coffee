//! The live pump, calibration, delayed fit and command generation are
//! one publication. The C lock adapter supplies storage, never its fields.
use super::*;
use crate::{
    pump::{Model, learn::Fit},
    snapshots::{DriveEffects, DriveRun, DriveStop, DriveTelemetry, Live, PumpStatus, Signals},
};

#[repr(C)]
pub(crate) struct Owner {
    pub(super) drive: State,
    pub(super) model: Model,
    pub(super) prior: Learning,
    pub(super) fit: Fit,
    pub(super) completed: Id,
    pub(super) initialized: u8,
    pub(super) telemetry_ready: u8,
    pub(super) revision: u32,
    pub(super) model_revision: u32,
    pub(super) generation: u32,
    pub(super) stop: DriveStop,
}

const _: () = assert!(size_of::<Owner>() == 1288 && align_of::<Owner>() <= 8);

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_init(owner: &mut Owner, link: &mut crate::snapshots::Link) {
    owner.initialize(link);
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_worker_created(owner: &mut Owner, created: bool) -> bool {
    owner.worker_created(created)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_observe_idle(
    owner: &mut Owner,
    input: &Signals,
    phase: u8,
    now: u64,
) -> bool {
    owner.observe_idle(input, phase, now)
}

impl Owner {
    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    pub(crate) fn bind(&mut self, recipes: &mut crate::brew::recipes::Recipes) {
        self.telemetry_ready = 0;
        let recipe = recipes.initial();
        self.drive.select_recipe(
            &recipe.id,
            recipe.revision,
            recipe.pump_strength_percent.into(),
        );
    }

    pub(crate) fn detach(&mut self) -> bool {
        if self.initialized == 0 {
            return false;
        }
        let drive = &mut self.drive;
        let generation = drive.desired_generation;
        let mut defaults = *Settings::defaults(&mut MaybeUninit::uninit());
        defaults.enabled = 0;
        if drive.flow_settings != defaults {
            drive.configure(&defaults, drive.flow_revision);
        }
        self.model = Model::default();
        self.model_revision = 0;
        self.completed[0] = 0;
        self.revision = u32::MAX;
        self.prior = Learning::default();
        self.prior.configure(&defaults);
        next(&mut self.generation);
        generation != drive.desired_generation
    }
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_state(owner: &Owner) -> &State {
    &owner.drive
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_status(owner: &Owner, dest: &mut MaybeUninit<PumpStatus>) {
    projection::coffee_pump_status(&owner.drive, dest);
    // The full output has just been initialized by the common projection.
    let out = unsafe { dest.assume_init_mut() };
    out.flow_model_flow_valid = owner.model.flow_valid;
    out.flow_model_pressure_valid = owner.model.pressure_valid;
    out.flow_model_revision = owner.model_revision;
    out.flow_learning_state = owner.prior;
    out.flow_learning_completed_shot_id = owner.completed;
    out.flow_learning_completed_revision = owner.revision;
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_command(
    owner: &mut Owner,
    command: u8,
    request: &Request,
    effects: Option<&mut MaybeUninit<DriveEffects>>,
) -> bool {
    if owner.stop.pending != 0 && matches!(command, op::OVERRIDE | op::RESET | op::QUEUE_INTERFACE)
    {
        if let Some(effects) = effects {
            effects.write(DriveEffects::EMPTY);
        }
        return false;
    }
    if command == op::RELEASE {
        owner.stop = DriveStop::EMPTY;
    }
    let accepted = coffee_pump_apply(&mut owner.drive, command, request, None, None, effects);
    // A detach revokes the old client's authority even if it had no target.
    if command == op::RELEASE
        || (accepted
            && matches!(
                command,
                op::OVERRIDE | op::RESET | op::STOP_FAILED | op::FLUSH
            ))
    {
        next(&mut owner.generation);
    }
    accepted
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_configure(
    owner: &mut Owner,
    expected: u32,
    settings: &Settings,
    model: Option<&Model>,
    learning: Option<&Learning>,
    notify: &mut bool,
) -> bool {
    if owner.stop.pending != 0 {
        *notify = false;
        return false;
    }
    let accepted = shot::coffee_pump_configure(
        &mut owner.drive,
        &mut owner.model,
        &mut owner.prior,
        &mut owner.model_revision,
        expected,
        settings,
        model,
        learning,
        notify,
    );
    if accepted {
        next(&mut owner.generation);
    }
    accepted
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_fit(
    owner: &Owner,
    id: &Id,
    revision: u32,
    out: &mut MaybeUninit<Fit>,
) -> bool {
    if revision != owner.revision || !decision::same(&owner.completed, id) {
        return false;
    }
    out.write(owner.fit);
    true
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_learn(
    owner: &mut Owner,
    id: &Id,
    revision: u32,
    learning: &Learning,
) -> bool {
    if owner.drive.shot_active != 0
        || revision != owner.revision
        || !decision::same(&owner.completed, id)
        || !owner.drive.promote(id, revision, revision, learning)
    {
        return false;
    }
    owner.prior = *learning;
    next(&mut owner.generation);
    true
}

#[cfg(not(target_arch = "xtensa"))]
#[unsafe(no_mangle)]
extern "C" fn coffee_drive_receipt(
    owner: &mut Owner,
    op: u8,
    turn: &mut PumpTurn,
    idle: bool,
) -> i32 {
    receipts::coffee_pump_receipt(&mut owner.drive, op, turn, idle)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_admit(
    owner: &mut Owner,
    shot: &Id,
    stop: &DriveStop,
    live: &Live,
    run: &DriveRun,
    now: u64,
) -> bool {
    owner.admit(shot, stop, live, run, now)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_cancel(
    owner: &mut Owner,
    shot: &Id,
    id: u32,
    generation: u32,
    epoch: u32,
) -> bool {
    owner.cancel(shot, id, generation, epoch)
}

#[unsafe(no_mangle)]
extern "C" fn coffee_drive_telemetry(
    owner: &Owner,
    recipes: &crate::brew::recipes::Recipes,
    live: &Live,
    signals: &Signals,
    run: &DriveRun,
    out: &mut DriveTelemetry,
) {
    owner.telemetry(recipes, live, signals, run, out);
}
