//! Execute one admitted workspace request on the storage task. Every
//! result borrows the same PSRAM slot until its envelope has been written.
#![forbid(unsafe_code)]
use super::{corrections_adapter as learning, request_adapter as io};
use super::{
    history::{Statistics, Window},
    json::{Output, Page, Response},
    recipes::entity,
    request::*,
    request_adapter::{Request, Scratch, now},
    sqlite_adapter::Store,
};
use crate::{
    brew::profile::Program,
    snapshots::{DebugPage, JobDelivery, Recipe, StopLearning, TemperatureLearning},
};
use core::ffi::CStr;

// The references establish which result was initialized. They keep the
// arena borrowed through publication, without a second read of a union tag.
enum Publication<'a> {
    None,
    Selection(&'a Recipe, &'a Program),
    Stop(&'a StopLearning),
    Temperature(&'a TemperatureLearning),
}
impl Publication<'_> {
    fn apply(self, job: u32) {
        match self {
            Self::None => (),
            Self::Selection(recipe, program) => {
                crate::pump::state::coffee_recipes_select(recipe, program)
            }
            Self::Stop(state) => learning::stop(Some(state), None),
            Self::Temperature(state) => learning::temperature(job, Some(state), None),
        }
    }
}
type Result<T = ()> = core::result::Result<T, i32>;
const MISUSE: i32 = 21;
const RANGE: i32 = 25;
const TOO_BIG: i32 = 18;

