//! Retained task plots use packed sensor bins. A gap breaks a line,
//! an unobserved bin leaves it connected. Only flow interpolates gaps.
use super::*;
use crate::snapshots::{Graph, UiCommand};

const LAST: usize = Graph::EMPTY.pump_trace.len() - 1;

struct Plot {
    x: i32,
    y: i32,
    w: i32,
    h: i32,
    left: i32,
    right: i32,
    time: i32,
    span: u32,
}

impl Plot {
    fn new(canvas: &Canvas, span: u32) -> Self {
        if canvas.width > canvas.height {
            Self {
                x: 48,
                y: 158,
                w: 224,
                h: 53,
                left: 8,
                right: 280,
                time: 220,
                span,
            }
        } else {
            Self {
                x: 40,
                y: 168,
                w: 148,
                h: 88,
                left: 4,
                right: 200,
                time: 279,
                span,
            }
        }
    }

    fn x(&self, ms: u32) -> i32 {
        let span = u64::from(self.span);
        self.x + ((self.w as u64 * u64::from(ms.min(self.span)) + span / 2) / span.max(1)) as i32
    }

    fn point(&self, index: usize, height: i32) -> (i32, i32) {
        (
            self.x + index as i32 * self.w / LAST as i32,
            self.y + self.h - height,
        )
    }
}

fn round(n: i32, d: i32) -> i32 {
    let q = n / d;
    let r = n % d;
    q + i32::from(2 * r > d || (2 * r == d && q % 2 != 0))
}

fn temperatures(g: &Graph) -> impl Iterator<Item = u16> + '_ {
    g.trace
        .chunks_exact(4)
        .map(|p| u16::from_le_bytes([p[0], p[1]]))
}

fn range(g: &Graph, target: i16) -> (i32, i32) {
    let mut bounds =
        (target != i16::MIN).then(|| ((i32::from(target) - 200).max(0), i32::from(target) + 50));
    let padding = if bounds.is_some() { 10 } else { 20 };
    for v in temperatures(g).filter(|v| *v <= 1500).map(i32::from) {
        let (lo, hi) = bounds.unwrap_or((v, v));
        bounds = Some((lo.min(v - padding), hi.max(v + padding)));
    }
    bounds.unwrap_or((800, 1050))
}

