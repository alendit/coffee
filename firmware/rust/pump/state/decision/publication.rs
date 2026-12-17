//! A prepared candidate can run without the publication lock. A commit
//! requires the same shot, command, model, observation and request fences.
use super::*;
use core::ptr::NonNull;

#[repr(C)]
struct Access {
    owner: NonNull<owner::Owner>,
    recipes: NonNull<crate::brew::recipes::Recipes>,
    live_id: NonNull<Id>,
}

unsafe extern "C" {
    fn coffee_brew_enter(out: &mut MaybeUninit<Access>);
    fn coffee_brew_leave();
    safe fn coffee_brew_observe_locked(input: &Snapshot, closing: bool) -> bool;
    safe fn coffee_brew_publish_locked(cancel_owner: u32, preempt: bool, completed: bool);
    safe fn coffee_brew_capture(
        slot: &mut i8,
        begin: bool,
        shot: &Id,
        revision: u32,
        model_revision: u32,
        start: u64,
        now: u64,
        settings: &Settings,
        model: &Model,
        prior: &Learning,
    );
    safe fn coffee_data_plane_control_owner_wake();
    safe fn coffee_brew_trace(at: u64, shot: &Id, entry: &TraceEntry);
    safe fn coffee_uart_preinfusion_update(
        shot: &Id,
        generation: u32,
        active: bool,
        enabled: bool,
    ) -> bool;
    safe fn coffee_brew_finish_decision(
        cancel_owner: u32,
        slot: i8,
        debug: Option<&PumpDebug>,
        shot: &Id,
        notify: bool,
    );
}

struct Locked<'w> {
    workspace: &'w mut Workspace,
    access: Access,
}

impl Drop for Locked<'_> {
    fn drop(&mut self) {
        unsafe { coffee_brew_leave() };
    }
}

struct Fence {
    requested_us: u64,
    generation: u32,
    model_revision: u32,
    flow_revision: u32,
    desired_generation: u32,
    request_valid: u8,
    active_override: u8,
    shot_active: u8,
    id: Id,
}

struct Prepared(Fence);
struct Calculated(Fence);

#[derive(Default)]
struct Commit {
    notify: bool,
    completed: bool,
    generation: u32,
}

impl Locked<'_> {
    fn prepare(&mut self, input: &Snapshot) -> Prepared {
        let w = &mut self.workspace;
        let access = &mut self.access;
        let request = &input.native_request;
        // The only mutable loan is to this guard, while s_lock is held.
        let bank = unsafe { access.owner.as_mut() };
        let p = &mut bank.drive;
        let executing = request.valid != 0 && request.execution_start_us != 0;
        if (executing || input.shot_live.phase == LIVE_MACHINE)
            && (p.shot_active == 0 || (executing && !same(&p.shot_id, &request.shot_id)))
        {
            p.preempt();
            if executing {
                coffee_brew_publish_locked(0, true, false);
            }
            unsafe {
                access.recipes.as_ref().program(
                    input,
                    executing,
                    access.live_id.as_ref(),
                    &mut w.runtime.program,
                )
            };
        }
        w.prepare(p, &bank.model, bank.model_revision, &bank.prior);
        Prepared(Fence {
            requested_us: request.requested_us,
            request_valid: request.valid,
            generation: bank.generation,
            model_revision: bank.model_revision,
            flow_revision: p.flow_revision,
            desired_generation: p.desired_generation,
            active_override: p.active_override,
            shot_active: p.shot_active,
            id: p.shot_id,
        })
    }

    fn commit(&mut self, input: &Snapshot, Calculated(old): Calculated) -> Option<Commit> {
        let w = &mut self.workspace;
        let access = &mut self.access;
        let bank = unsafe { access.owner.as_mut() };
        let recipes = unsafe { access.recipes.as_mut() };
        let current = &recipes.status().request;
        let p = &mut bank.drive;
        if p.active_override != 0 && w.pending.owns(p) {
            w.pending.disqualify();
        }
        let r = &w.result;
        let closing = r.ended != 0
            && r.started == 0
            && r.flow_valid == 0
            && r.pre_changed == 0
            && r.status.profile_active == 0;
        let observed = coffee_brew_observe_locked(input, closing);
        if !observed
            || old.requested_us != current.requested_us
            || old.request_valid != current.valid
            || old.generation != bank.generation
            || old.model_revision != bank.model_revision
            || old.flow_revision != p.flow_revision
            || old.desired_generation != p.desired_generation
            || old.active_override != p.active_override
            || old.shot_active != p.shot_active
            || !same(&old.id, &p.shot_id)
        {
            // A stale read-only completion may report status. It cannot
            // publish a candidate or promote the retained fit.
            return (!r.changes()).then(Commit::default);
        }
        let notify = r.changes() && w.apply(p);
        let profile = &w.runtime.next_profile;
        if r.changes() {
            recipes.publish(&r.status, profile.shot, profile.start);
        }
        let fit = &mut w.pending;
        let completed = fit.id[0] != 0
            && !fit.owns(p)
            && fit.revision == p.flow_revision
            && fit.model_revision == bank.model_revision;
        if completed {
            if fit.promoted {
                bank.prior = w.runtime.prior;
            }
            bank.completed = fit.id;
            bank.revision = fit.revision;
            if fit.manual {
                bank.fit = Fit::default();
            } else {
                bank.fit = w.runtime.completed;
            }
            *fit = Pending::EMPTY;
        }
        coffee_brew_publish_locked(r.cancel_stop, false, completed);
        Some(Commit {
            notify,
            completed,
            generation: bank.generation,
        })
    }

    fn conflict(&mut self, generation: u32) -> bool {
        let c = &mut self.workspace.runtime.candidate;
        let bank = unsafe { self.access.owner.as_mut() };
        let p = &mut bank.drive;
        if bank.generation != generation
            || p.shot_active == 0
            || p.desired_generation != c.desired_generation
            || p.preinfusion.generation != c.preinfusion.generation
            || !same(&p.shot_id, &c.shot_id)
        {
            return false;
        }
        c.preinfusion.fail(4);
        c.desired_percent = 0;
        c.desired_valid = 1;
        next(&mut c.desired_generation);
        p.preinfusion = c.preinfusion;
        p.desired_percent = 0;
        p.desired_valid = 1;
        p.desired_generation = c.desired_generation;
        true
    }
}

