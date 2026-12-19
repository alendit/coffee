use super::*;
use crate::{
    pump::coffee_pump_flow_model_zero_flow_drive,
    snapshots::{Preinfusion as Projection, PumpRecipe},
};

impl Workspace {
    pub(super) fn calculate(&mut self, s: &Snapshot) {
        self.result.reset();
        let request = &s.native_request;
        let running =
            s.shot_live.phase == LIVE_MACHINE && same(&s.shot_live.shot_id, &request.shot_id);
        let executing = request.valid != 0;
        // The native request can lead the recorder by a turn. In that case
        // samples and stop observations still belong to the preceding shot.
        let mut shot = &s.shot_live;
        let mut m = &s.pump_measurements;
        if request.execution_start_us != 0 && running != executing {
            self.unrecorded = Live::EMPTY;
            if executing {
                self.unrecorded.phase = LIVE_MACHINE;
                self.unrecorded.start_monotonic_us = request.execution_start_us;
                self.unrecorded.shot_id = request.shot_id;
                self.measurements = *m;
                self.measurements.scale_valid = 0;
                self.measurements.scale_flow_valid = 0;
                self.measurements.machine_stop_observed = 0;
                self.measurements.auto_stop_pending = 0;
                m = &self.measurements;
            }
            shot = &self.unrecorded;
        }
        let now = if s.input.now_us == 0 {
            m.captured_us
        } else {
            s.input.now_us
        };
        let fresh = m.pressure_valid != 0
            && m.pressure_fresh != 0
            && flow::fresh(m.pressure_received_us, now);
        let input = Input {
            shot,
            m,
            now,
            fresh,
        };
        self.runtime
            .cycle(&input, s, &self.pending, &mut self.result);
    }
}

impl State {
    fn begin_recipe(
        &mut self,
        input: &Input<'_>,
        recipe: &PumpRecipe,
        model: &Model,
        staged: bool,
        result: &mut Result,
    ) {
        let shot = input.shot;
        let mut request = Request {
            revision: recipe.recipe_revision,
            percent: recipe.pump_strength_percent as u32,
            grams: recipe.target_output_g,
            seconds: recipe.target_time_s,
            active: recipe.preinfusion_enabled,
            start_percent: recipe.preinfusion_start_percent,
            threshold: recipe.preinfusion_target_pressure_mbar,
            bloom: recipe.bloom_duration_s,
            pressurized: recipe.pressurized_bloom_duration_s,
            at: shot.start_monotonic_us,
            abort_seconds: op::ACQUIRE_SECONDS as f32,
            ..Request::EMPTY
        };
        let id = if recipe.shot_id[0] != 0 {
            &recipe.shot_id
        } else {
            &shot.shot_id
        };
        if !copy_id(&mut request.shot_id, id)
            || !copy_id(&mut request.recipe_id, &recipe.recipe_id)
            || !self.begin(&request)
        {
            return;
        }
        result.started = 1;
        if self.preinfusion.enabled != 0 && recipe.pressurized_bloom_duration_s > 0.0 {
            self.preinfusion.zero_flow = coffee_pump_flow_model_zero_flow_drive(model);
        }
        if staged {
            self.flow.enabled = 0;
        }
        result.pre_changed = (self.preinfusion.enabled != 0) as u8;
        if self.preinfusion.enabled != 0 && !input.fresh {
            self.preinfusion.fail(1);
            self.desired_percent = 0;
            self.desired_valid = 1;
            next(&mut self.desired_generation);
            result.pre_enabled = 0;
        }
    }

    fn observe_bloom(&mut self, input: &Input<'_>, recipe: &PumpRecipe, r: &mut Result) {
        let m = input.m;
        r.pre_changed |= self.bloom(&Request {
            at: input.now,
            pressure_valid: m.pressure_valid,
            pressure_fresh: input.fresh as u8,
            pressure: m.filtered_pressure_mbar,
            bloom: recipe.bloom_duration_s,
            pressurized: recipe.pressurized_bloom_duration_s,
            ..Request::EMPTY
        }) as u8;
        let p = &mut self.preinfusion;
        if p.phase == pre::PRESSURIZED {
            if input.fresh {
                let drive = stages::tracking::coffee_profile_bloom_drive(
                    &mut p.drive,
                    &mut p.drive_at,
                    p.pressure as f32 / 1000.0 - m.filtered_pressure_mbar as f32 / 1000.0,
                    m.pressure_received_us,
                    p.zero_flow as f32,
                );
                self.bloom_drive(nearest(drive));
            } else {
                p.drive_at = 0;
            }
        }
    }

    fn report(&self, shot: &Live, result: &mut Result) {
        let p = &self.preinfusion;
        let old = &shot.preinfusion;
        result.pre_changed |= (p.bloom_start != old.bloom_start_us
            || p.bloom_end != old.bloom_end_us
            || p.brew_start != old.normal_brew_start_us
            || p.reason != old.failure_reason
            || p.stop_failed != old.stop_request_failed) as u8;
        result.pre_enabled = (!matches!(p.phase, pre::BLOOM | pre::FAILED)) as u8;
        self.project(&mut result.status);
    }
}

impl Preinfusion {
    pub(in crate::pump::state) fn projection(&self) -> Projection {
        let p = self;
        Projection {
            has_bloom_start_us: (p.bloom_start != 0) as u8,
            has_bloom_end_us: (p.bloom_end != 0) as u8,
            has_normal_brew_start_us: (p.brew_start != 0) as u8,
            failure_reason: p.reason,
            stop_request_failed: p.stop_failed,
            bloom_start_us: p.bloom_start,
            bloom_end_us: p.bloom_end,
            normal_brew_start_us: p.brew_start,
        }
    }
}

