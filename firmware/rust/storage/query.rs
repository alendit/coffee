//! Execute one admitted workspace request on the storage task. Every
//! result borrows the same PSRAM slot until its envelope has been written.
#![forbid(unsafe_code)]
use super::{
    history::{Statistics, Window},
    json::{Output, Page, Response},
    recipes::entity,
    request::*,
    request_adapter::{Request, Scratch, now},
    sqlite_adapter::Store,
};
use crate::snapshots::QueryReply;
type Result<T = ()> = core::result::Result<T, i32>;
const MISUSE: i32 = 21;
const RANGE: i32 = 25;
const TOO_BIG: i32 = 18;

impl QueryReply {
    fn encoded(&mut self, length: Option<usize>) {
        self.length = length.unwrap_or_default() as u32;
    }
    fn page(&mut self, page: Page<'_>, out: &mut Output) {
        if let Some((length, next, eof)) = page.write(self.next_offset, out) {
            self.length = length as u32;
            self.next_offset = next;
            self.eof = eof.into();
        }
    }
    fn query<T>(&mut self, f: impl FnOnce() -> Result<T>) -> Result<T> {
        let start = now();
        let data = f();
        self.sqlite_us = now().wrapping_sub(start) as u32;
        data
    }
    fn encode(&mut self, f: impl FnOnce(&mut Self)) {
        let start = now();
        f(self);
        self.json_us = now().wrapping_sub(start) as u32;
    }
}

impl Request {
    #[inline(never)]
    pub(super) fn run(
        &self,
        db: &mut Store,
        scratch: &mut Scratch,
        out: &mut Output,
        reply: &mut QueryReply,
    ) -> Result {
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
        reply.capacity = capacity as u32;
        reply.eof = 1;
        match self.kind() {
            RECIPE_CREATE | RECIPE_REVISE | RECIPE_ARCHIVE | RECIPE_SELECT | RECIPE_DETAIL
            | RECIPE_PAGE => self.recipe(db, scratch, out, reply),
            STOP_LEARNING_UPDATE | STOP_LEARNING_RESET | TEMPERATURE_LEARNING_RESET => {
                self.learn(db, scratch, out, reply)
            }
            SHOT_PAGE | SHOT_DETAIL | REVIEW_GET | REVIEW_SAVE | SHOT_STATISTICS_PAGE => {
                self.history(db, scratch, out, reply)
            }
            _ => self.recording(db, scratch, out, reply),
        }
    }

    #[inline(never)]
    fn recipe(
        &self,
        db: &mut Store,
        scratch: &mut Scratch,
        out: &mut Output,
        reply: &mut QueryReply,
    ) -> Result {
        if matches!(self.kind(), RECIPE_ARCHIVE | RECIPE_SELECT | RECIPE_DETAIL)
            && !entity(&self.id)
        {
            return Err(MISUSE);
        }
        match self.kind() {
            RECIPE_CREATE | RECIPE_REVISE => {
                let (dest, fields) = scratch.edit();
                let profile = self.edit(fields)?;
                let saved =
                    db.edit(fields, profile.as_ref(), self.kind() == RECIPE_CREATE, dest)?;
                reply.encoded(Response::Recipe(saved).write(out));
            }
            RECIPE_ARCHIVE => {
                db.archive(&self.id, self.revision)?;
                let (dest, program) = scratch.selection();
                let selected = db.selected(dest)?;
                db.load_program(selected, program)?;
                reply.publication = RECIPE;
                reply.encoded(Response::Archived(&self.id).write(out));
            }
            RECIPE_SELECT => {
                let (dest, program) = scratch.selection();
                let selected = db.select(&self.id, self.revision, dest, Some(program))?;
                reply.publication = RECIPE;
                reply.encoded(Response::Recipe(selected).write(out));
            }
            RECIPE_DETAIL => {
                let (dest, _) = scratch.edit();
                let saved = db.detail_recipe(&self.id, self.revision, dest)?;
                let length = Response::Recipe(saved).write(out);
                reply.encoded(length);
                if let Some(n) = length.filter(|_| saved.profile_kind != 0) {
                    reply.length = db.append_profile(saved, out, n)? as u32;
                }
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
                reply.page(Page::Recipes(page), out);
            }
            _ => return Err(MISUSE),
        }
        Ok(())
    }

