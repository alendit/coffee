//! Paint a detached frame on the panel. A paint operation borrows
//! one fixed-width primitive. Editor previews use batches so a MicroPython
//! allocation or exception can never unwind across a live Rust call.
use super::{admit::op, field as f, render::Pass, text::Buffer};
use crate::{
    Context,
    snapshots::{Cursor, Frame, Goal, Model, UiPayload},
};
use core::mem::MaybeUninit;

mod axes;
mod pages;
mod panel;
mod shot;
mod stages;
mod task;
pub(super) mod thermal;
pub(super) mod update;

pub(super) mod palette {
    #![allow(dead_code)]
    include!(concat!(env!("OUT_DIR"), "/palette.rs"));
}
use palette::*;

#[repr(u8)]
#[derive(Clone, Copy, PartialEq)]
enum Op {
    Line,
    Dot,
    Font,
    Color,
    Text,
    Right,
    Measure,
    Rect,
    Face,
    Pixel,
    Smooth,
    Clear,
    Outline,
}

#[derive(Clone, Copy)]
#[repr(C)]
struct Mark {
    x: i16,
    y: i16,
    x2: i16,
    y2: i16,
    color: u16,
    op: Op,
    text: UiPayload,
}

const _: () = assert!(size_of::<Mark>() == 36 && core::mem::offset_of!(Mark, text) == 11);

#[repr(C)]
struct Preview {
    offset: u32,
    total: u32,
    commands: [MaybeUninit<Mark>; 32],
}

#[repr(C)]
pub struct Canvas<'a> {
    pub(super) context: Context,
    #[cfg(not(target_arch = "xtensa"))]
    emit: Option<extern "C" fn(Context, &Mark, *const u8) -> i32>,
    preview: Option<&'a mut Preview>,
    width: u16,
    height: u16,
}

#[cfg(target_arch = "xtensa")]
unsafe extern "C" {
    fn coffee_canvas_draw(context: Context, mark: &Mark, caption: *const u8) -> i32;
}

impl Canvas<'_> {
    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub(super) fn stale_marker(&self, command: &mut crate::snapshots::UiCommand) {
        command.opcode = op::CIRCLE;
        command.args[..3].copy_from_slice(&[(self.width as i16).saturating_sub(90), 23, 3]);
        command.color = AMBER;
    }

    fn send(&mut self, mark: &Mark) -> i32 {
        self.send_with(mark, None)
    }

    #[inline(never)]
    fn send_with(&mut self, mark: &Mark, caption: Option<&[u8; 80]>) -> i32 {
        if let Some(batch) = self.preview.as_mut() {
            if mark.op == Op::Measure {
                return mark.text.iter().take_while(|&&c| c != 0).count() as i32 * 8;
            }
            if let Some(command) = batch
                .commands
                .get_mut(batch.total.wrapping_sub(batch.offset) as usize)
            {
                command.write(*mark);
            }
            batch.total += 1;
            return 0;
        }
        let caption = caption.map_or(core::ptr::null(), |line| line.as_ptr());
        #[cfg(not(target_arch = "xtensa"))]
        {
            self.emit
                .map_or(0, |emit| emit(self.context, mark, caption))
        }
        #[cfg(target_arch = "xtensa")]
        // SAFETY: the display owns the canvas for this call. The fixed
        // M5 adapter consumes the mark immediately and retains no pointer.
        unsafe {
            coffee_canvas_draw(self.context, mark, caption)
        }
    }

    fn shape(&mut self, op: Op, from: (i32, i32), to: (i32, i32), color: u16) {
        self.send(&Mark {
            op,
            x: from.0 as i16,
            y: from.1 as i16,
            x2: to.0 as i16,
            y2: to.1 as i16,
            color,
            text: UiPayload::default(),
        });
    }

    fn rect(&mut self, x: i32, y: i32, w: i32, h: i32, color: u16) {
        self.shape(Op::Rect, (x, y), (w, h), color);
    }

    fn line(&mut self, x: i32, y: i32, x2: i32, y2: i32, color: u16) {
        self.shape(Op::Line, (x, y), (x2, y2), color);
    }

    fn color(&mut self, c: u16) {
        self.shape(Op::Color, (0, 0), (0, 0), c);
    }

    fn text(&mut self, op: Op, x: i32, y: i32, label: &[u8]) -> i32 {
        let mut mark = Mark {
            op,
            x: x as i16,
            y: y as i16,
            x2: 0,
            y2: 0,
            color: 0,
            text: UiPayload::default(),
        };
        for (c, &v) in mark.text.iter_mut().take(23).zip(label) {
            if v == 0 {
                break;
            }
            *c = v;
        }
        self.send(&mark)
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Mode {
    Rolling,
    Brew,
    Review,
}

struct Chart {
    left: i32,
    width: i32,
    top: i32,
    height: i32,
    axis: i32,
    time: i32,
    footer: i32,
    span: u32,
    zero: u32,
    mode: Mode,
}

impl Chart {
    fn new(canvas: &Canvas, mode: Mode, span: u32, zero: u32) -> Self {
        let (w, h) = (i32::from(canvas.width), i32::from(canvas.height));
        let landscape = w > h;
        let (top, footer) = match (mode, landscape) {
            (Mode::Review, true) => (104, 86),
            (Mode::Review, false) => (114, 96),
            (_, true) => (98, 31),
            (_, false) => (136, 31),
        };
        Self {
            left: 52,
            width: w - 64,
            top,
            height: h - 52 - top,
            axis: 0,
            time: h - 47,
            footer,
            mode,
            span,
            zero,
        }
    }

    fn x(&self, ms: u32) -> i32 {
        if ms >= self.span {
            return self.left + self.width;
        }
        self.left
            + ((u64::from(ms) * self.width as u64 + u64::from(self.span / 2))
                / u64::from(self.span)) as i32
    }
}

#[inline(never)]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_display_paint(
    canvas: &mut Canvas<'_>,
    pass: Option<&Pass<'_>>,
    cursor: Option<&Cursor>,
    thermal: Option<&thermal::Readings<'_>>,
) {
    if !matches!((canvas.width, canvas.height), (320, 240) | (240, 320)) {
        return;
    }
    if let Some(batch) = canvas.preview.as_mut() {
        batch.total = 0;
    }
    if let (Some(pass), Some(cursor)) = (pass, cursor) {
        match cursor.command.opcode {
            op::TASK_GRAPH => {
                if let Some(graph) = pass.graph {
                    canvas.task_plot(&cursor.command, graph);
                }
            }
            op::LIVE_GRAPH => canvas.shot(pass.frame, pass.goal),
            op::PLAN => {
                if let Some(page) = pass.plan {
                    canvas.plan(pass.frame, page, cursor);
                }
            }
            op::STATISTICS => {
                if let Some(stats) = pass.statistics {
                    if pass.frame.view == 0 {
                        canvas.summary(stats);
                    } else {
                        canvas.statistics(stats);
                    }
                }
            }
            op::TEXT | op::TEXT_RIGHT => canvas.panel_text(pass.frame, cursor),
            _ => (),
        }
    } else if let Some(readings) = thermal {
        // SAFETY: valid for the duration of this call, each non-null
        // sample source covers its count (times covers the larger count).
        unsafe {
            canvas.rolling(readings);
        }
    }
}

fn floor(n: f64) -> i32 {
    let v = n as i32;
    v.saturating_sub(i32::from(n < f64::from(v)))
}

fn ceil(n: f64) -> i32 {
    let v = n as i32;
    v.saturating_add(i32::from(n > f64::from(v)))
}