impl State {
    pub(in crate::pump::state) fn project(&self, status: &mut PumpDecision) {
        status.preinfusion = self.preinfusion.projection();
        status.flow_ramp_complete = self.flow.ramp;
        status.flow_ramp_complete_us = self.flow.handoff;
    }
}

impl Runtime {
    fn transition(
        &mut self,
        i: &Input<'_>,
        s: &Snapshot,
        live: bool,
        staged: bool,
        r: &mut Result,
    ) {
        let p = &mut self.candidate;
        let m = i.m;
        let cleaning = s.input.timer_state == 5;
        if p.shot_active != 0 && (!live || !same(&p.shot_id, &i.shot.shot_id)) {
            if p.active_override != 0 && self.id[0] != 0 && same(&self.id, &p.shot_id) {
                self.manual = 1;
            }
            let waiting = m.auto_stop_pending != 0 && m.auto_stop_complete == 0 && !cleaning;
            if !waiting && (cleaning || i.shot.phase != LIVE_MACHINE || s.native_request.valid != 0)
            {
                r.clear_id = p.shot_id;
                r.clear_generation = p.preinfusion.generation;
                r.pre_clear = (p.preinfusion.enabled != 0) as u8;
                let end = if m.auto_stop_pending != 0 && m.auto_stop_complete != 0 && !cleaning {
                    p.shot_recipe_percent
                } else {
                    DEFAULT
                };
                p.end(&r.clear_id, end as u32);
                r.ended = 1;
                if m.auto_stop_pending != 0 {
                    r.cancel_stop = m.auto_stop_owner_id;
                }
            }
        }
        if p.shot_active == 0
            && live
            && s.pump_recipe.valid != 0
            && (!staged || self.program.version == 2)
        {
            p.begin_recipe(i, &s.pump_recipe, &self.model, staged, r);
            if staged && r.started != 0 {
                self.next_profile = Profile::default();
                self.next_profile.generation = p.desired_generation;
            }
        }
    }

    #[inline(never)]
    fn close_fit(&mut self, pending: &Pending, r: &mut Result) {
        let p = &mut self.candidate;
        let eligible = self.manual == 0
            && self.revision == self.shot_revision
            && p.flow_revision == self.revision;
        if eligible {
            if let Some(promoted) = self.learner.promote() {
                self.promotion = promoted;
                if p.promote(&self.id, self.revision, self.shot_revision, &self.promotion) {
                    self.prior = self.promotion;
                    r.promoted = 1;
                }
            }
        }
        r.manual = (self.manual != 0) as u8;
        let retained = pending.id[0] != 0
            && pending.revision == self.revision
            && same(&pending.id, &self.id)
            && self.manual == 0;
        if !retained {
            if eligible {
                self.completed = self.learner.fit;
            } else {
                self.completed = Fit::default();
            }
        }
        r.completed_id = self.id;
        r.completed_revision = self.revision;
    }

    fn learning(&mut self, i: &Input<'_>, pending: &Pending, r: &mut Result) {
        let changed = self.candidate.shot_active == 0 || !same(&self.id, &self.candidate.shot_id);
        if changed && self.id[0] != 0 {
            self.close_fit(pending, r);
        }
        let p = &self.candidate;
        if changed {
            if p.shot_active != 0 {
                self.id = p.shot_id;
                self.revision = p.flow_revision;
                self.shot_revision = p.flow_shot_revision;
                self.manual = p.active_override;
                self.start = i.shot.start_monotonic_us;
            } else {
                self.id[0] = 0;
                self.revision = u32::MAX;
                self.shot_revision = u32::MAX;
                self.manual = 0;
                self.start = 0;
            }
            self.handoff = Detector::default();
        }
        if p.shot_active != 0 && p.active_override != 0 {
            self.manual = 1;
        }
        if self.model_changed || changed || self.settings_revision != p.flow_revision {
            self.learner.reset(
                p.flow_revision,
                i.m.scale_generation,
                i.shot.shot_scale_epoch,
                Some(&self.prior),
                Some(&p.flow_settings),
            );
            self.settings_revision = p.flow_revision;
        }
        self.model_changed = false;
    }

    fn cycle(&mut self, i: &Input<'_>, s: &Snapshot, pending: &Pending, r: &mut Result) {
        let live = i.shot.phase == LIVE_MACHINE && i.shot.shot_id[0] != 0;
        let staged = s.pump_recipe.profile_kind == 1;
        self.transition(i, s, live, staged, r);
        self.learning(i, pending, r);
        let stop = s.input.brew_button != 0 && s.input.brew_rise_rx_us > i.shot.start_monotonic_us;
        let running = self.candidate.shot_active != 0 && live && i.m.machine_stop_observed == 0;
        if staged && self.candidate.shot_active != 0 && live {
            if running && !stop && i.m.auto_stop_pending == 0 {
                self.staged(i, r);
            }
            return;
        }
        if running && (!stop || i.shot.start_monotonic_us == 0) {
            r.flow_valid = 1;
            if i.m.auto_stop_pending == 0 && self.candidate.preinfusion.enabled != 0 {
                self.candidate.observe_bloom(i, &s.pump_recipe, r);
            }
            self.victoria(i, r);
        }
        self.candidate.report(i.shot, r);
    }
}
