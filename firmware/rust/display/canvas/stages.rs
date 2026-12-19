//! Paint backwards so a stage shorter than a pixel remains visible at
//! the start of its successor. Touch selection uses the same rounding.
use super::*;

const HEAT: usize = STAGES.len() - 1;

impl Canvas<'_> {
    fn band(&mut self, chart: &Chart, start: u32, end: u32, index: usize, selected: bool) {
        if start >= chart.span || end < start {
            return;
        }
        let left = chart.x(start);
        let width = chart.x(end) - left;
        let [ink, band, highlight, _] = STAGES[index % STAGES.len()];
        self.rect(
            left,
            chart.top,
            width.max(1),
            chart.height,
            if selected { highlight } else { band },
        );
        if chart.mode == Mode::Review {
            let length = (width - 2).max(1);
            self.rect(left, chart.footer, length, 8, ink);
            if selected {
                self.rect(left, chart.footer + 6, length, 2, TEXT);
            }
        }
    }

    fn numbered(&mut self, chart: &Chart, frame: &Frame, finishing: bool) {
        let start = frame.pump_start_ms;
        if start > 0 {
            self.rect(
                chart.left,
                chart.top,
                chart.x(start) - chart.left,
                chart.height,
                STAGES[HEAT][1],
            );
        }
        let review = chart.mode == Mode::Review;
        let mut end = frame.stage_end_ms;
        for (index, &at) in frame
            .stage_start_ms
            .iter()
            .take(usize::from(frame.stage_entries))
            .enumerate()
            .rev()
        {
            let selected = if review {
                usize::from(frame.inspected_stage_plus_one) == index + 1
            } else {
                usize::from(frame.stage_entries) == index + 1 && !finishing
            };
            self.band(
                chart,
                start.wrapping_add(at),
                start.wrapping_add(end),
                index,
                selected,
            );
            end = at;
        }
        if review {
            let seconds = frame.value[f::TOTAL_TIME];
            let last = chart.x(start.wrapping_add(frame.stage_end_ms));
            let end = if seconds.is_finite() && seconds >= 0.0 {
                chart.x(start.wrapping_add((seconds * 1000. + 0.5) as u32))
            } else {
                chart.x(chart.span)
            };
            for x in (last + 2..end).step_by(5) {
                self.rect(x, chart.footer + 3, 2, 2, MUTED);
            }
        }
    }

    fn phases(&mut self, chart: &Chart, frame: &Frame, finishing: bool) -> (usize, usize) {
        let review = chart.mode == Mode::Review;
        let v = &frame.value;
        let preinfusion =
            v[f::PREINFUSION_TIME].is_finite() || (!review && v[f::PREINFUSION] == 1.);
        let count = 1 + usize::from(preinfusion) + usize::from(finishing);
        let current = if preinfusion && !v[f::BREWING_TIME].is_finite() {
            1
        } else {
            count
        };
        let mut at = 0u32;
        for (i, &duration) in v[f::PREHEAT_TIME..=f::FINISHING_TIME].iter().enumerate() {
            if !duration.is_finite() || duration < 0. {
                continue;
            }
            let end = at.wrapping_add((duration * 1000. + 0.5) as u32);
            let index = match i {
                0 => HEAT,
                1 => 0,
                _ => i - 2 + usize::from(preinfusion),
            };
            if end > at {
                self.band(
                    chart,
                    at,
                    end,
                    index,
                    if review {
                        usize::from(frame.inspected_stage_plus_one) == i + 1
                    } else {
                        index + 1 == current
                    },
                );
            }
            at = end;
        }
        (count, current)
    }

    #[inline(never)]
    pub(super) fn stages(&mut self, chart: &Chart, frame: &Frame) {
        let review = chart.mode == Mode::Review;
        let loading = !review && frame.value[f::SHOT_LOADING] == 1.;
        let finishing = frame.value[f::FINISHING_TIME].is_finite();
        let (count, current) = if loading {
            self.band(chart, 0, frame.observed_ms, HEAT, true);
            (1, 1)
        } else if frame.stage_count > 0 {
            self.numbered(chart, frame, finishing);
            (
                usize::from(frame.stage_count),
                usize::from(frame.stage_entries),
            )
        } else {
            self.phases(chart, frame, finishing)
        };
        if review {
            return;
        }
        let n = count as i32;
        if n <= 0 {
            return;
        };
        let available = i32::from(self.width) - 16;
        let fraction = frame.value[f::STAGE_FRACTION];
        for i in 0..count {
            let left = i as i32 * available / n;
            let width = (i as i32 + 1) * available / n - left - 2;
            let active = i + 1 == current && (frame.stage_count == 0 || !finishing);
            let measured = active && fraction.is_finite();
            let [ink, _, _, pending] = STAGES[if loading { HEAT } else { i % STAGES.len() }];
            self.rect(
                8 + left,
                chart.footer,
                width,
                8,
                if i < current && !measured && !loading {
                    ink
                } else {
                    pending
                },
            );
            if measured {
                let fill = (f64::from(width) * fraction.clamp(0., 1.) + 0.5) as i32;
                if fill != 0 {
                    self.rect(8 + left, chart.footer, fill, 8, ink);
                }
            }
            if active && !loading {
                self.rect(8 + left, chart.footer + 6, width, 2, ink);
            }
        }
    }
}
