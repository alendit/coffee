//! Durable shot history. A query borrows the task's connection for one
//! statement and fills the caller's bounded output directly.
#![forbid(unsafe_code)]
use super::{
    events::ID_BYTES,
    sqlite_adapter::{Cursor, Store},
};
use crate::snapshots::{
    PressurePage, SamplePage, ScalePage, ShotPage, ShotRecord, ShotReview, StatisticsPage,
    ThermalRecord, TraceEntry,
};
use core::ffi::CStr;
mod columns;
pub(super) use columns::Window;
mod statistics;
pub(super) use statistics::Statistics;
type Result<T = ()> = core::result::Result<T, i32>;
const NOT_FOUND: i32 = 12;
const CORRUPT: i32 = 11;
const RANGE: i32 = 25;
const CONFLICT: i32 = 19;

impl Cursor<'_> {
    // All page queries request one extra row. Read it only to distinguish
    // an exact final page from a continuation, including a zero-size probe.
    pub(in crate::storage) fn rows<T>(
        &mut self,
        output: &mut [T],
        limit: u16,
        mut decode: impl FnMut(&mut Self, &mut T) -> Result,
    ) -> Result<(u16, u8)> {
        let dest = output.get_mut(..usize::from(limit)).ok_or(RANGE)?;
        let mut count = 0;
        for row in dest {
            if !self.next()? {
                return Ok((count, 1));
            }
            decode(self, row)?;
            count += 1;
        }
        Ok((count, u8::from(!self.next()?)))
    }
    fn shot(&mut self, id: &[u8; ID_BYTES], r: &mut ShotRecord) {
        let s = &mut r.identity;
        if self.present(0) {
            self.copy_text(0, &mut s.id);
        } else {
            s.id = *id;
        }
        self.copy_text(1, &mut s.runtime_id);
        self.copy_text(2, &mut s.firmware_revision);
        self.copy_text(3, &mut s.profile_revision);
        r.start_monotonic_us = self.column(4) as u64;
        s.start_monotonic_us = r.start_monotonic_us;
        r.has_start_utc = self.present(5).into();
        r.start_utc_us = self.column(5);
        s.start_utc_us = r.start_utc_us;
        r.has_end = self.present(6).into();
        r.end_monotonic_us = self.column(6) as u64;
        r.status = self.column(7) as u8;
        r.quality_flags = self.column(8) as u32;
        s.metric_definition_revision = self.column(9) as u32;
        r.scale_quality_flags = self.column(10) as u32;
        r.has_scale_policy_revision = self.present(11).into();
        r.scale_policy_revision = self.column(11) as u16;
        r.has_scale_baseline = self.present(12).into();
        r.scale_baseline_weight_cg = self.column(12) as i32;
        r.scale_baseline_start_us = self.column(13) as u64;
        r.scale_baseline_end_us = self.column(14) as u64;
        r.has_cup_onset = self.present(15).into();
        r.cup_onset_us = self.column(15) as u64;
        r.has_scale_tail_end = self.present(16).into();
        r.scale_tail_end_us = self.column(16) as u64;
        r.has_last_weight_delta = self.present(17).into();
        r.last_weight_delta_cg = self.column(17) as i32;
        r.has_final_yield = self.present(18).into();
        r.final_yield_cg = self.column(18) as i32;
        r.has_cup_duration = self.present(19).into();
        r.cup_duration_us = self.column(19) as u64;
        r.has_scale_tail_reason = self.present(20).into();
        r.scale_tail_reason = self.column(20) as u8;
        s.requested_monotonic_us = self.column(21) as u64;
        s.admission_monotonic_us = self.column(22) as u64;
        let p = &mut r.preinfusion;
        p.has_bloom_start_us = self.present(23).into();
        p.bloom_start_us = self.column(23) as u64;
        p.has_bloom_end_us = self.present(24).into();
        p.bloom_end_us = self.column(24) as u64;
        p.has_normal_brew_start_us = self.present(25).into();
        p.normal_brew_start_us = self.column(25) as u64;
        p.failure_reason = self.column(26) as u8;
        p.stop_request_failed = self.column(27) as u8;
        self.copy_text(28, &mut r.stop_reason);
        self.recipe(29, &mut r.recipe);
        s.recipe_id = r.recipe.id;
        s.recipe_revision = r.recipe.revision;
    }
}