// A successful statement leaves a borrow of the one initialized page.
// Complete the SQL call before entering the decimal and JSON writers.
enum Answer<'a> {
    Object(Response<'a>),
    Page(Page<'a>),
    Profile(&'a Recipe),
    Debug(&'a DebugPage),
}
use Answer::{Object, Page as List};

impl Request {
    // SQLite and encoding finish before any publication takes the lock.
    #[inline(always)]
    pub(super) fn run(
        &self,
        db: &mut Store,
        scratch: &mut Scratch,
        out: &mut Output,
        reply: &mut JobDelivery,
    ) -> Result {
        let mut publication = Publication::None;
        let capacity = match self.kind() {
            RECORDING_SAMPLES
            | RECORDING_SCALE_EVENTS
            | RECORDING_PRESSURE_EVENTS
            | RECIPE_DETAIL
            | SHOT_DETAIL => out.len(),
            _ => LOG_PAGE_MAX,
        };
        let out = out.get_mut(..capacity).ok_or(TOO_BIG)?;

        reply.next_offset = self.offset;
        reply.eof = 1;
        let timed = matches!(
            self.kind(),
            SHOT_STATISTICS_PAGE
                | SHOT_DETAIL
                | SHOT_SAMPLES
                | SHOT_SCALE_EVENTS
                | SHOT_PRESSURE_EVENTS
                | RECORDING_SAMPLES
                | RECORDING_SCALE_EVENTS
                | RECORDING_PRESSURE_EVENTS
                | FLOW_DEBUG_PAGE
        );
        let start = if timed { now() } else { 0 };
        let answer = match self.kind() {
            RECIPE_CREATE | RECIPE_REVISE | RECIPE_ARCHIVE | RECIPE_SELECT | RECIPE_DETAIL
            | RECIPE_PAGE => self.recipe(db, scratch, &mut publication),
            STOP_LEARNING_UPDATE | STOP_LEARNING_RESET | TEMPERATURE_LEARNING_RESET => {
                self.learn(db, scratch, &mut publication)
            }
            SHOT_PAGE | SHOT_DETAIL | REVIEW_GET | REVIEW_SAVE | SHOT_STATISTICS_PAGE => {
                self.history(db, scratch, reply)
            }
            _ => self.recording(db, scratch, reply),
        }?;
        let encoding = if timed {
            let t = now();
            reply.sqlite_us = t.wrapping_sub(start) as u32;
            t
        } else {
            0
        };
        let length = match answer {
            Object(object) => object.write(out),
            List(page) => page.write(self.offset, out).map(|(len, next, eof)| {
                reply.next_offset = next;
                reply.eof = eof.into();
                len
            }),
            Answer::Profile(recipe) => {
                let length = Response::Recipe(recipe).write(out);
                if let Some(len) = length.filter(|_| recipe.profile_kind != 0) {
                    Some(db.append_profile(recipe, out, len)?)
                } else {
                    length
                }
            }
            Answer::Debug(p) => p.json(&self.id, self.offset, out),
        };
        if timed {
            reply.c_json_us = now().wrapping_sub(encoding) as u32;
        }
        reply.length = length.filter(|&n| n <= capacity).unwrap_or_default() as u32;
        // These jobs carry a database receipt. Other oversized responses
        // follow the standard workspace payload error path.
        if reply.length == 0
            && (self.kind() == FLOW_DEBUG_PAGE
                || matches!(
                    publication,
                    Publication::Stop(_) | Publication::Temperature(_)
                ))
        {
            return Err(TOO_BIG);
        }
        publication.apply(self.job_id);
        Ok(())
    }

    #[inline(never)]
    fn recipe<'a>(
        &'a self,
        db: &mut Store,
        scratch: &'a mut Scratch,
        publication: &mut Publication<'a>,
    ) -> Result<Answer<'a>> {
        if matches!(self.kind(), RECIPE_ARCHIVE | RECIPE_SELECT | RECIPE_DETAIL)
            && !entity(&self.id)
        {
            return Err(MISUSE);
        }
        Ok(match self.kind() {
            RECIPE_CREATE | RECIPE_REVISE => {
                let (dest, fields) = scratch.edit();
                let profile = self.edit(fields)?;
                if let Some(stages) = profile
                    .as_ref()
                    .filter(|p| p.kind == u32::from(super::recipes::STAGES))
                {
                    fields.pump_strength_percent = stages.program.initial_drive();
                }
                let saved =
                    db.edit(fields, profile.as_ref(), self.kind() == RECIPE_CREATE, dest)?;
                Object(Response::Recipe(saved))
            }
            RECIPE_ARCHIVE => {
                db.archive(&self.id, self.revision)?;
                let (dest, program) = scratch.selection();
                let selected = db.selected(dest)?;
                db.load_program(selected, program)?;
                *publication = Publication::Selection(selected, program);
                Object(Response::Archived(&self.id))
            }
            RECIPE_SELECT => {
                let (dest, program) = scratch.selection();
                let selected = db.select(&self.id, self.revision, dest, Some(program))?;
                *publication = Publication::Selection(selected, program);
                Object(Response::Recipe(selected))
            }
            RECIPE_DETAIL => {
                let (dest, _) = scratch.edit();
                let saved = db.detail_recipe(&self.id, self.revision, dest)?;
                Answer::Profile(saved)
            }
            RECIPE_PAGE => {
                let page = scratch.recipes();
                db.library(
                    self.offset,
                    self.limit,
                    self.include_archived != 0,
                    self.exclude_drafts == 0,
                    page,
                )?;
                List(Page::Recipes(page))
            }
            _ => return Err(MISUSE),
        })
    }

    #[inline(never)]
    fn learn<'a>(
        &'a self,
        db: &mut Store,
        scratch: &'a mut Scratch,
        publication: &mut Publication<'a>,
    ) -> Result<Answer<'a>> {
        let (revision, correction) = if let Some(key) = self.temperature_key() {
            let state = scratch.temperature();
            db.update_temperature(state, None, key)?;
            *publication = Publication::Temperature(state);
            (state.revision, None)
        } else {
            let state = scratch.stop();
            let update = self.update();
            db.stop_update(state, self.stop_key().ok_or(RANGE)?, update)?;
            *publication = Publication::Stop(state);
            (state.revision, update.map(|_| state.correction_cg))
        };
        Ok(Object(Response::Learning(revision, correction)))
    }

    #[inline(never)]
    fn history<'a>(
        &'a self,
        db: &mut Store,
        scratch: &'a mut Scratch,
        reply: &mut JobDelivery,
    ) -> Result<Answer<'a>> {
        Ok(match self.kind() {
            SHOT_PAGE => {
                let p = scratch.shots();
                db.shot_page(self.offset, self.limit, p)?;
                reply.next_offset = p.next_offset;
                reply.eof = p.eof;
                Object(Response::Shots(p, self.offset))
            }
            SHOT_STATISTICS_PAGE => {
                let q = self.statistics().ok_or(RANGE)?;
                let p = scratch.statistics();
                let cursor = if q.has_cursor != 0 {
                    if !entity(&self.id) {
                        return Err(RANGE);
                    }
                    Some((q.cursor_start_utc_us, self.id.as_slice()))
                } else {
                    None
                };
                {
                    db.statistics(
                        Statistics {
                            from: q.from_utc_us,
                            to: q.to_utc_us,
                            snapshot: (q.has_snapshot != 0).then_some(q.snapshot_rowid),
                            cursor,
                            limit: self.limit,
                        },
                        p,
                    )
                }?;
                reply.eof = (p.has_more == 0).into();
                Object(Response::Statistics(p))
            }
            SHOT_DETAIL if entity(&self.id) => {
                let shot = scratch.detail();
                db.detail_shot(&self.id, shot)?;
                Object(Response::Detail(shot))
            }
            REVIEW_GET | REVIEW_SAVE if entity(&self.id) => {
                let review = db.review(&self.id, self.review(), scratch.review())?;
                Object(Response::Review(review))
            }
            _ => return Err(MISUSE),
        })
    }

    #[inline(never)]
    fn recording<'a>(
        &'a self,
        db: &mut Store,
        scratch: &'a mut Scratch,
        reply: &mut JobDelivery,
    ) -> Result<Answer<'a>> {
        if !entity(&self.id) {
            return Err(RANGE);
        }
        let window = Window {
            id: &self.id,
            offset: self.offset,
            limit: self.limit,
        };
        let columns = self.recording_columns != 0;
        let page = match self.kind() {
            SHOT_SAMPLES | RECORDING_SAMPLES => {
                let p = scratch.samples();
                {
                    if self.kind() == RECORDING_SAMPLES && self.recording_columns == 2 {
                        db.recording_thermal(window, self.history_thermal != 0, p)
                    } else {
                        db.samples(window, || p)
                    }
                }?;
                if self.recording_columns == 2 {
                    Page::Thermal(p)
                } else {
                    Page::Samples(p, columns)
                }
            }
            SHOT_SCALE_EVENTS | RECORDING_SCALE_EVENTS => {
                let p = scratch.scale();
                db.scale_page(window, || p)?;
                Page::Scales(p, columns)
            }
            SHOT_PRESSURE_EVENTS | RECORDING_PRESSURE_EVENTS => {
                let p = scratch.pressure();
                db.pressure_page(window, || p)?;
                Page::Pressures(p, columns)
            }
            FLOW_DEBUG_PAGE => {
                let p = scratch.debug();
                db.debug_page(&self.id, self.offset, self.limit, p)?;
                reply.next_offset = p.next_offset;
                reply.eof = p.eof;
                return Ok(Answer::Debug(p));
            }
            _ => return Err(MISUSE),
        };
        Ok(List(page))
    }
}

