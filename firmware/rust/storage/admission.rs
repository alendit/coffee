//! One storage-task staging area, including identities that must stay
//! discarded when loss, discard and START arrive out of order. Rust lends
//! SQLite a read-only row for one operation and waits for its receipt.
#![forbid(unsafe_code)]
use super::events::{ID_BYTES, coffee_shot_event_has_minimum_duration};
use crate::{
    recorder::{constants::*, same_id},
    snapshots::*,
};
use core::ffi::CStr;
mod execution;
mod pending;
mod validation;
mod writes;
const DONE: u8 = 0;
const CLEAR: u8 = 1;
const ROLLBACK: u8 = 2;
const PURGE: u8 = 3;
const PURGE_IDLE: u8 = 4;
const DELETE_ORPHANS: u8 = 5;
const BEGIN: u8 = 6;
const SAMPLE: u8 = 7;
const CORRECTION: u8 = 8;
const SCALE: u8 = 9;
const PRESSURE: u8 = 10;
const FINALIZE: u8 = 11;
const THERMAL_PENDING: u8 = 12;
const THERMAL_DURABLE: u8 = 13;
const LATE_READ: u8 = 14;
const LATE_ABORT: u8 = 15;
const LATE_WRITE: u8 = 16;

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
struct Admission {
    dropped: [[u8; ID_BYTES]; 16],
    saved_error: i32,
    next: u8,
    phase: Phase,
    step: Step,
    observed: bool,
}

#[derive(Default)]
struct SqlReceipt {
    previous_sequence: i64,
    start_us: u64,
    end_us: u64,
    tail_end_us: u64,
    flags: u32,
    code: i32,
    status: u8,
    has_end: u8,
    contiguous: u8,
    tail_reason: u8,
    cleared: u8,
}

struct StagedShot {
    start: Start,
    // Preserve the on-disk 20-byte records, including deterministic tail
    // padding. Never expose Rust object padding to SQLite.
    profile_trace: [[u8; 20]; 18],
    last_sequence: u64,
    end_us: u64,
    scale_metrics: Metrics,
    preinfusion: Preinfusion,
    stop_reason: [u8; 64],
    quality_flags: u32,
    scale_quality_flags: u32,
    status: u8,
    sequence_contiguous: u8,
    has_end: u8,
    profile_trace_count: u8,
    pending: u8,
}
const _: () = assert!(size_of::<TraceEntry>() == 20);

// Construct the fixed wire record directly. Dynamic slice copies pull
// in a length-mismatch panic path even for these fixed-size fields.
fn trace_record(entry: TraceEntry) -> [u8; 20] {
    let [t0, t1, t2, t3] = entry.elapsed_ms.to_le_bytes();
    let [p0, p1, p2, p3] = entry.target.to_le_bytes();
    let [w0, w1, w2, w3] = entry.water_ml.to_le_bytes();
    [
        t0,
        t1,
        t2,
        t3,
        p0,
        p1,
        p2,
        p3,
        w0,
        w1,
        w2,
        w3,
        entry.stage,
        entry.pump,
        entry.reason,
        entry.rule,
        entry.action,
        0,
        0,
        0,
    ]
}

pub(super) struct Stage {
    state: Admission,
    row: StagedShot,
}
const _: () = assert!(size_of::<Stage>() <= 2048 && align_of::<Stage>() <= 8);

impl Stage {
    pub(super) fn pending(&self, id: &[u8]) -> bool {
        self.row.pending != 0 && same_id(&self.row.start.id, id)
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
    message: &'a mut Option<&'static CStr>,
}

impl Turn<'_> {
    fn finish(&mut self, code: i32) -> u8 {
        self.reply.code = code;
        DONE
    }

    fn report(&mut self, reason: &'static CStr) {
        *self.message = Some(reason);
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
                let Some(sample) = e.thermal_sample() else {
                    return self.finish(MISUSE);
                };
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
                        let Some(v) = e.profile_entry() else {
                            return self.finish(MISUSE);
                        };
                        *slot = trace_record(v);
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