impl Store {
    fn shot_error(&mut self, code: i32) -> i32 {
        if code == NOT_FOUND {
            self.error(c"shot does not exist", code)
        } else {
            code
        }
    }
    fn read_shot(&mut self, id: &[u8; ID_BYTES], out: &mut ShotRecord) -> Result {
        self.statement(SHOT, c"read shot", c"read shot", |row| {
            row.text(1, id);
            row.one()?;
            row.shot(id, out);
            Ok(())
        })
    }

    pub(super) fn detail_shot(&mut self, id: &[u8; ID_BYTES], out: &mut ShotRecord) -> Result {
        self.read_shot(id, out)
            .map_err(|code| self.shot_error(code))?;
        if out.recipe.profile_kind != super::recipes::STAGES {
            return Ok(());
        }
        self.statement(
            c"SELECT stage_trace FROM shots WHERE id=?",
            c"read shot stage trace",
            c"read shot stage trace",
            |q| {
                q.text(1, id);
                q.one()?;
                let trace = q.bytes(0);
                let mut chunks = trace.chunks_exact(20);
                if !chunks.remainder().is_empty() || chunks.len() > out.profile_trace.len() {
                    return Err(CORRUPT);
                }
                out.profile_trace_count = chunks.len() as u8;
                for (dest, bytes) in out.profile_trace.iter_mut().zip(&mut chunks) {
                    let &[
                        a,
                        b,
                        c,
                        d,
                        e,
                        f,
                        g,
                        h,
                        i,
                        j,
                        k,
                        l,
                        stage,
                        pump,
                        reason,
                        rule,
                        action,
                        _,
                        _,
                        _,
                    ] = bytes
                    else {
                        return Err(CORRUPT);
                    };
                    *dest = TraceEntry {
                        elapsed_ms: u32::from_le_bytes([a, b, c, d]),
                        target: f32::from_le_bytes([e, f, g, h]),
                        water_ml: f32::from_le_bytes([i, j, k, l]),
                        stage,
                        pump,
                        reason,
                        rule,
                        action,
                    };
                }
                Ok(())
            },
        )
    }

    pub(super) fn shot_page(&mut self, offset: u32, limit: u16, page: &mut ShotPage) -> Result {
        if offset > 100_000 || limit == 0 || usize::from(limit) > page.shots.len() {
            return Err(RANGE);
        }
        page.total_count = self.statement(
            c"SELECT count(*) FROM shots",
            c"count shot page",
            c"count shot page",
            |q| {
                if !q.next()? {
                    return Err(101);
                }
                Ok(q.column(0) as u32)
            },
        )?;
        // Use the page itself for the ID list. Release the list query
        // before selecting individual revisions, without stacking cursors.
        (page.count, page.eof) =
            self.statement(SHOT_IDS, c"prepare shot page", c"read shot page", |q| {
                q.int(1, i64::from(limit) + 1);
                q.int(2, offset.into());
                q.rows(&mut page.shots, limit, |q, s| {
                    if !q.present(0) {
                        return Err(CORRUPT);
                    }
                    q.copy_text(0, &mut s.identity.id);
                    Ok(())
                })
            })?;
        page.next_offset = offset + u32::from(page.count);
        for shot in page.shots.iter_mut().take(page.count.into()) {
            let id = shot.identity.id;
            self.read_shot(&id, shot)?;
        }
        Ok(())
    }