impl Store {
    #[inline(never)]
    fn append_profile(
        &mut self,
        saved: &crate::snapshots::Recipe,
        out: &mut Output,
        n: usize,
    ) -> Result<usize> {
        const MEMBER: &[u8] = br#","profile":"#;
        let start = n.checked_sub(1).ok_or(TOO_BIG)?;
        let (key, rest) = out
            .get_mut(start..)
            .and_then(|b| b.split_at_mut_checked(MEMBER.len()))
            .ok_or(TOO_BIG)?;
        for (byte, &b) in key.iter_mut().zip(MEMBER) {
            byte.write(b);
        }
        let mut length = 0;
        let available = rest.len().checked_sub(2).ok_or(TOO_BIG)?;
        self.profile_text(
            saved,
            rest.get_mut(..available).ok_or(TOO_BIG)?,
            &mut length,
        )?;
        let [end, nul, ..] = rest.get_mut(length..).ok_or(TOO_BIG)? else {
            return Err(TOO_BIG);
        };
        end.write(b'}');
        nul.write(0);
        Ok(start + MEMBER.len() + length + 1)
    }
}

impl Request {
    #[inline(never)]
    fn failure(&self, message: &CStr) {
        match self.kind() {
            STOP_LEARNING_UPDATE | STOP_LEARNING_RESET => learning::stop(None, Some(message)),
            TEMPERATURE_LEARNING_RESET => learning::temperature(self.job_id, None, Some(message)),
            _ => (),
        }
        crate::job_adapter::payload::error(self.job_id, message.to_bytes());
    }

    #[inline(always)]
    pub(super) fn process(&self, mut query: io::Query, retry: &mut u64) -> i32 {
        let start = now();
        let mut reply = JobDelivery::EMPTY;
        if self.submitted_at_us != 0 {
            reply.storage_queue_us = start.wrapping_sub(self.submitted_at_us) as u32;
        }
        let code = match query.execute(self, &mut reply) {
            Ok(json) => {
                crate::jobs::deliver(self.job_id, json, reply);
                0
            }
            Err((code, invalidated)) => {
                let retry_at = if invalidated {
                    now().wrapping_add(5_000_000)
                } else {
                    0
                };
                let message = if code == -1 {
                    c"shot database is unavailable"
                } else {
                    query.detail().unwrap_or(c"shot storage operation failed")
                };
                self.failure(message);
                if retry_at != 0 {
                    query.degraded(message);
                    *retry = retry_at;
                }
                code
            }
        };
        io::wake();
        code
    }
}
