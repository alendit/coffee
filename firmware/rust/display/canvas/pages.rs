//! Plan and statistics pages. Draw only the populated rows in the
//! detached snapshot and always reserve the right edge for the goal.
use super::*;
use crate::snapshots::{Cursor, PlanPage, Statistics};

impl Canvas<'_> {
    fn label(&mut self, x: i32, y: i32, s: &[u8]) {
        self.text(Op::Text, x, y, s);
    }
    fn right(&mut self, x: i32, y: i32, s: &[u8]) {
        self.text(Op::Right, x, y, s);
    }
    fn centered(&mut self, x: i32, y: i32, s: &[u8]) {
        let w = self.measure(s);
        self.label(x - w / 2, y, s);
    }
    fn fitted(&mut self, x: i32, y: i32, s: &[u8], room: i32) {
        let b = self.fit(s, room);
        self.label(x, y, &b.bytes);
    }

    #[inline(never)]
    pub(super) fn plan(&mut self, frame: &Frame, plan: &PlanPage, cursor: &Cursor) {
        let right = i32::from(self.width) - 8;
        let h = i32::from(self.height);
        let landscape = self.width > self.height;
        let overview = plan.heading[0] == 0;
        self.font(12);
        self.color(ACCENT);
        self.label(8, 39, &cursor.command.payload);
        self.font(if landscape { 12 } else { 9 });
        self.color(TEXT);
        let name = self.fit(&frame.recipe_name, right - 108);
        self.right(right, 39, &name.bytes);
        self.font(9);
        self.color(MUTED);
        self.label(8, 60, &cursor.footer);
        self.line(8, 77, right, 77, LINE);
        if overview {
            self.font(0);
            self.label(8, 86, b"STAGE");
            self.right(right, 86, b"PUMP TARGET");
        } else {
            self.font(18);
            self.color(TEXT);
            self.fitted(8, 84, &plan.heading, right - 8);
        }
        for (row, [name, target]) in plan
            .rows
            .iter()
            .take(usize::from(plan.row_count))
            .enumerate()
        {
            let finish = overview && row + 1 == usize::from(plan.row_count);
            let y = if finish {
                h - 37
            } else if overview {
                103 + row as i32 * 21
            } else {
                109 + row as i32 * if landscape { 16 } else { 21 }
            };
            if finish {
                self.line(8, y - 8, right, y - 8, LINE);
            }
            self.font(12);
            let w = self.measure(target);
            self.font(if overview && !finish { 12 } else { 9 });
            self.color(if overview && !finish { TEXT } else { MUTED });
            self.fitted(8, y, name, right - 16 - w);
            self.font(12);
            self.color(TEXT);
            self.right(right, y, target);
        }
        self.font(0);
        self.color(MUTED);
        let mut page = Buffer::default();
        page.unsigned(u32::from(plan.page));
        page.append(b" / ");
        page.unsigned(u32::from(plan.count));
        self.right(right, h - 14, &page.bytes);
    }

    #[inline(never)]
    pub(super) fn statistics(&mut self, s: &Statistics) {
        let (w, h) = (i32::from(self.width), i32::from(self.height));
        let landscape = w > h;
        let right = w - 8;
        self.font(12);
        self.color(ACCENT);
        self.rect(8, 44, 2, 4, ACCENT);
        self.rect(12, 41, 2, 7, ACCENT);
        self.rect(16, 38, 2, 10, ACCENT);
        self.label(28, 39, b"STATISTICS");
        if s.loaded == 0 {
            self.font(12);
            self.color(MUTED);
            self.fitted(8, h / 2, &s.status, w - 16);
            self.font(0);
            self.label(8, h - 13, b"v Swipe down to return");
            return;
        }
        self.font(0);
        self.color(MUTED);
        self.right(right, 43, &s.date_label);
        self.label(w - if landscape { 172 } else { 132 }, 59, b"SHOTS");
        self.right(right, 59, b"DRY COFFEE");
        self.font(12);
        self.color(TEXT);
        self.label(8, 76, b"Today");
        self.label(8, 98, b"This month");
        self.color(ACCENT);
        let column = w - if landscape { 146 } else { 112 };
        self.right(column, 76, &s.today_count);
        self.right(column, 98, &s.month_count);
        self.color(TEXT);
        self.right(right, 76, &s.today_dose);
        self.right(right, 98, &s.month_dose);
        self.font(0);
        self.color(MUTED);
        self.fitted(8, 115, &s.coverage_note, w - 16);
        let divider = if landscape { 130 } else { 132 };
        self.line(8, divider, right, divider, LINE);
        self.label(8, divider + 8, b"SHOTS PER WEEK");
        self.right(right, divider + 8, &s.month_label);
        let baseline = h - if landscape { 33 } else { 42 };
        let top = divider + if landscape { 29 } else { 34 };
        self.weeks(s, right - 4, baseline, baseline - top - 12);
        self.color(MUTED);
        self.label(8, h - 13, b"v Swipe down to return");
    }

    fn weeks(&mut self, s: &Statistics, right: i32, base: i32, height: i32) {
        self.line(12, base, right, base, LINE);
        let count = usize::from(s.week_count).min(s.week_counts.len());
        if count == 0 {
            return;
        }
        let max = s.week_counts.iter().copied().take(count).max().unwrap_or(0);
        let slot = (right - 12) / count as i32;
        let bar = (slot * 52 / 100).min(36);
        for (i, (&n, label)) in s
            .week_counts
            .iter()
            .zip(&s.week_labels)
            .take(count)
            .enumerate()
        {
            let center = 12 + slot * i as i32 + slot / 2;
            let h = (u64::from(n) * height as u64 + u64::from(max / 2))
                .checked_div(u64::from(max))
                .unwrap_or(0) as i32;
            if h > 0 {
                self.rect(
                    center - bar / 2,
                    base - h,
                    bar,
                    h,
                    if i + 1 == count { ACCENT } else { MUTED },
                );
            }
            let mut value = Buffer::default();
            value.unsigned(n);
            self.color(TEXT);
            self.centered(center, base - h - 12, &value.bytes);
            self.color(MUTED);
            self.centered(center, base + 3, label);
        }
    }

    fn days(&mut self, s: &Statistics) {
        let n = usize::from(s.day_count).min(s.day_counts.len());
        if n == 0 {
            return;
        }
        let days = n as i32;
        let peak = s.day_counts.iter().copied().take(n).max().unwrap_or(0);
        let tick = peak.div_ceil(3).max(1);
        let step = if self.width > self.height { 21 } else { 39 };
        let base = i32::from(self.height) - 56;
        let right = i32::from(self.width) - 8;
        self.font(12);
        let mut text = Buffer::default();
        text.unsigned(3 * tick);
        let left = 13 + self.measure(&text.bytes);
        for level in 0..=3 {
            let y = base - level * step;
            text.clear();
            text.unsigned(level as u32 * tick);
            self.color(MUTED);
            self.right(left - 8, y - 6, &text.bytes);
            self.line(
                left,
                y,
                right - 1,
                y,
                if level == 0 { LINE } else { DAYGRID },
            );
        }
        let span = right - left;
        let half = (span / (3 * days)).min(11);
        let stride = n.div_ceil(7).max(1);
        for (i, &shots) in s.day_counts.iter().take(n).enumerate() {
            let center = left + span * (2 * i as i32 + 1) / (2 * days);
            let today = i + 1 == n;
            if shots > 0 {
                let height = (((u64::from(shots) * step as u64 + u64::from(tick / 2))
                    / u64::from(tick)) as i32)
                    .max(1);
                self.rect(
                    center - half,
                    base - height,
                    half * 2,
                    height,
                    if today { WEIGHT } else { DAYBAR },
                );
                self.rect(
                    center - half,
                    base - height,
                    half * 2,
                    height.min(2),
                    if today { ACCENT } else { BLUE },
                );
            }
            if !today && (i % stride != 0 || n - 1 - i < stride) {
                continue;
            }
            text.clear();
            text.unsigned(i as u32 + 1);
            let w = self.measure(&text.bytes);
            self.color(if today { WEIGHT } else { MUTED });
            self.label((center - w / 2).min(right - w), base + 6, &text.bytes);
        }
    }

    #[inline(never)]
    pub(super) fn summary(&mut self, s: &Statistics) {
        if s.loaded == 0 {
            return;
        }
        let (w, h) = (i32::from(self.width), i32::from(self.height));
        let landscape = w > h;
        for month in [false, true] {
            let x = if month { w / 2 + 12 } else { 8 };
            let room = if month { w - 6 } else { w / 2 } - x;
            let (count, dose) = if month {
                (&s.month_count, &s.month_dose)
            } else {
                (&s.today_count, &s.today_dose)
            };
            let unit: &[u8] = if count.starts_with(b"1\0") {
                b"shot"
            } else {
                b"shots"
            };
            self.font(if landscape { 18 } else { 12 });
            self.color(if month { MUTED } else { WEIGHT });
            self.label(
                x,
                if landscape { 34 } else { 39 },
                if month { &s.month_name } else { b"Today" },
            );
            self.font(12);
            let available = room - self.measure(unit) - 4;
            let mut y = 54;
            self.font(40);
            if self.measure(count) > available {
                self.font(24);
                y = 66;
            }
            if self.measure(count) > available {
                self.font(12);
                y = 75;
            }
            self.color(TEXT);
            self.label(x - 2, y, count);
            let at = x + self.measure(count) + 3;
            self.font(12);
            self.color(MUTED);
            if at + self.measure(unit) <= x + room {
                self.label(at, 75, unit);
            }
            let mut text = Buffer::default();
            text.append(dose);
            text.append(b" coffee");
            self.color(WEIGHT);
            if self.measure(dose) > room {
                self.font(9);
            }
            let fits = self.measure(&text.bytes) <= room;
            self.label(x, 93, if fits { &text.bytes } else { dose });
        }
        self.days(s);
        self.line(8, h - 31, w - 8, h - 31, LINE);
        self.color(MUTED);
        self.shape(Op::Smooth, (8, h - 14), (13, h - 19), MUTED);
        self.shape(Op::Smooth, (13, h - 19), (18, h - 14), MUTED);
        self.label(28, h - 22, b"Swipe up for statistics");
    }
}
