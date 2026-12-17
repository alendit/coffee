//! Bound the range by a rowid snapshot. Resume equal timestamps before
//! older ones so the index can seek directly to each part of the cursor.
use super::*;
use crate::recorder::constants::{COMPLETE, INCOMPLETE};
pub(in crate::storage) struct Statistics<'a> {
    pub(in crate::storage) from: i64,
    pub(in crate::storage) to: i64,
    pub(in crate::storage) snapshot: Option<i64>,
    pub(in crate::storage) cursor: Option<(i64, &'a [u8])>,
    pub(in crate::storage) limit: u16,
}
impl Store {
    pub(in crate::storage) fn statistics(
        &mut self,
        query: Statistics<'_>,
        page: &mut StatisticsPage,
    ) -> Result {
        if query.from < 0
            || query.to <= query.from
            || query.snapshot.is_some_and(|id| id < 0)
            || query.limit == 0
            || usize::from(query.limit) > page.shots.len()
        {
            return Err(RANGE);
        }
        if let Some((at, _)) = query.cursor {
            if query.snapshot.is_none() || !(query.from..query.to).contains(&at) {
                return Err(RANGE);
            }
        }
        page.snapshot_rowid = match query.snapshot {
            Some(id) => id,
            None => self.statement(
                c"SELECT COALESCE(MAX(rowid),0) FROM shots",
                c"snapshot shot statistics page",
                c"snapshot shot statistics page",
                |q| {
                    if !q.next()? {
                        return Err(101);
                    }
                    Ok(q.column(0))
                },
            )?,
        };
        let mut end = query.to;
        if let Some((at, id)) = query.cursor {
            self.stats_part(&query, page, end, Some((at, id)))?;
            if page.has_more != 0 {
                return Ok(());
            }
            end = at;
        }
        self.stats_part(&query, page, end, None)
    }

    fn stats_part(
        &mut self,
        query: &Statistics<'_>,
        page: &mut StatisticsPage,
        end: i64,
        same: Option<(i64, &[u8])>,
    ) -> Result {
        let sql = if same.is_some() { SAME } else { OLDER };
        self.statement(
            sql,
            c"prepare shot statistics page",
            c"read shot statistics page",
            |q| {
                q.int(1, query.from);
                q.int(2, end);
                q.int(3, COMPLETE.into());
                q.int(4, INCOMPLETE.into());
                q.int(5, page.snapshot_rowid);
                let limit = query.limit.saturating_sub(page.count);
                let n = if let Some((time, id)) = same {
                    q.int(6, time);
                    q.text(7, id);
                    8
                } else {
                    6
                };
                q.int(n, i64::from(limit) + 1);
                let dest = page.shots.get_mut(usize::from(page.count)..).ok_or(RANGE)?;
                let (count, eof) = q.rows(dest, limit, |q, s| {
                    if !q.present(0) || !q.present(2) || !q.present(4) {
                        return Err(CORRUPT);
                    }
                    q.copy_text(0, &mut s.id);
                    s.start_utc_us = q.column(1);
                    q.copy_text(2, &mut s.recipe_id);
                    s.recipe_revision = q.column(3) as u32;
                    q.copy_text(4, &mut s.recipe_name);
                    let dose = q.number(5);
                    if dose.is_finite() && dose > 0.0 {
                        s.has_dry_dose = 1;
                        s.dry_dose_g = dose as f32;
                    }
                    s.has_final_yield = q.present(6).into();
                    s.final_yield_cg = q.column(6) as i32;
                    Ok(())
                })?;
                page.count += count;
                page.has_more = (eof == 0).into();
                Ok(())
            },
        )
    }
}

const OLDER: &CStr = c"SELECT s.id,s.start_utc_us,s.recipe_id,s.recipe_revision,rr.name,\
    rr.coffee_weight_g,s.final_yield_cg FROM shots s JOIN recipe_revisions rr \
    ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision \
    WHERE s.start_utc_us>=? AND s.start_utc_us<? AND s.status IN (?,?) \
    AND s.end_monotonic_us IS NOT NULL AND s.rowid<=? \
    ORDER BY s.start_utc_us DESC,s.id DESC LIMIT ?";
const SAME: &CStr = c"SELECT s.id,s.start_utc_us,s.recipe_id,s.recipe_revision,rr.name,\
    rr.coffee_weight_g,s.final_yield_cg FROM shots s JOIN recipe_revisions rr \
    ON rr.recipe_id=s.recipe_id AND rr.revision=s.recipe_revision \
    WHERE s.start_utc_us>=? AND s.start_utc_us<? AND s.status IN (?,?) \
    AND s.end_monotonic_us IS NOT NULL AND s.rowid<=? AND s.start_utc_us=? AND s.id<? \
    ORDER BY s.start_utc_us DESC,s.id DESC LIMIT ?";
