//! Admission consumes each synchronous result before it can request
//! further I/O. Only a completed transaction makes a staged shot durable.
use super::*;
use crate::storage::{
    database as tx,
    queries::Query::{self, *},
    sqlite_adapter::Store,
};

type Outcome = Result<(), i32>;
fn result(code: i32) -> Outcome {
    if code == OK { Ok(()) } else { Err(code) }
}
fn code(outcome: Outcome) -> i32 {
    outcome.err().unwrap_or(OK)
}

impl Store {
    fn request(&mut self, op: u8) -> Outcome {
        result(self.transaction(op, OK))
    }

    pub(in crate::storage) fn write_transaction(
        &mut self,
        write: impl FnOnce(&mut Self) -> Outcome,
    ) -> Outcome {
        self.request(tx::BEGIN)?;
        let outcome = write(self);
        self.finish_write(outcome)
    }

    fn finish_write(&mut self, outcome: Outcome) -> Outcome {
        match outcome {
            Ok(()) => self.request(tx::COMMIT),
            Err(rc) => Err(self.transaction(tx::ABORT, rc)),
        }
    }

    fn execute_id(&mut self, query: Query, id: &[u8], op: &CStr) -> Outcome {
        self.query(query, op, |q| {
            q.text(1, id);
            q.write()
        })
    }

    fn clear(&mut self, id: &[u8]) -> Outcome {
        // Keep the cleanup plan in read-only memory during SQLite calls.
        const CLEANUP: &[(Query, &CStr)] = &[
            (ClearThermal, c"clear staged thermal samples"),
            (ClearPressure, c"clear staged pressure readings"),
            (ClearScale, c"clear staged scale readings"),
            (ClearSamples, c"clear staged machine intervals"),
            (ClearHeat, c"clear staged heat corrections"),
        ];
        for &(query, label) in CLEANUP {
            self.execute_id(query, id, label)?;
        }
        Ok(())
    }

    fn discard_current(&mut self, id: &[u8]) -> Outcome {
        self.request(tx::FLUSH)?;
        if self.connected() {
            self.clear(id)?;
        }
        Ok(())
    }

    fn delete_orphans(&mut self, id: &[u8]) -> Outcome {
        if id.first().is_none_or(|b| *b == 0) {
            return Err(MISUSE);
        }
        let present = self.query(
            ThermalOrphanCheck,
            c"read provisional thermal context",
            |q| {
                q.text(1, id);
                q.next()
            },
        )?;
        // The workspace can observe the last diagnostic even for successful
        // orphan checks, deletion and durable sequence changes. Preserve
        // those receipts, including SQLite's success detail.
        self.record(c"read provisional thermal context", OK);
        if !present {
            return Ok(());
        }
        self.request(tx::BEGIN)?;
        let outcome = self.query(
            ThermalOrphanDelete,
            c"delete provisional thermal context",
            |q| {
                q.text(1, id);
                q.text(2, id);
                q.write()
            },
        );
        if outcome.is_ok() {
            self.record(c"delete provisional thermal context", OK);
        }
        self.finish_write(outcome)
    }

    fn thermal_event(&mut self, e: &ShotEvent, pending: bool) -> Outcome {
        if pending {
            self.request(tx::BATCH)?;
            return self
                .thermal(e, true)
                .map_err(|rc| self.transaction(tx::ABORT, rc));
        }
        let owned = self.query(ThermalOwnerCheck, c"read thermal shot owner", |q| {
            q.text(1, &e.start.id);
            q.next()
        })?;
        if !owned {
            return Ok(());
        }
        self.request(tx::BEGIN)?;
        let outcome = self.thermal(e, false);
        self.finish_write(outcome)
    }

    fn sequence(&mut self, id: &[u8], reply: &mut SqlReceipt) -> Outcome {
        self.query(DurableSequence, c"read shot sequence", |q| {
            q.text(1, id);
            if !q.next()? {
                return Err(NOT_FOUND);
            }
            reply.previous_sequence = q.column(0);
            reply.status = q.column(1) as u8;
            reply.contiguous = (q.column(2) != 0) as u8;
            reply.start_us = q.column(3) as u64;
            reply.has_end = q.present(4) as u8;
            reply.end_us = q.column(4) as u64;
            reply.tail_reason = q.column(5) as u8;
            reply.tail_end_us = q.column(6) as u64;
            Ok(())
        })?;
        self.record(c"read shot sequence", OK);
        Ok(())
    }

    // End the receipt frame before packing a diagnostic snapshot.
    #[inline(never)]
    pub(in crate::storage) fn debug_owner(&mut self, id: &[u8], pending: bool) -> i32 {
        const BUSY: i32 = 5;
        let mut reply = SqlReceipt::default();
        match self.sequence(id, &mut reply) {
            Err(NOT_FOUND) => self.error(c"", if pending { BUSY } else { NOT_FOUND }),
            Err(rc) => rc,
            Ok(()) if reply.has_end == 0 || reply.end_us == 0 || reply.status == ACTIVE => BUSY,
            Ok(()) => OK,
        }
    }

    fn validate_shot(&mut self, start: &Start) -> Outcome {
        let exists = self.query(Recipe, c"read recipe revision", |q| {
            q.text(1, &start.recipe_id);
            q.int(2, start.recipe_revision as i64);
            q.next()
        })?;
        if !exists {
            return Err(self.error(c"shot references an unknown recipe revision", CONSTRAINT));
        }
        match self.sequence(&start.id, &mut SqlReceipt::default()) {
            Ok(()) => Err(self.error(c"shot ID already exists", CONSTRAINT)),
            Err(NOT_FOUND) => Ok(()),
            Err(rc) => Err(rc),
        }
    }

