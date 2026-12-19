//! A stop holds the drive until a later, fresh stock frame confirms that
//! both outputs are off. Admission, cancellation and commands all use the
//! same locked pump owner. Telemetry gets a detached view.
#![forbid(unsafe_code)]
use super::{Id, owner::Owner};
use crate::{
    brew::{
        input::{CLEANING, fresh},
        recipes::Recipes,
    },
    recorder::{constants::LIVE_MACHINE, same_id},
    snapshots::{DriveRun, DriveStop, DriveTelemetry, Live, Signals},
};

impl Owner {
    pub(super) fn admit(
        &mut self,
        shot: &Id,
        request: &DriveStop,
        live: &Live,
        run: &DriveRun,
        now: u64,
    ) -> bool {
        if self.stop.pending != 0
            || request.owner_id == 0
            || request.admitted_us == 0
            || request.admitted_us > now
            || request.run_generation == 0
            || request.lifecycle_epoch == 0
            || run.active == 0
            || run.generation != request.run_generation
            || run.epoch != request.lifecycle_epoch
            || run.timer == CLEANING
            || live.phase != LIVE_MACHINE
            || live.start_monotonic_us > request.admitted_us
            || shot[0] == 0
            || !same_id(&live.shot_id, shot)
            || self.drive.shot_active == 0
            || !same_id(&self.drive.shot_id, shot)
        {
            return false;
        }
        self.stop = *request;
        self.stop.pending = 1;
        true
    }

    pub(super) fn cancel(&mut self, shot: &Id, owner: u32, generation: u32, epoch: u32) -> bool {
        if self.stop.pending == 0
            || self.stop.owner_id != owner
            || owner == 0
            || self.stop.run_generation != generation
            || generation == 0
            || self.stop.lifecycle_epoch != epoch
            || epoch == 0
            || self.drive.shot_active == 0
            || !same_id(&self.drive.shot_id, shot)
        {
            return false;
        }
        self.stop = DriveStop::EMPTY;
        true
    }

    pub(super) fn telemetry(
        &self,
        recipes: &Recipes,
        live: &Live,
        signals: &Signals,
        run: &DriveRun,
        out: &mut DriveTelemetry,
    ) {
        let p = &self.drive;
        out.shot_active = p.shot_active;
        out.shot_id = p.shot_id;
        out.preinfusion_enabled = p.preinfusion.enabled;
        out.recorded = p.preinfusion.projection();
        let before = &live.preinfusion;
        let after = &out.recorded;
        out.update_preinfusion = (p.shot_active != 0
            && p.preinfusion.enabled != 0
            && live.phase == LIVE_MACHINE
            && same_id(&p.shot_id, &live.shot_id)
            && (after.bloom_start_us != before.bloom_start_us
                || after.bloom_end_us != before.bloom_end_us
                || after.normal_brew_start_us != before.normal_brew_start_us
                || after.failure_reason != before.failure_reason
                || after.stop_request_failed != before.stop_request_failed))
            as u8;
        let stop = &self.stop;
        out.stop = *stop;
        out.complete = (stop.pending != 0
            && run.active != 0
            && run.observing != 0
            && run.generation == stop.run_generation
            && run.epoch == stop.lifecycle_epoch
            && run.observed_generation == stop.run_generation
            && run.observed_epoch == stop.lifecycle_epoch
            && signals.original_lcc_known != 0
            && signals.original_lcc_rx_us > stop.admitted_us
            && fresh(run.at, signals.original_lcc_rx_us)
            && signals.original_pump == 0
            && signals.original_valve == 0) as u8;
        recipes.stop_target(live, run.native_timer != 0, out);
    }
}
