//! Layout admission is independent of panel drawing. The parser owns the
//! scratch commands exclusively until the entire layout has been admitted.
use super::{field, text::Template};
use crate::snapshots::{Frame, UiCommand};
pub(super) mod op {
    include!(concat!(env!("OUT_DIR"), "/display_ops.rs"));
}
use op::*;

const _: () =
    assert!(size_of::<UiCommand>() == 46 && core::mem::offset_of!(UiCommand, payload) == 22);

pub(super) struct TaskPlot {
    pub span: u32,
    pub observed: u32,
    pub bloom: Option<(u32, u32)>,
    pub pump: Option<u32>,
}

impl UiCommand {
    pub(super) fn task_plot(&self) -> TaskPlot {
        let p = &self.payload;
        let pair = |lo: i16, hi: i16| u32::from(lo as u16) | (u32::from(hi as u16) << 16);
        let start = u32::from_le_bytes([p[0], p[1], p[2], p[3]]);
        let end = u32::from_le_bytes([p[4], p[5], p[6], p[7]]);
        let marker = u32::from_le_bytes([p[10], p[11], p[12], p[13]]);
        TaskPlot {
            span: pair(self.args[2], self.args[3]),
            observed: pair(self.args[4], self.args[5]),
            bloom: (p[8] != 0 || p[9] != 0).then_some((start, end)),
            pump: (p[14] != 0 || p[15] != 0).then_some(marker),
        }
    }

    fn graph_valid(&self) -> bool {
        let plot = self.task_plot();
        let bloom = i16::from_le_bytes([self.payload[8], self.payload[9]]);
        (0..=31).contains(&self.args[0])
            && (self.args[1] == i16::MIN || (0..=1500).contains(&self.args[1]))
            && (bloom == 0 || (bloom == 1 && plot.bloom.is_some_and(|(start, end)| end > start)))
            && plot.span >= 100
    }

    fn template_valid(&self) -> bool {
        self.binding == 0
            || Template::read(
                &self.payload,
                usize::from(self.binding) >= field::RECIPE_NAME,
            )
            .is_some()
    }

    fn text_valid(&self) -> bool {
        for &c in &self.payload {
            if c < 0x20 {
                return c == 0;
            }
        }
        false
    }

    fn valid(&self, width: u16, height: u16) -> bool {
        let point = |x: i16, y: i16| x >= 0 && (x as u16) < width && y >= 0 && (y as u16) < height;
        let radius = |r| (0..=32).contains(&r);
        let [a, b, c, d, e, f] = self.args;
        if usize::from(self.binding) >= Frame::EMPTY.value.len() {
            return false;
        }
        match self.opcode {
            WHEN => self.binding != 0 && a >= 0 && (a as usize) < MAX_COMMANDS,
            END_WHEN | READY_GRAPH | LIVE_GRAPH | TEMPERATURE_GRAPH | PLAN | STATISTICS
            | FILL_SCREEN | TEXT_COLOR => true,
            TEXT_WRAP => matches!(a, 0 | 1),
            FONT => self.font < FONT_COUNT,
            TEXT_SIZE => (250..=4000).contains(&a),
            TEXT | TEXT_RIGHT => self.text_valid() && self.template_valid() && point(a, b),
            LINE => point(a, b) && point(c, d),
            CIRCLE | FILL_CIRCLE => point(a, b) && radius(c),
            ARC => {
                point(a, b)
                    && radius(c)
                    && radius(d)
                    && (0..=360).contains(&e)
                    && (0..=360).contains(&f)
            }
            TASK_GRAPH => self.graph_valid(),
            _ => false,
        }
    }
}

// Encode the pending parent in the WHEN's unused jump slot. END_WHEN
// replaces it with a strictly forward target. A failed parse is discarded.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_display_link(buffer: *mut UiCommand, count: usize) -> i32 {
    if buffer.is_null() || !(1..=MAX_COMMANDS).contains(&count) {
        return -1;
    }
    // SAFETY: the parser has exclusive access to count initialized records.
    let commands = unsafe { core::slice::from_raw_parts_mut(buffer, count) };
    let mut parent = -1_i16;
    let mut graph = false;
    for i in 0..commands.len() {
        match commands[i].opcode {
            WHEN => {
                commands[i].args[0] = parent;
                parent = i as i16;
            }
            END_WHEN => {
                let Some(start) = commands.get_mut(parent as usize) else {
                    return -1;
                };
                parent = core::mem::replace(&mut start.args[0], i as i16);
            }
            TASK_GRAPH => graph = true,
            TEXT | TEXT_RIGHT if !commands[i].template_valid() => return -1,
            _ => (),
        }
    }
    if parent == -1 { i32::from(graph) } else { -1 }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_display_validate(
    buffer: *const UiCommand,
    count: usize,
    width: u16,
    height: u16,
    graph: bool,
) -> bool {
    if buffer.is_null() || !(1..=MAX_COMMANDS).contains(&count) {
        return false;
    }
    // SAFETY: the borrowed input cannot change during admission.
    let commands = unsafe { core::slice::from_raw_parts(buffer, count) };
    if commands.first().map(|c| c.opcode) != Some(FILL_SCREEN) {
        return false;
    }
    let mut seen = false;
    for (i, c) in commands.iter().enumerate() {
        if !c.valid(width, height) {
            return false;
        }
        if c.opcode == WHEN {
            let end = c.args[0] as usize;
            if end <= i || commands.get(end).map(|c| c.opcode) != Some(END_WHEN) {
                return false;
            }
        }
        if c.opcode == TASK_GRAPH && core::mem::replace(&mut seen, true) {
            return false;
        }
    }
    seen == graph
}