    #[inline(never)]
    fn learn(
        &self,
        db: &mut Store,
        scratch: &mut Scratch,
        out: &mut Output,
        reply: &mut QueryReply,
    ) -> Result {
        let (revision, correction) = if let Some(key) = self.temperature_key() {
            let state = scratch.temperature();
            db.update_temperature(state, None, key)?;
            reply.publication = TEMPERATURE;
            (state.revision, None)
        } else {
            let state = scratch.stop();
            let update = self.update();
            db.stop_update(state, self.stop_key().ok_or(RANGE)?, update)?;
            reply.publication = STOP;
            (state.revision, update.map(|_| state.correction_cg))
        };
        reply.length = Response::Learning(revision, correction)
            .write(out)
            .ok_or(TOO_BIG)? as u32;
        Ok(())
    }

    #[inline(never)]
    fn history(
        &self,
        db: &mut Store,
        scratch: &mut Scratch,
        out: &mut Output,
        reply: &mut QueryReply,
    ) -> Result {
        match self.kind() {
            SHOT_PAGE => {
                let p = scratch.shots();
                db.shot_page(self.offset, self.limit, p)?;
                reply.encoded(Response::Shots(p, self.offset).write(out));
                reply.next_offset = p.next_offset;
                reply.eof = p.eof;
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
                reply.query(|| {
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
                })?;
                reply.encode(|r| r.encoded(Response::Statistics(p).write(out)));
                reply.eof = (p.has_more == 0).into();
            }
            SHOT_DETAIL if entity(&self.id) => {
                let shot = scratch.detail();
                reply.query(|| db.detail_shot(&self.id, shot))?;
                reply.encode(|r| r.encoded(Response::Detail(shot).write(out)));
            }
            REVIEW_GET | REVIEW_SAVE if entity(&self.id) => {
                let review = db.review(&self.id, self.review(), scratch.review())?;
                reply.encoded(Response::Review(review).write(out));
            }
            _ => return Err(MISUSE),
        }
        Ok(())
    }

    #[inline(never)]
    fn recording(
        &self,
        db: &mut Store,
        scratch: &mut Scratch,
        out: &mut Output,
        reply: &mut QueryReply,
    ) -> Result {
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
                reply.query(|| {
                    if self.kind() == RECORDING_SAMPLES && self.recording_columns == 2 {
                        db.recording_thermal(window, self.history_thermal != 0, p)
                    } else {
                        db.samples(window, || p)
                    }
                })?;
                if self.recording_columns == 2 {
                    Page::Thermal(p)
                } else {
                    Page::Samples(p, columns)
                }
            }
            SHOT_SCALE_EVENTS | RECORDING_SCALE_EVENTS => {
                let p = scratch.scale();
                reply.query(|| db.scale_page(window, || p))?;
                Page::Scales(p, columns)
            }
            SHOT_PRESSURE_EVENTS | RECORDING_PRESSURE_EVENTS => {
                let p = scratch.pressure();
                reply.query(|| db.pressure_page(window, || p))?;
                Page::Pressures(p, columns)
            }
            FLOW_DEBUG_PAGE => {
                let p = scratch.debug();
                reply.query(|| db.debug_page(&self.id, self.offset, self.limit, p))?;
                reply.encode(|r| r.encoded(p.json(&self.id, self.offset, out)));
                reply.next_offset = p.next_offset;
                reply.eof = p.eof;
                return if reply.length == 0 {
                    Err(TOO_BIG)
                } else {
                    Ok(())
                };
            }
            _ => return Err(MISUSE),
        };
        reply.encode(|r| r.page(page, out));
        Ok(())
    }
}

impl Store {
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
