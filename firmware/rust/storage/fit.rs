//! Post-shot calibration. Seek at most one bounded page per turn. Keep the
//! trial accumulators across turns, never a statement, row or transaction.
#![forbid(unsafe_code)]
use super::{
    history::Window,
    learning::{DELAY_UNIDENTIFIABLE, SEED_DELAY_MS},
    sqlite_adapter::Store,
};
use crate::{
    recorder::constants::{
        COMPLETE, INTERRUPTED, THERMAL_CLOSE, THERMAL_CLOSE_STEAM, THERMAL_CLOSE_WATER,
    },
    snapshots::{ModelFit, ShotRecord, Start, TemperatureLearning, ThermalRecord},
    thermal::{Workspace, trial::*},
};

include!(concat!(env!("OUT_DIR"), "/calibration_constants.rs"));
const PAGE: u16 = 64;
const GRID: usize = 31;
#[repr(C)]
pub(super) struct Calibration {
    learned: TemperatureLearning,
    trials: [Workspace; GRID],
    prior: Workspace,
    start: Start,
    close_reason: u8,
    next_index: u32,
    fit: ModelFit,
    best: ModelFit,
    candidate: ModelFit,
    detail: ShotRecord,
    rows: [ThermalRecord; PAGE as usize],
}

impl Calibration {
    pub(super) fn begin(&mut self, start: &Start, reason: u8) {
        self.start = *start;
        self.close_reason = reason;
    }

    #[inline(never)]
    fn initialize(&mut self, db: &mut Store) {
        if db.load_temperature(&mut self.learned).is_err() {
            self.fit.reason = STORAGE_ERROR;
        } else if db.detail_shot(&self.start.id, &mut self.detail).is_err() {
            self.fit.reason = MISSING;
        } else if self.detail.status == INTERRUPTED {
            self.fit.reason = match self.close_reason {
                THERMAL_CLOSE_STEAM | THERMAL_CLOSE_WATER => MODE_PREEMPTED,
                _ => MISSING,
            };
        } else if self.detail.status != COMPLETE {
            self.fit.reason = INSUFFICIENT;
        } else {
            let request = self.start.requested_monotonic_us;
            for (i, w) in self.trials.iter_mut().enumerate() {
                w.configure(i as u32 * 1000, request);
            }
            self.prior.configure(
                if self.learned.thermal_model_available != 0 {
                    self.learned.heater_delay_ms
                } else {
                    SEED_DELAY_MS
                },
                request,
            );
        }
    }

    #[inline(never)]
    fn read_page(&mut self, db: &mut Store) -> bool {
        let w = Window {
            id: &self.start.id,
            offset: 0,
            limit: PAGE,
        };
        let Ok((count, eof)) = db.thermal_page(w, self.next_index, false, &mut self.rows, |r| r)
        else {
            self.fit.reason = MISSING;
            return true;
        };
        for r in self.rows.iter().take(count.into()) {
            if r.sample.phase == THERMAL_CLOSE {
                return true;
            }
            // Reject a corrupt index that would wrap and replay the trace forever.
            let Some(next) = r
                .trace_index
                .checked_add(1)
                .filter(|&v| v > self.next_index)
            else {
                self.fit.reason = MISSING;
                return true;
            };
            for trial in &mut self.trials {
                observe(trial, r.at_us, &r.sample);
            }
            observe(&mut self.prior, r.at_us, &r.sample);
            self.next_index = next;
        }
        count == 0 || eof != 0
    }

    #[inline(never)]
    fn choose(&mut self) {
        let best = &mut self.best;
        let f = &mut self.fit;
        let c = &mut self.candidate;
        let mut second = None;
        let mut reason = INSUFFICIENT;
        for (index, trial) in self.trials.iter().enumerate() {
            *c = ModelFit::EMPTY;
            let accepted = finish(trial, c);
            if c.sample_count > f.sample_count {
                f.sample_count = c.sample_count;
                f.support_count = c.support_count;
                f.delay_grid_index = index as u32;
            }
            if accepted {
                if best.reason != ACCEPTED || c.rmse_milli_c < best.rmse_milli_c {
                    if best.reason == ACCEPTED {
                        second = Some(best.rmse_milli_c);
                    }
                    *best = *c;
                } else if second.is_none_or(|v| c.rmse_milli_c < v) {
                    second = Some(c.rmse_milli_c);
                }
            } else if reason == INSUFFICIENT
                || matches!(c.reason, MISSING | DEGENERATE | UNPHYSICAL)
            {
                reason = c.reason;
            }
        }
        if best.reason != ACCEPTED {
            f.reason = reason;
        } else if second.is_some_and(|v| v <= best.rmse_milli_c.saturating_add(1)) {
            // At 1 mC resolution these delays are indistinguishable. Refit
            // gain on the (possibly off-grid) prior and retain its delay.
            *c = ModelFit::EMPTY;
            if finish(&self.prior, c) {
                *f = *c;
                f.reason = DELAY_UNIDENTIFIABLE;
            } else {
                f.reason = if c.reason == 0 { DEGENERATE } else { c.reason };
                f.rmse_milli_c = c.rmse_milli_c;
                f.support_count = c.support_count;
                f.sample_count = c.sample_count;
                f.delay_grid_index = self.prior.delay / 1000;
            }
        } else {
            *f = *best;
        }
    }

    // Advance a single page. No SQLite operation runs under the reader
    // lock. A second check after the calculation avoids a stale write.
    #[inline(always)]
    pub(super) fn step(&mut self, db: &mut Store) -> i32 {
        use super::corrections_adapter as learning;
        if learning::resetting() {
            db.finish_fit();
            return -1;
        }
        if !self.calculate(db) {
            return -1;
        }
        let result = if learning::resetting() {
            -1
        } else {
            match db.update_temperature(&mut self.learned, Some(&self.fit), b"\0") {
                Ok(()) => {
                    learning::fit(Ok(&self.learned));
                    0
                }
                Err(code) => {
                    learning::fit(Err(db
                        .diagnostic()
                        .unwrap_or(c"thermal response fit state could not be written")));
                    code
                }
            }
        };
        db.finish_fit();
        result
    }

    fn calculate(&mut self, db: &mut Store) -> bool {
        if self.next_index == 0 {
            self.initialize(db);
        }
        if self.fit.reason == 0 {
            if !self.read_page(db) {
                return false;
            }
            if self.fit.reason == 0 {
                self.choose();
            }
        }
        self.fit.shot_id = self.start.id;
        self.fit.recipe_id = self.start.recipe_id;
        self.fit.recipe_revision = self.start.recipe_revision;
        true
    }
}
