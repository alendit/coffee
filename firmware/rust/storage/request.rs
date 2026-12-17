//! Validate queue admission once. Selection and editing stay available
//! while a shot is live. Only the storage task borrows a profile or the DB.
#![forbid(unsafe_code)]
use super::request_adapter::Request;
include!(concat!(env!("OUT_DIR"), "/query_codes.rs"));

pub(super) const RECIPE: u8 = 1;
pub(super) const SHOT: u8 = 2;
pub(super) const STOP: u8 = 3;
pub(super) const TEMPERATURE: u8 = 4;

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
    pub(super) fn admission(&self) -> Option<u8> {
        let has_id = self.id[0] != 0;
        let page = |max| self.offset <= 100_000 && (1..=max).contains(&self.limit);
        match self.kind() {
            RECIPE_CREATE | RECIPE_REVISE => Some(RECIPE),
            RECIPE_SELECT | RECIPE_DETAIL | RECIPE_ARCHIVE => has_id.then_some(RECIPE),
            RECIPE_PAGE => page(RECIPE_PAGE_MAX).then_some(RECIPE),
            SHOT_PAGE => page(SHOT_PAGE_MAX).then_some(SHOT),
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
                valid.then_some(SHOT)
            }
            SHOT_DETAIL | REVIEW_GET | REVIEW_SAVE => has_id.then_some(SHOT),
            SHOT_SAMPLES => (has_id && page(SHOT_SAMPLE_PAGE_MAX)).then_some(SHOT),
            SHOT_SCALE_EVENTS => (has_id && page(SHOT_SCALE_EVENT_PAGE_MAX)).then_some(SHOT),
            SHOT_PRESSURE_EVENTS => (has_id && page(SHOT_PRESSURE_EVENT_PAGE_MAX)).then_some(SHOT),
            FLOW_DEBUG_PAGE => (has_id && page(4)).then_some(SHOT),
            RECORDING_SAMPLES | RECORDING_SCALE_EVENTS | RECORDING_PRESSURE_EVENTS => {
                let max = match self.recording_columns {
                    0 => SHOT_RECORDING_PAGE_MAX,
                    1 | 2 => SHOT_RECORDING_COLUMNS_PAGE_MAX,
                    _ => return None,
                };
                (has_id && page(max)).then_some(SHOT)
            }
            STOP_LEARNING_UPDATE => {
                let u = self.update()?;
                (u.profile_key[0] != 0
                    && terminated(&u.profile_key)
                    && u.shot_id[0] != 0
                    && terminated(&u.shot_id)
                    && u.target_cg > 0
                    && u.final_yield_cg >= 0)
                    .then_some(STOP)
            }
            STOP_LEARNING_RESET => terminated(self.stop_key()?).then_some(STOP),
            TEMPERATURE_LEARNING_RESET => {
                terminated(self.temperature_key()?).then_some(TEMPERATURE)
            }
            _ => None,
        }
    }
}
