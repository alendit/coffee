//! Receipt order is independent of request queue capacity. Only the matching
//! recording can acquire a timer or complete its native start.
#![forbid(unsafe_code)]
use super::{Cycle, LAST_SHOT, Recorder, SHOT, Signals};
use crate::{
    brew::{
        profile::FINISH,
        recipes::{
            ADMISSION, CANCEL, Deferred, NORMAL_START, PUMP_ON, REQUEST, START, STOP, WEIGHT_STOP,
        },
    },
    pump::state::Access,
    recorder::{
        Recording,
        constants::{COMPLETE, INTERRUPTED},
        cycle_adapter::waiting,
        same_id,
    },
    snapshots::{RecipeEvent, Start, TraceEntry},
};

const PREDICTIVE_YIELD: u8 = 4;

impl Cycle {
    pub(in crate::recorder) fn drain(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        pending: &mut Deferred,
    ) -> bool {
        let ready = Access::enter()
            .recipes()
            .deferred(self.native_shot_timer_owned != 0, pending);
        if !ready {
            return false;
        }
        // A START ahead of a deferred STOP must finish first. Once the
        // timer is owned, unrelated sensor traffic cannot defer this stop.
        if pending.wait_start && waiting() {
            return false;
        }
        self.terminal(s, rec, &pending.event, &pending.reason);
        true
    }

    pub(in crate::recorder) fn recover(&mut self, s: &mut Signals, recording: &mut Recording) {
        let Recording {
            recorder: rec,
            recovery: event,
            pending,
        } = recording;
        let recovery = Access::enter().recipes().take_recovery(event);
        let Some((admission, start)) = recovery else {
            return;
        };
        if self.native_shot_timer_owned != 0
            && same_id(&self.native_shot_id, &event.provisional_shot_id)
        {
            return;
        }
        self.request(s, rec, event, pending);
        if admission != 0 {
            rec.native_admission(admission);
        }
        if start != 0 {
            event.kind = START;
            event.at_us = start;
            self.start(s, rec, event);
        }
    }

    fn request(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        event: &RecipeEvent,
        pending: &mut Deferred,
    ) {
        self.drain(s, rec, pending);
        self.provisional(rec, event);
    }

    #[inline(never)]
    fn provisional(&mut self, rec: &mut Recorder, event: &RecipeEvent) {
        let mut start = Start::EMPTY;
        {
            let mut guard = Access::enter();
            if !guard.recipes().provisional(event, &mut start) {
                return;
            }
            crate::identity_adapter::for_brew(&guard).record(&mut start);
        }
        self.native_shot_id = start.id;
        rec.native_request(event.at_us, Some(&event.provisional_shot_id), Some(&start));
    }

    fn matches(&self, id: &[u8; 33]) -> bool {
        id[0] != 0 && same_id(&self.native_shot_id, id)
    }

    fn start(&mut self, s: &mut Signals, rec: &mut Recorder, event: &RecipeEvent) {
        let at = event.at_us;
        if self.native_shot_start_us == at || !self.matches(&event.provisional_shot_id) {
            return;
        }
        let current = Access::enter().recipes().start_matches(event);
        if !current {
            return;
        }
        self.shot_started_us = at;
        self.last_shot_ms = 0;
        self.native_shot_start_us = at;
        self.native_shot_stop_us = 0;
        self.native_shot_timer_owned = 1;
        self.suppress_egress_brew_edges = 1;
        self.brew_active = 1;
        s.timer_state = SHOT;
        s.timer_known = 1;
        rec.native_start(at);
    }

    pub(in crate::recorder) fn event(
        &mut self,
        s: &mut Signals,
        recording: &mut Recording,
        e: &RecipeEvent,
        trace: Option<&TraceEntry>,
        reason: Option<&[u8; 64]>,
    ) {
        let rec = &mut recording.recorder;
        let at = e.at_us;
        if at == 0 {
            return;
        }
        let id = &e.provisional_shot_id;
        let matched = self.matches(id);
        match e.kind {
            REQUEST => self.request(s, rec, e, &mut recording.pending),
            START => self.start(s, rec, e),
            ADMISSION if matched => rec.native_admission(at),
            NORMAL_START if matched => rec.native_normal_brew_start(at),
            PUMP_ON => {
                if let Some(trace) = trace {
                    rec.profile_transition(id, at, trace);
                }
            }
            STOP | WEIGHT_STOP | CANCEL => {
                if let Some(reason) = reason {
                    self.terminal(s, rec, e, reason);
                }
            }
            _ => (),
        }
    }

    #[inline(never)]
    fn predictive(rec: &mut Recorder, at: u64) {
        let snapshot = {
            let mut guard = Access::enter();
            let recipes = guard.recipes();
            if recipes.status().progress.decision.profile_active != 0 {
                let mut trace = recipes.trace(PREDICTIVE_YIELD);
                trace.action = FINISH as u8;
                Some((guard.shot_id(), trace))
            } else {
                None
            }
        };
        if let Some((id, trace)) = snapshot {
            rec.profile_transition(&id, at, &trace);
        }
    }

    #[inline(never)]
    fn terminal(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        e: &RecipeEvent,
        reason: &[u8; 64],
    ) {
        let at = e.at_us;
        let matched = self.matches(&e.provisional_shot_id);
        if e.kind == CANCEL {
            if matched && self.native_shot_timer_owned == 0 {
                rec.native_cancel(at);
                self.native_shot_id[0] = 0;
            }
        } else {
            if e.kind == WEIGHT_STOP {
                Self::predictive(rec, at);
            }
            let owned = self.native_shot_timer_owned != 0;
            if matched && (!owned || at >= self.native_shot_start_us) {
                let status = if e.terminal_status == COMPLETE {
                    COMPLETE
                } else {
                    INTERRUPTED
                };
                rec.native_stop(at, status, e.thermal_close_reason, reason);
                self.native_shot_id[0] = 0;
                if owned {
                    self.last_shot_ms = ((at - self.native_shot_start_us) / 1000) as u32;
                    self.shot_started_us = 0;
                    self.native_shot_stop_us = at;
                    self.native_shot_timer_owned = 0;
                    self.brew_active = 0;
                    s.timer_state = LAST_SHOT;
                    s.timer_known = 1;
                }
            }
        }
        // Recording may have reentered the shared data plane. A late
        // receipt only clears the terminal with the same identity.
        Access::enter().recipes().receipt(e, true);
    }
}
