//! Select the plotted quantity from the active objective. Review lanes
//! share the recording origin, including the request-to-pump interval.
use super::{
    axes::{Lane, Source, Trace},
    *,
};
use crate::brew::profile::{DRIVE, FLOW};

fn peak(bins: &[u8], floor: u8, step: i32) -> i32 {
    let n = bins
        .iter()
        .copied()
        .filter(|&b| b < 254)
        .fold(floor, u8::max);
    ((i32::from(n) + step - 1) / step) * step
}

fn ceiling(goal: f64, peak: i32, divisor: i32) -> i32 {
    let measured = f64::from(peak) / f64::from(divisor);
    let extent = goal * 11.0 / 10.0;
    let extent = if extent > measured { extent } else { measured };
    let step = if extent > 60.0 {
        5
    } else if extent > 20.0 {
        2
    } else {
        1
    };
    step * ceil(extent.clamp(1.0, 1e9) / f64::from(step))
}

fn span(frame: &Frame, goal: &Goal) -> u32 {
    let deadline = goal.target_ms.max(goal.exit_ms);
    if deadline == 0 {
        return if frame.observed_ms < 15000 {
            20000
        } else {
            (frame.observed_ms / 5000 + 2).wrapping_mul(5000)
        };
    }
    let end = u64::from(frame.pump_start_ms) + u64::from(deadline);
    let extent = end.max(u64::from(frame.observed_ms));
    let step = if extent < 10000 {
        500
    } else if extent < 40000 {
        1000
    } else {
        5000
    };
    ((extent + extent / 10).div_ceil(step) * step).min(u64::from(u32::MAX)) as u32
}

impl Canvas<'_> {
    fn loading<'a>(frame: &'a Frame, goal: &Goal, guided: bool) -> Lane<'a> {
        let (mut low, mut high) = if guided {
            (f64::from(goal.value), f64::from(goal.value))
        } else {
            (f64::INFINITY, f64::NEG_INFINITY)
        };
        for sample in frame.graph.trace.chunks_exact(4) {
            let n = u16::from_le_bytes([sample[0], sample[1]]);
            if n >= 65534 {
                continue;
            }
            let n = f64::from(n) * 0.1;
            if n < low {
                low = n;
            }
            if n > high {
                high = n;
            }
        }
        if !low.is_finite() {
            low = 0.;
            high = 100.;
        }
        let pad = (high - low) * 0.1;
        let pad = if pad > 1. { pad } else { 1. };
        Lane {
            low: floor(low - pad),
            high: ceil(high + pad),
            unit: b"C",
            trace: Trace::Reading,
            series: Source::Loading(frame),
            target: None,
        }
    }

    pub(super) fn shot(&mut self, frame: &Frame, goal: Option<&Goal>) {
        self.text(Op::Font, 0, 0, b"DejaVu12");
        self.color(MUTED);
        let mode = if goal.is_some() {
            Mode::Brew
        } else {
            Mode::Review
        };
        if mode == Mode::Review && frame.value[f::REVIEW_DETAILS] == 1.0 {
            return;
        }
        let span = goal.map_or(frame.observed_ms, |g| span(frame, g));
        let chart = Chart::new(self, mode, span, frame.pump_start_ms);
        if span == 0 {
            self.text(Op::Text, chart.left, chart.top, b"No recording");
            return;
        }
        self.stages(&chart, frame);
        let (primary, secondary) = Self::objectives(frame, goal);
        self.chart(&chart, Some(&primary), secondary.as_ref(), goal);
    }

    #[inline(never)]
    fn objectives<'a>(frame: &'a Frame, goal: Option<&Goal>) -> (Lane<'a>, Option<Lane<'a>>) {
        let graph = &frame.graph;
        let target = goal.map_or(f64::NAN, |g| f64::from(g.value));
        let guided = target.is_finite() && target > 0.;
        let pump = frame.pump_mode();
        if let Some(g) = goal {
            if frame.value[f::SHOT_LOADING] == 1.0 {
                return (Self::loading(frame, g, guided), None);
            }
            if matches!(pump, DRIVE | FLOW) {
                let drive = pump == DRIVE;
                let bins = if drive {
                    &graph.pump_trace
                } else {
                    &graph.inlet_trace
                };
                let divisor = if drive { 1 } else { 10 };
                let high = if guided {
                    ceiling(target, peak(bins, 0, 1), divisor)
                } else if drive {
                    100
                } else {
                    peak(bins, 60, 20) / 10
                };
                let lane = Lane {
                    low: 0,
                    high,
                    unit: if drive { b"%" } else { b"mL/s" },
                    trace: if drive { Trace::Pump } else { Trace::Reading },
                    series: Source::Bins(frame, bins, divisor as u8),
                    target: None,
                };
                return (lane, None);
            }
        }
        let weighing = goal.is_some() && frame.weight_target();
        let grams = if weighing && guided {
            ceiling(target, peak(&graph.weight_trace, 0, 1), 2)
        } else {
            peak(&graph.weight_trace, 20, 20) / 2
        };
        let weight = Lane {
            low: 0,
            high: grams,
            unit: b"g",
            trace: Trace::Weight,
            series: Source::Bins(frame, &graph.weight_trace, 2),
            target: None,
        };
        if weighing {
            return (weight, None);
        }
        let measured = peak(&graph.pressure_trace, 0, 1);
        let command = peak(&graph.target_pressure_trace, measured as u8, 1);
        let bars = if guided {
            ceiling(target, command, 10)
        } else if command <= 100 {
            10
        } else {
            (command + 19) / 20 * 2
        };
        let pressure = Lane {
            low: 0,
            high: bars,
            unit: b"bar",
            trace: Trace::Reading,
            series: Source::Bins(frame, &graph.pressure_trace, 10),
            target: Some(Source::Bins(frame, &graph.target_pressure_trace, 10)),
        };
        (pressure, goal.is_none().then_some(weight))
    }
}