impl Workspace {
    #[cfg(any(target_arch = "xtensa", feature = "machine-host"))]
    pub(crate) fn initialize(&mut self) {
        // Startup supplies a fresh, zeroed PSRAM allocation exactly once.
        self.pending = Pending::EMPTY;
        self.runtime.model_revision = u32::MAX;
        self.runtime.settings_revision = u32::MAX;
        self.runtime.revision = u32::MAX;
        self.runtime.shot_revision = u32::MAX;
        self.runtime.debug_slot = -1;
    }

    fn lock(&mut self) -> Locked<'_> {
        let mut slot = MaybeUninit::uninit();
        // coffee_brew_enter initializes all fields and retains the lock until Drop.
        let access = unsafe {
            coffee_brew_enter(&mut slot);
            slot.assume_init()
        };
        Locked {
            workspace: self,
            access,
        }
    }

    fn execute(&mut self, input: &Snapshot, Prepared(old): Prepared) -> Calculated {
        let t = &mut self.runtime;
        let p = &t.candidate;
        let m = &input.pump_measurements;
        if t.id[0] != 0
            && (input.shot_live.phase != LIVE_MACHINE || !same(&t.id, &input.shot_live.shot_id))
            && (m.auto_stop_pending == 0 || m.auto_stop_complete != 0)
        {
            coffee_brew_capture(
                &mut t.debug_slot,
                false,
                &t.id,
                p.flow_revision,
                t.model_revision,
                t.start,
                input.input.now_us,
                &p.flow_settings,
                &t.model,
                &t.learner.candidate,
            );
        }
        self.calculate(input);
        self.retain(&old.id);
        let t = &mut self.runtime;
        if self.result.started != 0 && t.debug_slot < 0 {
            let p = &t.candidate;
            coffee_brew_capture(
                &mut t.debug_slot,
                true,
                &p.shot_id,
                p.flow_shot_revision,
                t.model_revision,
                t.start,
                input.input.now_us,
                &p.flow.settings,
                &t.model,
                &t.prior,
            );
        }
        Calculated(old)
    }

    #[inline(never)]
    fn finish(&mut self, now: u64, mut receipt: Commit) {
        let t = &mut self.runtime;
        let r = &mut self.result;
        let c = &mut t.candidate;
        if receipt.completed {
            coffee_data_plane_control_owner_wake();
        }
        if r.changes() && r.status.profile_active != 0 {
            t.next_profile.off = (r.status.profile_pump == 0 || c.desired_percent == 0) as u8;
            t.profile = t.next_profile;
            if r.trace.reason != 0 {
                coffee_brew_trace(now, &c.shot_id, &r.trace);
            }
        } else if r.ended != 0 && t.profile.shot != 0 {
            t.profile = Profile::default();
        }
        if r.pre_clear != 0 {
            coffee_uart_preinfusion_update(&r.clear_id, r.clear_generation, false, false);
        } else if r.pre_changed != 0 && c.shot_active != 0 && c.preinfusion.enabled != 0 {
            let enabled = r.pre_enabled != 0;
            let ready =
                coffee_uart_preinfusion_update(&c.shot_id, c.preinfusion.generation, true, enabled);
            if !ready && enabled && self.lock().conflict(receipt.generation) {
                self.result.status.preinfusion.failure_reason = 4;
                self.result.status.preinfusion.stop_request_failed =
                    self.runtime.candidate.preinfusion.stop_failed;
                receipt.notify = true;
            }
        }
        let r = &self.result;
        coffee_brew_finish_decision(
            r.cancel_stop,
            self.runtime.debug_slot,
            (r.debug_valid != 0).then_some(&r.debug),
            &self.runtime.candidate.shot_id,
            receipt.notify,
        );
    }

    // Drop both the prepared fence and the calculation frame before
    // entering the event queue, including its deepest error path.
    #[inline(never)]
    fn transact(&mut self, input: &Snapshot) -> Option<Commit> {
        let prepared = self.lock().prepare(input);
        let calculated = self.execute(input, prepared);
        self.lock().commit(input, calculated)
    }

    pub(crate) fn step(&mut self, input: &Snapshot) -> Option<&PumpDecision> {
        let receipt = self.transact(input)?;
        self.finish(input.input.now_us, receipt);
        Some(&self.result.status)
    }
}
