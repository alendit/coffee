//! Validate queue admission once. Selection and editing stay available
//! while a shot is live. Only the storage task borrows a profile or the DB.
#![forbid(unsafe_code)]
use super::request_adapter::Request;
include!(concat!(env!("OUT_DIR"), "/query_codes.rs"));

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Category {
    Recipe,
    Shot,
    Stop,
    Temperature,
}

// Keep the queue scan in the freestanding owner. Pulling the standard
// library's out-of-line memchr into the static archive requires unwinding.
fn terminated(bytes: &[u8]) -> bool {
    for &byte in bytes {
        if byte == 0 {
            return true;
        }
    }
    false
}

impl Request {
    fn admission(&self) -> Option<Category> {
        use Category::*;
        let has_id = self.id[0] != 0;
        let page = |max| self.offset <= 100_000 && (1..=max).contains(&self.limit);
        match self.kind() {
            RECIPE_CREATE | RECIPE_REVISE => Some(Recipe),
            RECIPE_SELECT | RECIPE_DETAIL | RECIPE_ARCHIVE => has_id.then_some(Recipe),
            RECIPE_PAGE => page(RECIPE_PAGE_MAX).then_some(Recipe),
            SHOT_PAGE => page(SHOT_PAGE_MAX).then_some(Shot),
            SHOT_STATISTICS_PAGE => {
                let q = self.statistics()?;
                let valid = q.from_utc_us >= 0
                    && q.to_utc_us > q.from_utc_us
                    && (1..=SHOT_STATISTICS_PAGE_MAX).contains(&self.limit)
                    && q.snapshot_rowid >= 0
                    && (q.has_snapshot != 0 || q.snapshot_rowid == 0)
                    && (q.has_cursor != 0) == has_id
                    && (!has_id
                        || (q.has_snapshot != 0
                            && (q.from_utc_us..q.to_utc_us).contains(&q.cursor_start_utc_us)));
                valid.then_some(Shot)
            }
            SHOT_DETAIL | REVIEW_GET | REVIEW_SAVE => has_id.then_some(Shot),
            SHOT_SAMPLES => (has_id && page(SHOT_SAMPLE_PAGE_MAX)).then_some(Shot),
            SHOT_SCALE_EVENTS => (has_id && page(SHOT_SCALE_EVENT_PAGE_MAX)).then_some(Shot),
            SHOT_PRESSURE_EVENTS => (has_id && page(SHOT_PRESSURE_EVENT_PAGE_MAX)).then_some(Shot),
            FLOW_DEBUG_PAGE => (has_id && page(4)).then_some(Shot),
            RECORDING_SAMPLES | RECORDING_SCALE_EVENTS | RECORDING_PRESSURE_EVENTS => {
                let max = match self.recording_columns {
                    0 => SHOT_RECORDING_PAGE_MAX,
                    1 | 2 => SHOT_RECORDING_COLUMNS_PAGE_MAX,
                    _ => return None,
                };
                (has_id && page(max)).then_some(Shot)
            }
            STOP_LEARNING_UPDATE => {
                let u = self.update()?;
                (u.profile_key[0] != 0
                    && terminated(&u.profile_key)
                    && u.shot_id[0] != 0
                    && terminated(&u.shot_id)
                    && u.target_cg > 0
                    && u.final_yield_cg >= 0)
                    .then_some(Stop)
            }
            STOP_LEARNING_RESET => terminated(self.stop_key()?).then_some(Stop),
            TEMPERATURE_LEARNING_RESET => {
                terminated(self.temperature_key()?).then_some(Temperature)
            }
            _ => None,
        }
    }
}

impl super::request_adapter::queue::Pending {
    pub(super) fn submit(self) -> u32 {
        use super::corrections_adapter as learning;
        use crate::job_adapter::payload as jobs;
        use Category::*;
        let Some(kind) = self.request().admission() else {
            return 0;
        };
        if !self.ready() {
            if kind == Temperature {
                learning::unavailable();
            }
            return 0;
        }
        let id = jobs::begin(if kind == Recipe { 5 } else { 6 });
        let time = jobs::now();
        if matches!(kind, Stop | Temperature) {
            if let Err(message) = learning::reserve(kind, id) {
                self.release();
                jobs::error(id, message.to_bytes());
                return id;
            }
        }
        if let Err(rejected) = self.send(id, time) {
            let error = c"shot storage job queue is full";
            rejected.release();
            jobs::error(id, error.to_bytes());
            match kind {
                Stop => learning::stop(None, Some(error)),
                Temperature => learning::temperature(id, None, Some(error)),
                _ => (),
            }
        }
        id
    }
}