    pub(super) fn review<'a>(
        &mut self,
        id: &[u8],
        edit: Option<&ShotReview>,
        dest: &'a mut core::mem::MaybeUninit<ShotReview>,
    ) -> Result<&'a mut ShotReview> {
        if edit.is_some_and(|e| {
            e.revision >= i32::MAX as u32
                || !terminated(&e.notes)
                || !terminated(&e.modifier)
                || e.scores.iter().any(|v| !(-1..=10).contains(v))
        }) {
            return Err(RANGE);
        }
        let out = self
            .statement(REVIEW, c"read shot review", c"read shot review", |q| {
                q.text(1, id);
                q.one()?;
                let out = dest.write(ShotReview::EMPTY);
                out.revision = q.column(0) as u32;
                for (i, s) in out.scores.iter_mut().enumerate() {
                    *s = if out.revision == 0 {
                        -1
                    } else {
                        q.column(i as i32 + 1) as i8
                    };
                }
                if out.revision != 0 && !q.present(5) {
                    return Err(CORRUPT);
                }
                review_text(q.bytes(5), &mut out.notes)?;
                review_text(q.bytes(6), &mut out.modifier)?;
                Ok(out)
            })
            .map_err(|code| self.shot_error(code))?;
        let Some(e) = edit else { return Ok(out) };
        if e.revision != out.revision {
            return Err(self.error(c"shot review has changed", CONFLICT));
        }
        self.statement(SAVE, c"save shot review", c"save shot review", |q| {
            q.text(1, id);
            q.int(2, i64::from(e.revision) + 1);
            for (i, &v) in e.scores.iter().enumerate() {
                q.int(i as i32 + 3, v.into());
            }
            q.text(7, &e.notes);
            if e.preserve_modifier == 0 {
                out.modifier = e.modifier;
            }
            if out.modifier[0] != 0 {
                q.text(8, &out.modifier);
            }
            q.write()
        })?;
        if self.changes() == 0 {
            return Err(self.error(c"shot review has changed", CONFLICT));
        }
        out.scores = e.scores;
        out.notes = e.notes;
        out.revision += 1;
        Ok(out)
    }
}
fn terminated(bytes: &[u8]) -> bool {
    for &b in bytes {
        if b == 0 {
            return true;
        }
    }
    false
}
fn review_text(bytes: &[u8], dest: &mut [u8]) -> Result {
    if bytes.len() >= dest.len() {
        return Err(CORRUPT);
    }
    for (to, from) in dest.iter_mut().zip(bytes) {
        *to = *from;
    }
    Ok(())
}

const REVIEW: &CStr =
    c"SELECT r.revision,r.overall,r.sweetness,r.smoothness,r.acidity,r.notes,r.modifier \
    FROM shots s LEFT JOIN shot_reviews r ON r.shot_id=s.id WHERE s.id=?";
const SAVE: &CStr=c"INSERT INTO shot_reviews(shot_id,revision,overall,sweetness,smoothness,acidity,notes,modifier) \
    VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(shot_id) DO UPDATE SET revision=excluded.revision,\
    overall=excluded.overall,sweetness=excluded.sweetness,smoothness=excluded.smoothness,\
    acidity=excluded.acidity,notes=excluded.notes,modifier=excluded.modifier \
    WHERE shot_reviews.revision=excluded.revision-1";

const SHOT: &CStr = super::recipes::recipe_query!(
    "s.id,s.runtime_id,s.firmware_revision,s.profile_revision,\
    s.start_monotonic_us,s.start_utc_us,s.end_monotonic_us,\
    s.status,s.quality_flags,s.metric_definition_revision,\
    s.scale_quality_flags,s.scale_policy_revision,s.scale_baseline_weight_cg,\
    s.scale_baseline_start_us,s.scale_baseline_end_us,s.cup_onset_us,\
    s.scale_tail_end_us,s.last_weight_delta_cg,s.final_yield_cg,s.cup_duration_us,\
    s.scale_tail_reason,s.requested_monotonic_us,s.admission_monotonic_us,\
    s.bloom_start_us,s.bloom_end_us,s.normal_brew_start_us,\
    s.preinfusion_failure_reason,s.preinfusion_stop_request_failed,s.stop_reason,",
    "FROM shots s JOIN recipes r ON r.id=s.recipe_id JOIN recipe_revisions rr \
    ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision WHERE s.id=?"
);
const SHOT_IDS: &CStr = c"SELECT s.id FROM shots s JOIN recipes r ON r.id=s.recipe_id \
    JOIN recipe_revisions rr ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision \
    ORDER BY s.rowid DESC LIMIT ? OFFSET ?";
