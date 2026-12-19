//! Queue ABI. Access only the initialized variant, keep the borrowed
//! profile inside the worker call, and use the exclusive PSRAM slot in place.
use super::request::*;
use super::sqlite_adapter::RecipeEdit;
use crate::snapshots::{ShotReview, StatisticsRequest, StopUpdate};

#[repr(C)]
pub(super) struct Request {
    kind: u8,
    pub(super) include_archived: u8,
    pub(super) limit: u16,
    pub(super) recording_columns: u8,
    pub(super) exclude_drafts: u8,
    pub(super) history_thermal: u8,
    pub(super) job_id: u32,
    pub(super) revision: u32,
    pub(super) offset: u32,
    pub(super) submitted_at_us: u64,
    pub(super) id: [u8; 33],
    recipe: RecipeEdit,
    payload: Data,
}

#[repr(C)]
union Data {
    learning: StopUpdate,
    review: ShotReview,
    temperature: [u8; 192],
    statistics: StatisticsRequest,
}

// The request is never constructed by safe code. The queue copies one
// complete request, including the payload matching its immutable tag.
impl Request {
    pub(super) fn kind(&self) -> u8 {
        self.kind
    }
    pub(super) fn statistics(&self) -> Option<&StatisticsRequest> {
        if self.kind != SHOT_STATISTICS_PAGE {
            return None;
        }
        Some(unsafe { &self.payload.statistics })
    }
    pub(super) fn update(&self) -> Option<&StopUpdate> {
        if self.kind != STOP_LEARNING_UPDATE {
            return None;
        }
        Some(unsafe { &self.payload.learning })
    }
    pub(super) fn stop_key(&self) -> Option<&[u8]> {
        matches!(self.kind, STOP_LEARNING_UPDATE | STOP_LEARNING_RESET)
            .then(|| unsafe { self.payload.learning.profile_key.as_slice() })
    }
    pub(super) fn temperature_key(&self) -> Option<&[u8]> {
        if self.kind != TEMPERATURE_LEARNING_RESET {
            return None;
        }
        Some(unsafe { self.payload.temperature.as_slice() })
    }
}

pub(super) mod queue;
pub(super) mod worker;
pub(super) use worker::restore;
pub(super) use worker::{Query, Scratch, now, wake};
