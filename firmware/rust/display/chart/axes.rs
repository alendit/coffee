//! Physical-unit traces and guides share one time axis. Preserve dash
//! phase in screen pixels regardless of the observation cadence.
use super::{thermal::Window, *};

#[derive(PartialEq, Copy, Clone)]
pub(super) enum Trace {
    Reading,
    Weight,
    Heat,
    Pump,
    Target,
}

pub(super) enum Source<'a> {
    Bins(&'a Frame, &'a [u8], u8),
    Loading(&'a Frame),
    History(Window<'a>, &'a [f64]),
    Guide(f64),
}

impl Source<'_> {
    #[inline(never)]
    fn point(&self, index: usize) -> Option<(u32, f64, bool)> {
        use Source::*;
        match self {
            Guide(value) => {
                (index < 2).then_some((if index == 0 { 0 } else { 60000 }, *value, false))
            }
            History(window, values) => window.point(values, index),
            Bins(frame, _, _) | Loading(frame) => {
                let last = frame.graph.pump_trace.len() - 1;
                if index > last {
                    return None;
                }
                let at = |i: usize| (i as u64 * u64::from(frame.span_ms) / last as u64) as u32;
                if at(index) > frame.observed_ms {
                    return None;
                }
                let value = if let Bins(_, bins, divisor) = self {
                    let &n = bins.get(index)?;
                    if n < 254 {
                        f64::from(n) / f64::from(*divisor)
                    } else {
                        f64::NAN
                    }
                } else {
                    let sample = frame.graph.trace.get(index * 4..)?;
                    let n = u16::from_le_bytes([*sample.first()?, *sample.get(1)?]);
                    if n < 65534 {
                        f64::from(n) / 10.0
                    } else {
                        f64::NAN
                    }
                };
                Some((at(index + 1).min(frame.observed_ms), value, false))
            }
        }
    }
}

pub(super) struct Lane<'a> {
    pub low: i32,
    pub high: i32,
    pub unit: &'static [u8],
    pub trace: Trace,
    pub series: Source<'a>,
    pub target: Option<Source<'a>>,
}

impl Buffer {
    fn signed(&mut self, n: i32) {
        if n < 0 {
            self.push(b'-');
        }
        self.unsigned(n.unsigned_abs());
    }
}

#[derive(Copy, Clone)]
struct Scale {
    low: i32,
    high: i32,
    top: i32,
    height: i32,
    factor: f64,
}
impl Scale {
    fn new(lane: &Lane, top: i32, height: i32) -> Self {
        Self {
            low: lane.low,
            high: lane.high,
            top,
            height,
            factor: f64::from(height) / (f64::from(lane.high) - f64::from(lane.low)),
        }
    }
    fn y(self, value: f64) -> i32 {
        if value >= f64::from(self.high) {
            self.top
        } else if value <= f64::from(self.low) {
            self.top + self.height
        } else {
            self.top + self.height - ((value - f64::from(self.low)) * self.factor + 0.5) as i32
        }
    }
}

