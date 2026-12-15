//! The detached layout has one interpreter for both hashing and painting.
//! A command can request a formatted string and then a drawing primitive.
//! No platform callback or borrowed strings survive an interpreter step.
use super::{admit::op::*, field as f, signature::Signature};
use crate::snapshots::{Cursor, Frame, Goal, Graph, Model, PlanPage, Statistics, UiCommand};

#[repr(C)]
pub struct Pass<'a> {
    pub(super) head_us: u64,
    pub(super) frame: &'a Frame,
    pub(super) model: &'a Model,
    pub(super) graph: Option<&'a Graph>,
    // The adapter selects the initialized payload at the union boundary.
    pub(super) plan: Option<&'a PlanPage>,
    pub(super) statistics: Option<&'a Statistics>,
    pub(super) goal: Option<&'a Goal>,
    commands: *const UiCommand,
    count: usize,
    paint: bool,
    thermal_warning: bool,
}

#[repr(u8)]
pub enum Action {
    Done,
    Format,
    Primitive,
    PanelText,
    Plan,
    Statistics,
    Summary,
    LiveGraph,
    Chart,
    ChartWithWindows,
}

impl Pass<'_> {
    fn enabled(&self, field: usize) -> bool {
        if field == f::THERMAL_WARNING {
            return self.thermal_warning;
        }
        field != 0
            && self
                .frame
                .value
                .get(field)
                .is_some_and(|v| v.is_finite() && *v != 0.0)
    }

    fn panel_text(&self, field: usize) -> bool {
        match field {
            f::FIRMWARE | f::THERMAL_READING | f::THERMAL_WARNING => true,
            f::RECIPE_NAME => self.enabled(f::SHOT_PAGE) || self.enabled(f::READY_PAGE),
            f::RECIPE_FOOTER => self.enabled(f::READY_PAGE),
            f::STAGE_CAPTION
            | f::SHOT_TARGET
            | f::SHOT_WARNING
            | f::TIMESTAMP
            | f::OBJECTIVE_READING
            | f::YIELD_G
            | f::REVIEW_STOP => self.enabled(f::SHOT_PAGE),
            _ => false,
        }
    }

    fn draw(&self, command: &UiCommand, field: usize) -> Action {
        match command.opcode {
            PLAN => Action::Plan,
            STATISTICS if self.frame.view == 0 => Action::Summary,
            STATISTICS => Action::Statistics,
            LIVE_GRAPH => Action::LiveGraph,
            TEMPERATURE_GRAPH if self.frame.graph_mask & 1 != 0 => Action::ChartWithWindows,
            TEMPERATURE_GRAPH | READY_GRAPH => Action::Chart,
            TEXT | TEXT_RIGHT if self.panel_text(field) => Action::PanelText,
            _ => Action::Primitive,
        }
    }

    fn step(&self, commands: &[UiCommand], cursor: &mut Cursor) -> Action {
        loop {
            if cursor.format_pending != 0 {
                cursor.format_pending = 0;
            } else {
                let Some(c) = commands.get(cursor.next as usize) else {
                    return Action::Done;
                };
                cursor.next += 1;
                let field = usize::from(c.binding);
                match c.opcode {
                    WHEN => {
                        if self.enabled(field) != (c.args[1] != 0) {
                            // Even a malformed mailbox must never rewind.
                            let next = i32::from(c.args[0]) + 1;
                            if next <= cursor.next as i32 {
                                return Action::Done;
                            }
                            cursor.next = next as u32;
                        }
                        continue;
                    }
                    END_WHEN => continue,
                    PLAN if self.plan.is_none() => continue,
                    STATISTICS if self.statistics.is_none() => continue,
                    _ => (),
                }
                cursor.command = *c;
                cursor.field = c.binding;
                if c.binding != 0 && !matches!(c.opcode, PLAN | STATISTICS) {
                    let Some(&v) = self.frame.value.get(field) else {
                        return Action::Done;
                    };
                    if matches!(c.opcode, TEXT | TEXT_RIGHT) {
                        cursor.format_pending = 1;
                        return Action::Format;
                    }
                    cursor.command.color = if c.reserved == 1 {
                        v as u16
                    } else if self.enabled(field) {
                        c.color
                    } else {
                        c.alternate_color
                    };
                    cursor.command.binding = 0;
                }
            }
            if self.paint {
                return self.draw(&cursor.command, usize::from(cursor.field));
            }
            let mut signature = Signature(cursor.signature);
            signature.include(self, &cursor.command);
            cursor.signature = signature.0;
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_display_next(pass: &Pass<'_>, cursor: &mut Cursor) -> Action {
    if pass.commands.is_null() || pass.count > MAX_COMMANDS {
        return Action::Done;
    }
    // SAFETY: the display owns the detached, initialized layout through
    // both passes. Only the separate one-command cursor can be modified.
    let commands = unsafe { core::slice::from_raw_parts(pass.commands, pass.count) };
    if cursor.next == 0 {
        cursor.signature = 1469598103934665603;
    }
    pass.step(commands, cursor)
}
