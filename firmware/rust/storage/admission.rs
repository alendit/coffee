//! One storage-task staging area, including identities that must stay
//! discarded when loss, discard and START arrive out of order. Rust lends
//! SQLite a read-only row for one operation and waits for its receipt.
use crate::{
    recorder::{constants::*, same_id},
    snapshots::*,
};
use core::ffi::{CStr, c_char};
mod pending;
mod validation;
include!(concat!(env!("OUT_DIR"), "/storage_commands.rs"));

const OK: i32 = 0;
const NOT_FOUND: i32 = 12;
const CONSTRAINT: i32 = 19;
const MISUSE: i32 = 21;
const DROPPED: i32 = 0x10000;
const MAX_TIME: u64 = i64::MAX as u64;
type Failure = (i32, Option<&'static CStr>);
const INVALID: Failure = (MISUSE, None);

#[derive(Clone, Copy, PartialEq)]
#[repr(u8)]
enum Phase {
    Idle,
    Pending,
    Finalizing,
}

#[derive(Clone, Copy)]
#[repr(u8)]
enum Step {
    Dispatch,
    Replace,
    Discard,
    Drop,
    Clear,
    Cleanup,
    Orphans,
    FinishDrop,
    Begun,
    Written,
    Finalized,
    Late,
    Dropped,
    Finish,
}

// The database adapter constructs this once in a zero-filled PSRAM slot.
// Zero is the Idle phase with no outstanding operation and empty tombstones.
#[repr(C)]
pub struct Admission {
    dropped: [[u8; ID_BYTES]; 16],
    saved_error: i32,
    next: u8,
    phase: Phase,
    step: Step,
    observed: bool,
}
const _: () = assert!(size_of::<Admission>() <= STORAGE_BYTES && align_of::<Admission>() <= 8);

#[unsafe(no_mangle)]
pub extern "C" fn coffee_shot_event_has_minimum_duration(event: Option<&ShotEvent>) -> bool {
    let Some(e) = event else {
        return false;
    };
    if e.event_at_us.saturating_sub(e.start.start_monotonic_us) < MINIMUM_DURATION_US {
        return false;
    }
    match e.kind {
        EVENT_SAMPLE => {
            e.cycle_count == 5
                && e.interval_end_us == e.event_at_us
                && e.interval_start_us <= e.interval_end_us
                && e.quality_flags & QUALITY_SEQUENCE_GAP == 0
        }
        EVENT_TERMINAL => {
            e.expected_sequence == e.sequence && matches!(e.terminal_status, COMPLETE | INCOMPLETE)
        }
        _ => false,
    }
}

// Choose the continuation once, from the complete queue entry and the
// matching generation of the loss latch. Only a successful write publishes.
#[unsafe(no_mangle)]
pub extern "C" fn coffee_storage_route(event: &ShotEvent, loss: Option<&ShotLoss>) -> u8 {
    let tail = &event.scale_metrics;
    let open = tail.scale_tail_reason == SCALE_TAIL_OPEN;
    let closing = match event.kind {
        EVENT_DISCARD => true,
        EVENT_TERMINAL => tail.has_scale_tail_reason == 0 || !open,
        EVENT_SCALE_UPDATE => {
            tail.has_scale_tail_reason != 0 && tail.has_scale_tail_end != 0 && !open
        }
        EVENT_THERMAL => {
            // The producer initializes the thermal member for this event tag.
            return if unsafe { event.payload.thermal.phase } == THERMAL_CLOSE {
                SCHEDULE_FIT
            } else {
                RECORD_ONLY
            };
        }
        _ => false,
    };
    if !closing {
        return RECORD_ONLY;
    }
    if loss.is_some_and(|l| {
        same_id(&event.start.id, &l.start.id)
            || (l.has_secondary != 0 && same_id(&event.start.id, &l.secondary_start.id))
    }) {
        return RECOVER_LOSS;
    }
    if event.kind != EVENT_DISCARD && matches!(event.terminal_status, COMPLETE | INCOMPLETE) {
        PUBLISH_HISTORY
    } else {
        RECORD_ONLY
    }
}

fn matches_start(a: &Start, b: &Start) -> bool {
    same_id(&a.id, &b.id)
        && same_id(&a.recipe_id, &b.recipe_id)
        && a.recipe_revision == b.recipe_revision
        && a.preinfusion_enabled == b.preinfusion_enabled
        && a.requested_monotonic_us == b.requested_monotonic_us
        && a.admission_monotonic_us == b.admission_monotonic_us
        && a.start_monotonic_us == b.start_monotonic_us
}

impl Admission {
    fn has(&self, id: &[u8]) -> bool {
        self.dropped
            .iter()
            .any(|entry| entry[0] != 0 && same_id(id, entry))
    }

    fn keep_out(&mut self, id: &[u8; ID_BYTES]) {
        if self.has(id) {
            return;
        }
        let index = usize::from(self.next) % self.dropped.len();
        self.dropped[index] = *id;
        self.next = (index.wrapping_add(1) % self.dropped.len()) as u8;
    }

    fn reset(&mut self, row: &mut StagedShot) {
        row.start = Start::EMPTY;
        row.profile_trace_count = 0;
        row.pending = 0;
        row.stop_reason[0] = 0;
        self.phase = Phase::Idle;
        self.observed = false;
    }

    fn begin(&mut self, row: &mut StagedShot, e: &ShotEvent) {
        row.start = e.start;
        row.pending = 1;
        row.last_sequence = e.sequence;
        row.sequence_contiguous = 1;
        row.status = ACTIVE;
        row.has_end = 0;
        row.end_us = 0;
        row.quality_flags = 0;
        row.scale_quality_flags = 0;
        row.scale_metrics = Metrics::EMPTY;
        row.preinfusion = Preinfusion::EMPTY;
        self.phase = Phase::Pending;
    }

    fn issue(&mut self, step: Step, action: u8) -> u8 {
        self.step = step;
        action
    }

    fn clear(&mut self, row: &StagedShot, next: Step) -> u8 {
        self.keep_out(&row.start.id);
        self.issue(next, CLEAR)
    }

    fn cleanup(&mut self, row: &StagedShot, code: i32, rollback: bool) -> u8 {
        self.saved_error = code;
        self.keep_out(&row.start.id);
        self.issue(Step::Cleanup, if rollback { ROLLBACK } else { CLEAR })
    }
}

struct Turn<'a> {
    reply: &'a mut SqlReceipt,
    message: &'a mut *const c_char,
}