impl Canvas<'_> {
    fn dash(&mut self, (x, y): (i32, i32), (x2, y2): (i32, i32), mut phase: i32) -> i32 {
        let (dx, dy) = (x2 - x, y2 - y);
        let length = dx.max(dy.abs());
        if length <= 0 {
            return phase;
        };
        let mut i = 0;
        while i < length {
            let next = (i + if phase < 5 { 5 } else { 9 } - phase).min(length);
            if phase < 5 {
                self.line(
                    x + dx * i / length,
                    y + dy * i / length,
                    x + dx * (next - 1) / length,
                    y + dy * (next - 1) / length,
                    TARGET,
                );
            }
            phase = (phase + next - i) % 9;
            i = next;
        }
        phase
    }

    fn trace(&mut self, chart: &Chart, scale: &Scale, kind: Trace, source: &Source) {
        let color = match kind {
            Trace::Target => TARGET,
            Trace::Heat => AMBER,
            Trace::Pump => PUMP,
            Trace::Weight => WEIGHT,
            Trace::Reading => BLUE,
        };
        let mut last = None;
        let mut phase = 0;
        let mut any = false;
        for i in 0..crate::snapshots::Graph::EMPTY.pump_trace.len() {
            let Some((at, value, gap)) = source.point(i) else {
                break;
            };
            if at > chart.span {
                break;
            }
            if gap || !value.is_finite() {
                last = None;
            }
            if !value.is_finite() {
                continue;
            }
            let (x, y) = (chart.x(at), scale.y(value));
            if let Some((px, py)) = last {
                if kind == Trace::Target {
                    phase = self.dash((px, py), (x, y), phase);
                } else if matches!(kind, Trace::Heat | Trace::Pump) {
                    self.line(px, py, x, py, color);
                    if py != y {
                        self.line(x, py, x, y, color);
                    }
                } else {
                    self.line(px, py, x, y, color);
                    if (y - py).abs() > x - px {
                        self.line(px + 1, py, x + 1, y, color);
                    } else {
                        self.line(px, py - 1, x, y - 1, color);
                    }
                }
            } else {
                phase = 0;
                if kind == Trace::Target {
                    self.line(x, y, x, y, color);
                } else {
                    self.shape(Op::Dot, (x, y), (1, 0), color);
                }
            }
            any = true;
            last = Some((x, y));
        }
        if kind == Trace::Target {
            return;
        }
        if !any && chart.mode != Mode::Rolling {
            self.text(
                Op::Text,
                chart.left + 8,
                scale.top + scale.height / 2 - 5,
                b"Unavailable",
            );
        } else if let Some(point) = last.filter(|_| chart.mode != Mode::Review) {
            self.shape(Op::Dot, point, (3, 0), color);
        }
    }

    #[inline(never)]
    fn grid(&mut self, chart: &Chart, lane: Option<&Lane>, top: i32, height: i32) {
        let (left, right) = (chart.left, chart.left + chart.width);
        let steps = if height < 30 {
            1
        } else if height < 50 {
            2
        } else {
            4
        };
        let rolling = chart.mode == Mode::Rolling;
        let bias = if chart.axis != 0 { steps / 2 } else { 0 };
        let x = left - if rolling { 7 } else { 6 };
        if rolling && lane.is_some() {
            self.color(BLUE);
        }
        for i in 0..=steps {
            let y = top + (i * height + bias) / steps;
            self.line(left, y, right, y, GRID);
            let Some(lane) = lane else {
                continue;
            };
            let mut label = Buffer::default();
            if i == 0 {
                label.signed(lane.high);
                let number = label.len;
                label.append(lane.unit);
                if self.text(Op::Measure, 0, 0, &label.bytes) > x - 3 {
                    label.len = number;
                    if let Some(end) = label.bytes.get_mut(number) {
                        *end = 0;
                    }
                    self.text(Op::Right, x, y + 8, lane.unit);
                }
            } else if i == steps {
                label.signed(lane.low);
            } else if steps == 4 && i == 2 {
                let sum = lane.high.wrapping_add(lane.low);
                if sum == -1 {
                    label.push(b'-');
                }
                label.signed(sum / 2);
                if sum % 2 != 0 {
                    label.append(b".5");
                }
            } else {
                continue;
            }
            self.text(Op::Right, x, y - 6, &label.bytes);
        }
    }

    #[inline(never)]
    fn guides(&mut self, chart: &Chart, s: &Scale, goal: &Goal) {
        let (left, right) = (chart.left, chart.left + chart.width);
        let (top, height) = (s.top, s.height);
        if goal.value.is_finite() {
            let y = s.y(f64::from(goal.value));
            self.dash((left, y), (right, y), 0);
        }
        for clock in [goal.target_ms, goal.exit_ms] {
            if clock != 0 {
                let x = chart.x(chart.zero.wrapping_add(clock));
                self.dash((x, top), (x, top + height), 0);
            }
        }
    }

    fn lane(
        &mut self,
        chart: &Chart,
        lane: Option<&Lane>,
        heater: Option<&Lane>,
        top: i32,
        height: i32,
        goal: Option<&Goal>,
    ) {
        self.grid(chart, lane, top, height);
        let scale = lane.map(|l| Scale::new(l, top, height));
        if let Some(s) = &scale {
            if let Some(goal) = goal {
                self.guides(chart, s, goal);
            }
            if let Some(target) = lane.and_then(|l| l.target.as_ref()) {
                self.trace(chart, s, Trace::Target, target);
            }
        }
        if let Some(h) = heater {
            self.color(AMBER);
            for (i, text) in [b"100%".as_slice(), b"50%", b"0%"].iter().enumerate() {
                self.text(Op::Text, chart.axis, top + i as i32 * height / 2 - 6, text);
            }
            self.trace(chart, &Scale::new(h, top, height), h.trace, &h.series);
        }
        if let (Some(lane), Some(s)) = (lane, scale) {
            self.trace(chart, &s, lane.trace, &lane.series);
        }
    }

    #[inline(never)]
    fn time_axis(&mut self, chart: &Chart) {
        self.text(Op::Font, 0, 0, b"DejaVu12");
        self.color(MUTED);
        let span = chart.span;
        if span == 0 {
            return;
        }
        let wide = chart.width > 200;
        let step = if chart.axis != 0 {
            if wide { 15000 } else { 20000 }
        } else if span < 5000 {
            1000
        } else if span < 12000 {
            2000
        } else {
            span.div_ceil(if wide { 30000 } else { 20000 }) * 5000
        };
        let mut edge = 0;
        let Some(step) = core::num::NonZeroU32::new(step) else {
            return;
        };
        let mut at = chart.zero % step;
        while at <= span {
            let x = chart.x(at);
            self.line(x, chart.top, x, chart.top + chart.height, GRID);
            let mut label = Buffer::default();
            if chart.mode == Mode::Rolling && at == span {
                label.append(b"now");
            } else {
                label.signed(at.wrapping_sub(chart.zero) as i32 / 1000);
                label.push(b's');
            }
            let width = self.text(Op::Measure, 0, 0, &label.bytes);
            let mut left = x - width / 2;
            if chart.axis == 0 {
                left = left.min(chart.left + chart.width + 9 - width);
            }
            if left >= edge + 5 {
                self.text(Op::Text, left, chart.time, &label.bytes);
                edge = left + width;
            }
            if span - at < step.get() {
                break;
            }
            at += step.get();
        }
    }

    pub(super) fn chart(
        &mut self,
        chart: &Chart,
        primary: Option<&Lane>,
        secondary: Option<&Lane>,
        goal: Option<&Goal>,
    ) {
        self.time_axis(chart);
        if chart.mode == Mode::Review && secondary.is_some() {
            let lower = (chart.height - 15) / 2;
            self.lane(
                chart,
                primary,
                None,
                chart.top,
                chart.height - lower - 15,
                None,
            );
            self.lane(
                chart,
                secondary,
                None,
                chart.top + chart.height - lower,
                lower,
                None,
            );
        } else {
            self.lane(chart, primary, secondary, chart.top, chart.height, goal);
        }
    }
}
