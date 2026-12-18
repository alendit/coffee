//! Receipt order is independent of request queue capacity. Only the matching
//! recording can acquire a timer or complete its native start.
#![forbid(unsafe_code)]
use super::{Cycle, LAST_SHOT, Recorder, SHOT, Signals};
use crate::{
    brew::{
        profile::FINISH,
        recipes::{ADMISSION, CANCEL, NORMAL_START, PUMP_ON, REQUEST, START, STOP, WEIGHT_STOP},
    },
    recorder::{
        constants::{COMPLETE, INTERRUPTED},
        same_id,
    },
    snapshots::{RecipeEvent, Start, TraceEntry},
};

pub(in crate::recorder) struct Payload<'a> {
    pub start: Option<&'a Start>,
    pub current: bool,
    pub trace: Option<&'a TraceEntry>,
    pub pump_id: Option<&'a [u8; 33]>,
    pub reason: Option<&'a [u8; 64]>,
}
impl Cycle {
    /// True asks the recipe owner to acknowledge consumption after recording
    /// releases the queue and storage paths. Never hold its lock across emit.
    pub(in crate::recorder) fn event(
        &mut self,
        s: &mut Signals,
        rec: &mut Recorder,
        e: &RecipeEvent,
        p: Payload<'_>,
    ) -> bool {
        let at = e.at_us;
        if at == 0 {
            return false;
        }
        let id = &e.provisional_shot_id;
        let matched = id[0] != 0 && same_id(&self.native_shot_id, id);
        match e.kind {
            REQUEST => {
                if let Some(start) = p.start {
                    self.native_shot_id = start.id;
                    rec.native_request(at, Some(id), Some(start));
                }
            }
            ADMISSION if matched => rec.native_admission(at),
            START if matched && p.current && self.native_shot_start_us != at => {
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
            NORMAL_START if matched => rec.native_normal_brew_start(at),
            PUMP_ON => {
                if let Some(trace) = p.trace {
                    rec.profile_transition(id, at, trace);
                }
            }
            STOP | WEIGHT_STOP => {
                if e.kind == WEIGHT_STOP
                    && let (Some(trace), Some(pump_id)) = (p.trace, p.pump_id)
                {
                    let mut finish = *trace;
                    finish.action = FINISH as u8;
                    rec.profile_transition(pump_id, at, &finish);
                }
                let owned = self.native_shot_timer_owned != 0;
                if matched && (!owned || at >= self.native_shot_start_us) {
                    let status = if e.terminal_status == COMPLETE {
                        COMPLETE
                    } else {
                        INTERRUPTED
                    };
                    rec.native_stop(
                        at,
                        status,
                        e.thermal_close_reason,
                        p.reason.map_or(&[][..], |r| r.as_slice()),
                    );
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
                return true;
            }
            CANCEL => {
                if matched && self.native_shot_timer_owned == 0 {
                    rec.native_cancel(at);
                    self.native_shot_id[0] = 0;
                }
                return true;
            }
            _ => (),
        }
        false
    }
}
