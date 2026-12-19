//! Only data which contributes to a rendered command can invalidate the panel.
//! Hash fields explicitly. ABI padding is not part of a layout or a sample.
use super::{admit::op::*, field as f, render::Pass};
use crate::snapshots::{Cursor, Graph, PlanPage, Statistics, UiCommand};

pub(super) struct Signature(pub(super) u64);

impl Signature {
    #[inline(never)]
    fn bytes(&mut self, data: &[u8]) {
        for &byte in data {
            self.0 = (self.0 ^ u64::from(byte)).wrapping_mul(1099511628211);
        }
    }

    fn values(&mut self, data: &[f64]) {
        for &value in data {
            self.bytes(&value.to_le_bytes());
        }
    }

    fn words(&mut self, data: &[u32]) {
        for &value in data {
            self.bytes(&value.to_le_bytes());
        }
    }

    fn command(&mut self, c: &UiCommand) {
        self.bytes(&[c.opcode, c.font]);
        self.bytes(&c.color.to_le_bytes());
        self.bytes(&c.background_color.to_le_bytes());
        self.bytes(&[c.binding, c.reserved]);
        self.bytes(&c.alternate_color.to_le_bytes());
        for v in c.args {
            self.bytes(&v.to_le_bytes());
        }
        self.bytes(&c.payload);
    }

    fn graph(&mut self, g: &Graph) {
        self.bytes(&g.trace);
        self.bytes(&g.pump_trace);
        self.bytes(&g.pressure_trace);
        self.bytes(&g.weight_trace);
        self.bytes(&g.inlet_trace);
        self.bytes(&g.target_pressure_trace);
    }

    fn plan(&mut self, page: &PlanPage) {
        self.bytes(&page.heading);
        for row in &page.rows {
            for text in row {
                self.bytes(text);
            }
        }
        self.bytes(&page.page.to_le_bytes());
        self.bytes(&page.count.to_le_bytes());
        self.bytes(&[page.row_count]);
    }

    fn statistics(&mut self, s: &Statistics) {
        self.bytes(&s.today_count);
        self.bytes(&s.today_dose);
        self.bytes(&s.month_count);
        self.bytes(&s.month_dose);
        self.bytes(&s.date_label);
        self.bytes(&s.month_label);
        self.bytes(&s.month_name);
        self.bytes(&s.coverage_note);
        self.bytes(&s.status);
        for label in &s.week_labels {
            self.bytes(label);
        }
        self.words(&s.week_counts);
        self.words(&s.day_counts);
        self.bytes(&[
            s.day_count,
            s.week_count,
            s.loaded,
            s.today_partial,
            s.month_partial,
        ]);
    }

    // Keep the command hash temporaries out of the label formatting path.
    #[inline(never)]
    pub(super) fn include(&mut self, view: &Pass<'_>, cursor: &Cursor) {
        let command = &cursor.command;
        self.command(command);
        let frame = view.frame;
        let v = &frame.value;
        match command.opcode {
            PLAN => {
                if let Some(page) = view.plan {
                    self.plan(page);
                    self.bytes(&frame.recipe_name);
                    self.bytes(&cursor.footer);
                }
            }
            STATISTICS => {
                if let Some(page) = view.statistics {
                    self.statistics(page);
                }
            }
            READY_GRAPH | TEMPERATURE_GRAPH => {
                self.bytes(&view.head_us.to_le_bytes());
                self.bytes(&v[f::DISPLAY_TARGET].to_le_bytes());
                self.bytes(&[frame.graph_mask]);
                if command.opcode == TEMPERATURE_GRAPH {
                    for w in view
                        .model
                        .windows
                        .iter()
                        .take(view.model.window_count as usize)
                    {
                        self.bytes(&w.start_us.to_le_bytes());
                        self.bytes(&w.end_us.to_le_bytes());
                        self.bytes(&[w.complete]);
                    }
                }
            }
            LIVE_GRAPH => {
                self.graph(&frame.graph);
                self.bytes(&v[f::RECIPE_TEMPERATURE].to_le_bytes());
                self.words(&[
                    frame.span_ms,
                    frame.observed_ms,
                    frame.bloom_start_ms,
                    frame.bloom_end_ms,
                    frame.pump_start_ms,
                ]);
                self.values(&v[f::PREHEAT_TIME..=f::FINISHING_TIME]);
                self.bytes(&[frame.graph_mask, frame.view]);
                self.bytes(&v[f::PROFILE_PUMP].to_le_bytes());
                self.bytes(&[frame.stage_count, frame.inspected_stage_plus_one]);
                if let Some(goal) = view.goal {
                    self.words(&[
                        goal.target_ms,
                        goal.exit_ms,
                        goal.value.to_bits(),
                        goal.projected_c.to_bits(),
                    ]);
                    self.bytes(&v[f::SHOT_LOADING].to_le_bytes());
                    self.bytes(&v[f::STAGE_FRACTION].to_le_bytes());
                }
                if frame.stage_count != 0 {
                    for value in frame
                        .stage_start_ms
                        .iter()
                        .take(usize::from(frame.stage_entries))
                    {
                        self.bytes(&value.to_le_bytes());
                    }
                    self.bytes(&frame.stage_end_ms.to_le_bytes());
                }
            }
            TASK_GRAPH => {
                if let Some(graph) = view.graph {
                    self.graph(graph);
                }
            }
            _ => (),
        }
    }
}