impl Canvas<'_> {
    fn segment(&mut self, previous: &mut Option<(i32, i32)>, point: (i32, i32), ink: u16) {
        if let Some(start) = previous.replace(point) {
            self.shape(Op::Line, start, point, ink);
        } else {
            self.shape(Op::Dot, point, (1, 0), ink);
        }
    }

    #[inline(never)]
    fn series(&mut self, plot: &Plot, values: impl Iterator<Item = u8>, pressure: bool, ink: u16) {
        let mut previous = None;
        let (limit, scale) = if pressure { (160, 120) } else { (100, 100) };
        for (i, v) in values.enumerate() {
            if v == 254 {
                continue;
            }
            if v > limit {
                previous = None;
                continue;
            }
            let point = plot.point(i, i32::from(v.min(scale)) * plot.h / i32::from(scale));
            self.segment(&mut previous, point, ink);
        }
    }

    #[inline(never)]
    fn flow(&mut self, plot: &Plot, graph: &Graph, observed: u32) {
        let extent = observed.min(plot.span);
        if extent == 0 {
            return;
        }
        let last = (u64::from(extent) * LAST as u64 / u64::from(plot.span.max(1))) as usize;
        let mut valid = graph
            .trace
            .chunks_exact(4)
            .take(last + 1)
            .enumerate()
            .filter_map(|(i, b)| (b[3] <= 250).then_some((i as i32, i32::from(b[3]))));
        let Some(first) = valid.next() else {
            return;
        };
        let mut previous = None;
        let mut left = (0, first.1);
        let mut right = first;
        for i in 0..=last {
            let at = i as i32;
            if at > right.0 {
                left = right;
                right = valid.next().unwrap_or((last as i32, right.1));
            }
            // Keep the numerator exact through interpolation. The legacy
            // renderer rounds only once, when converting to screen pixels.
            let span = (right.0 - left.0).max(1);
            let numerator = left.1 * span + (right.1 - left.1) * (at - left.0);
            let height = (numerator * plot.h + span * 125) / (span * 250).max(1);
            self.segment(&mut previous, plot.point(i, height), WEIGHT);
        }
        if let Some((x, y)) = previous {
            let end = plot.x(extent);
            if end > x {
                self.line(x, y, end, y, WEIGHT);
            }
        }
    }

    #[inline(never)]
    fn task_guides(&mut self, p: &Plot, mask: i16, lo: i32, hi: i32) {
        for y in [p.y, p.y + p.h / 2, p.y + p.h] {
            self.line(p.x, y, p.x + p.w, y, GRID);
        }
        self.font(0);
        self.color(ACCENT);
        let top = p.y - 3;
        let bottom = p.y + p.h - 5;
        let mut label = Buffer::default();
        for (y, n) in [(top, hi), (bottom, lo)] {
            let rounded = n.signum() * round(n.abs(), 10);
            label.clear();
            if rounded < 0 {
                label.push(b'-');
            }
            label.unsigned(rounded.unsigned_abs());
            label.push(b'C');
            self.text(Op::Text, p.left, y, &label.bytes);
        }
        self.color(MUTED);
        self.text(Op::Text, p.x, p.time, b"0");
        label.clear();
        label.unsigned(p.span.wrapping_add(500) / 1000);
        label.push(b's');
        self.text(Op::Right, p.x + p.w, p.time, &label.bytes);
        if mask & 16 != 0 {
            self.color(BLUE);
            self.text(Op::Text, p.left, top + 12, b"12bar");
            self.text(Op::Text, p.left, bottom + 12, b"0bar");
            self.color(MUTED);
        }
        if mask & 6 != 0 {
            self.color(MUTED);
            self.text(Op::Text, p.right, top, b"100%");
            self.text(Op::Text, p.right, bottom, b"0%");
        }
        if mask & 8 != 0 {
            self.color(WEIGHT);
            self.text(Op::Text, p.right, top + 12, b"2.5g/s");
            self.text(Op::Text, p.right, bottom + 12, b"0g/s");
        }
        self.color(MUTED);
    }

    #[inline(never)]
    pub(super) fn task_plot(&mut self, c: &UiCommand, graph: &Graph) {
        let data = c.task_plot();
        let mask = c.args[0];
        let plot = Plot::new(self, data.span);
        let (lo, hi) = range(graph, c.args[1]);
        if let Some((start, end)) = data.bloom {
            let a = plot.x(start);
            let b = plot.x(end);
            if b > a {
                self.rect(a, plot.y, b - a, plot.h, STAGESELECTED);
            }
        }
        self.task_guides(&plot, mask, lo, hi);
        if mask & 1 != 0 {
            let mut previous = None;
            for (i, v) in temperatures(graph).enumerate() {
                if v == 0xfffe {
                    continue;
                }
                if v > 1500 {
                    previous = None;
                    continue;
                }
                let height = round((i32::from(v) - lo) * plot.h, (hi - lo).max(1));
                self.segment(&mut previous, plot.point(i, height), ACCENT);
            }
        }
        if mask & 2 != 0 {
            self.series(
                &plot,
                graph
                    .trace
                    .chunks_exact(4)
                    .filter_map(|p| p.get(2).copied()),
                false,
                AMBER,
            );
        }
        if mask & 4 != 0 {
            self.series(&plot, graph.pump_trace.iter().copied(), false, PUMP);
        }
        if mask & 8 != 0 {
            self.flow(&plot, graph, data.observed);
        }
        if mask & 16 != 0 {
            self.series(&plot, graph.pressure_trace.iter().copied(), true, BLUE);
        }
        if let Some(ms) = data.pump.filter(|_| data.span > 0) {
            let x = plot.x(ms);
            self.line(x, plot.y, x, plot.y + plot.h, PUMP);
        }
    }
}