impl Turn<'_> {
    fn finish(&mut self, code: i32) -> u8 {
        self.reply.code = code;
        DONE
    }

    fn report(&mut self, reason: &'static CStr) {
        *self.message = reason.as_ptr();
    }

    fn loss(&mut self, a: &mut Admission, row: &StagedShot, loss: &ShotLoss) -> u8 {
        if !validation::start(&loss.start) || loss.failed_at_us > MAX_TIME {
            return self.finish(MISUSE);
        }
        if a.phase != Phase::Idle && same_id(&row.start.id, &loss.start.id) {
            return a.clear(row, Step::Drop);
        }
        a.keep_out(&loss.start.id);
        self.finish(DROPPED)
    }

    fn dispatch(&mut self, a: &mut Admission, row: &mut StagedShot, e: &ShotEvent) -> u8 {
        let start = &e.start;
        let idle = a.phase == Phase::Idle;
        let same = !idle && matches_start(&row.start, start);
        let pending = a.phase == Phase::Pending && same;
        match e.kind {
            EVENT_START => {
                self.report(c"");
                if e.sequence != 1
                    || start.start_monotonic_us != e.event_at_us
                    || !validation::start(start)
                {
                    return self.finish(MISUSE);
                }
                if a.has(&start.id) {
                    return self.finish(OK);
                }
                if !idle {
                    if same_id(&row.start.id, &start.id) {
                        return self.finish(CONSTRAINT);
                    }
                    return a.clear(row, Step::Replace);
                }
                a.begin(row, e);
                return self.finish(OK);
            }
            EVENT_DISCARD => {
                if !validation::start(start)
                    || !(start.start_monotonic_us..=MAX_TIME).contains(&e.event_at_us)
                {
                    return self.finish(MISUSE);
                }
                if same && !a.has(&start.id) {
                    return a.clear(row, Step::Discard);
                }
                a.keep_out(&start.id);
                return a.issue(Step::Orphans, if idle { PURGE_IDLE } else { PURGE });
            }
            EVENT_THERMAL => {
                // A thermal event always carries a thermal sample, even
                // for provisional observations before the machine starts.
                let sample = unsafe { &e.payload.thermal };
                if !validation::thermal(e, sample) {
                    return self.finish(MISUSE);
                }
                let provisional =
                    idle && matches!(sample.phase, THERMAL_PRE_CONTEXT | THERMAL_LOADING);
                return a.issue(
                    Step::Finish,
                    if pending || provisional {
                        THERMAL_PENDING
                    } else {
                        THERMAL_DURABLE
                    },
                );
            }
            EVENT_PROFILE => {
                if pending {
                    if let Some(slot) = row
                        .profile_trace
                        .get_mut(usize::from(row.profile_trace_count))
                    {
                        // Only the profile command selects this wire member.
                        *slot = unsafe { e.detail.profile };
                        row.profile_trace_count = row.profile_trace_count.wrapping_add(1);
                    }
                }
                return self.finish(OK);
            }
            _ => {}
        }
        if !validation::start(start) {
            return self.finish(MISUSE);
        }
        if e.kind == EVENT_PRESSURE && !pending {
            if !validation::pressure(e) {
                return self.finish(MISUSE);
            }
            return a.issue(Step::Late, LATE_READ);
        }
        if a.has(&start.id) {
            return self.finish(OK);
        }
        if !same {
            if !idle && same_id(&row.start.id, &start.id) {
                return a.clear(row, Step::Drop);
            }
            a.keep_out(&start.id);
            return self.finish(OK);
        }
        if !pending {
            return self.finish(OK);
        }
        if !(start.start_monotonic_us..=MAX_TIME).contains(&e.event_at_us) {
            return self.finish(MISUSE);
        }
        a.observed |= coffee_shot_event_has_minimum_duration(Some(e));
        if e.kind == EVENT_TERMINAL && !a.observed {
            return a.clear(row, Step::Clear);
        }
        if !(1..=MAX_TIME).contains(&e.sequence) {
            return a.cleanup(row, MISUSE, false);
        }
        if e.sequence <= row.last_sequence {
            self.report(c"duplicate or reordered shot event");
            return a.cleanup(row, CONSTRAINT, false);
        }
        a.issue(Step::Begun, BEGIN)
    }

    fn late(&mut self, a: &mut Admission, e: &ShotEvent) -> u8 {
        if self.reply.code == NOT_FOUND {
            // An unqualified shot has no durable pressure history.
            self.report(c"");
            return self.finish(OK);
        }
        if self.reply.code != OK {
            return DONE;
        }
        let time = e.event_at_us;
        let r = &mut self.reply;
        if e.sequence <= r.previous_sequence as u64 {
            self.report(c"duplicate or reordered pressure event");
            return a.issue(Step::Finish, LATE_ABORT);
        }
        if time < r.start_us
            || (r.has_end != 0
                && time > r.end_us
                && r.tail_reason != SCALE_TAIL_OPEN
                && time > r.tail_end_us)
            || (r.status == INTERRUPTED && r.has_end == 0)
        {
            self.report(c"pressure event is outside its shot interval");
            return a.issue(Step::Finish, LATE_ABORT);
        }
        let expected = e.sequence == (r.previous_sequence as u64).wrapping_add(1);
        r.flags = if expected {
            0
        } else {
            PRESSURE_QUALITY_INGRESS_LOSS
        };
        r.contiguous &= u8::from(expected);
        a.issue(Step::Finish, LATE_WRITE)
    }

    fn written(&mut self, a: &mut Admission, row: &mut StagedShot, e: &ShotEvent) -> u8 {
        if self.reply.code != OK {
            return a.cleanup(row, self.reply.code, true);
        }
        let m = &e.scale_metrics;
        let open = m.has_scale_tail_reason != 0 && m.scale_tail_reason == SCALE_TAIL_OPEN;
        let finish = !open
            && (e.kind == EVENT_TERMINAL
                || e.kind == EVENT_SCALE_UPDATE
                    && m.has_scale_tail_reason != 0
                    && m.has_scale_tail_end != 0);
        if !finish {
            return DONE;
        }
        if !a.observed {
            return a.clear(row, Step::FinishDrop);
        }
        a.keep_out(&row.start.id);
        row.pending = 0;
        a.phase = Phase::Finalizing;
        a.issue(Step::Finalized, FINALIZE)
    }

    fn advance(
        &mut self,
        a: &mut Admission,
        row: &mut StagedShot,
        event: Option<&ShotEvent>,
        loss: Option<&ShotLoss>,
    ) -> u8 {
        let step = core::mem::replace(&mut a.step, Step::Dispatch);
        let rc = self.reply.code;
        match step {
            Step::Clear
            | Step::Replace
            | Step::Discard
            | Step::Drop
            | Step::FinishDrop
            | Step::Cleanup => {
                if rc == OK {
                    a.reset(row);
                }
                if matches!(step, Step::Cleanup) {
                    return self.finish(a.saved_error);
                }
                if rc != OK {
                    return DONE;
                }
                match step {
                    Step::Drop => return self.finish(DROPPED),
                    Step::Clear => return DONE,
                    Step::FinishDrop => return a.issue(Step::Dropped, DELETE_ORPHANS),
                    Step::Discard => return a.issue(Step::Finish, DELETE_ORPHANS),
                    _ => {}
                }
            }
            Step::Dispatch if loss.is_some() => {
                if let Some(l) = loss {
                    return self.loss(a, row, l);
                }
            }
            Step::Orphans if rc == OK => return a.issue(Step::Finish, DELETE_ORPHANS),
            Step::Orphans | Step::Finish => return DONE,
            Step::Dropped => return self.finish(DROPPED),
            Step::Finalized => {
                if self.reply.cleared != 0 {
                    a.reset(row);
                }
                return DONE;
            }
            _ => {}
        }
        let Some(e) = event else {
            return self.finish(MISUSE);
        };
        match step {
            Step::Dispatch => self.dispatch(a, row, e),
            Step::Replace => {
                a.begin(row, e);
                self.finish(DROPPED)
            }
            Step::Late => self.late(a, e),
            Step::Begun => {
                if rc != OK {
                    return a.cleanup(row, rc, false);
                }
                match row.prepare(e, self.reply) {
                    Ok(DONE) => self.written(a, row, e),
                    Ok(op) => a.issue(Step::Written, op),
                    Err((code, message)) => {
                        if let Some(msg) = message {
                            self.report(msg);
                        }
                        self.reply.code = code;
                        a.cleanup(row, code, true)
                    }
                }
            }
            Step::Written => self.written(a, row, e),
            _ => self.finish(MISUSE),
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_admission_step(
    state: Option<&mut Admission>,
    row: Option<&mut StagedShot>,
    event: Option<&ShotEvent>,
    loss: Option<&ShotLoss>,
    receipt: &mut SqlReceipt,
    message: &mut *const c_char,
) -> u8 {
    *message = core::ptr::null();
    let mut turn = Turn {
        reply: receipt,
        message,
    };
    let (Some(a), Some(row)) = (state, row) else {
        return turn.finish(
            if loss.is_some_and(|l| !validation::start(&l.start) || l.failed_at_us > MAX_TIME) {
                MISUSE
            } else {
                DROPPED
            },
        );
    };
    turn.advance(a, row, event, loss)
}