    fn append_late(&mut self, e: &ShotEvent, r: &SqlReceipt) -> Outcome {
        let id = &e.start.id;
        self.pressure(e, r.flags)?;
        self.execute_id(LateSamplesCopy, id, c"copy late pressure machine intervals")?;
        self.execute_id(PressureAggregate, id, c"aggregate late pressure history")?;
        self.query(
            DurablePressureSequenceUpdate,
            c"update durable pressure shot sequence",
            |q| {
                q.int(1, e.sequence as i64);
                q.int(2, (r.contiguous != 0) as i64);
                q.text(3, id);
                q.write()
            },
        )?;
        if self.changes() != 1 {
            return Err(NOT_FOUND);
        }
        self.record(c"update durable pressure shot sequence", OK);
        self.clear(id)
    }

    fn copy_rows(&mut self, row: &StagedShot) -> Outcome {
        let id = &row.start.id;
        row.insert(self)?;
        self.apply_heat(id)?;
        self.execute_id(SamplesCopy, id, c"copy staged machine intervals")?;
        self.execute_id(ThermalSamplesCopy, id, c"copy staged thermal context")?;
        self.execute_id(PressureAggregate, id, c"aggregate pressure history")?;
        let cadence = self.query(TailCadence, c"read scale tail cadence", |q| {
            q.text(1, id);
            Ok(if q.next()? { q.column(0) } else { 0 })
        })?;
        self.query(ScaleAggregate, c"aggregate scale history", |q| {
            q.text(1, id);
            q.int(2, cadence);
            q.write()
        })
    }

    fn finalize_shot(&mut self, row: &StagedShot, r: &mut SqlReceipt) -> Outcome {
        if let Err(rc) = self.request(tx::FLUSH) {
            r.cleared = 1;
            return Err(rc);
        }
        let id = &row.start.id;
        let outcome = self
            .validate_shot(&row.start)
            .and_then(|_| self.request(tx::BEGIN))
            .and_then(|_| {
                if let Err(rc) = self.copy_rows(row) {
                    self.transaction(tx::ABORT_FINAL, rc);
                    return Err(rc);
                }
                self.request(tx::COMMIT)
            })
            .and_then(|_| self.clear(id));
        // Preserve the first failure if the cleanup attempt also fails.
        r.cleared = (outcome.is_ok() || self.discard_current(id).is_ok()) as u8;
        outcome
    }

    fn perform_admission(
        &mut self,
        op: u8,
        row: &StagedShot,
        event: Option<&ShotEvent>,
        reply: &mut SqlReceipt,
    ) -> Outcome {
        if op == ROLLBACK {
            self.transaction(tx::ABORT_BATCH, reply.code);
        }
        if matches!(op, ROLLBACK | CLEAR) {
            return self.discard_current(&row.start.id);
        }
        let Some(e) = event else {
            self.drain();
            return Err(MISUSE);
        };
        match op {
            PURGE | PURGE_IDLE => {
                self.clear(&e.start.id)?;
                if op == PURGE_IDLE {
                    self.request(tx::FLUSH)?;
                }
                Ok(())
            }
            DELETE_ORPHANS => self.delete_orphans(&e.start.id),
            BEGIN => self.request(tx::BATCH),
            SAMPLE => self.sample(e),
            CORRECTION => self.correction(e),
            SCALE => self.scale(e, reply.flags),
            PRESSURE => self.pressure(e, reply.flags),
            FINALIZE => self.error_scope(|db| db.finalize_shot(row, reply)),
            THERMAL_PENDING | THERMAL_DURABLE => self.thermal_event(e, op == THERMAL_PENDING),
            LATE_READ => {
                self.request(tx::BEGIN)?;
                self.sequence(&e.start.id, reply)
                    .map_err(|rc| self.transaction(tx::ABORT, rc))
            }
            LATE_ABORT => Err(self.transaction(tx::ABORT, CONSTRAINT)),
            LATE_WRITE => {
                let outcome = self.append_late(e, reply);
                self.finish_write(outcome)
            }
            _ => {
                self.drain();
                Err(MISUSE)
            }
        }
    }

    pub(in crate::storage) fn run_admission(
        &mut self,
        stage: Option<&mut Stage>,
        event: Option<&ShotEvent>,
        loss: Option<&ShotLoss>,
    ) -> i32 {
        let Some(Stage { state, row }) = stage else {
            return if loss
                .is_some_and(|l| !validation::start(&l.start) || l.failed_at_us > MAX_TIME)
            {
                MISUSE
            } else {
                DROPPED
            };
        };
        let mut reply = SqlReceipt::default();
        // Longest turn: BEGIN, write, discard, remove orphans, DONE.
        for _ in 0..5 {
            let mut message = None;
            let op = Turn {
                reply: &mut reply,
                message: &mut message,
            }
            .advance(state, row, event, loss);
            if let Some(reason) = message {
                self.error(reason, reply.code);
            }
            if op == DONE {
                return reply.code;
            }
            reply.code = code(self.perform_admission(op, row, event, &mut reply));
        }
        self.drain();
        MISUSE
    }
}
