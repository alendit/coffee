//! A shot can outlive its planned duration. Move bins left in place as the
//! horizon expands. A missing sample (254) must never erase a gap (255).
use crate::snapshots::{Frame, Graph, Observation};

const BINS: usize = Graph::EMPTY.pump_trace.len();
const LAST: usize = BINS - 1;
const GAP: u8 = 255;
const EMPTY: u8 = 254;

fn ceil_positive(n: f64) -> f64 {
    let floor = n as u32 as f64;
    floor + f64::from(n > floor)
}

impl Observation {
    pub(super) fn span(&self, elapsed: u32) -> u32 {
        let target = if self.recipe_time.is_finite() && self.recipe_time > 0.0 {
            self.recipe_time.clamp(0.0, 600.0)
        } else {
            30.0
        };
        let origin = if self.preinfusion_enabled != 0 && self.start_us != 0 {
            self.normal_start_us.saturating_sub(self.start_us) as f64 / 1e6
        } else {
            0.0
        };
        let offset = if self.request_us != 0 {
            self.start_us.saturating_sub(self.request_us) as f64 / 1e6
        } else {
            0.0
        };
        let planned = target + origin + 10.0;
        let actual = f64::from(elapsed) / 1000.0 - offset;
        let required = if planned > actual { planned } else { actual };
        let required = if required > 40.0 { required } else { 40.0 };
        (ceil_positive((ceil_positive(required / 5.0) * 5.0 + offset) / 5.0) * 5000.0) as u32
    }
}

fn merged(old: u8, new: u8) -> u8 {
    if old == GAP || new == EMPTY { old } else { new }
}

impl Graph {
    pub(super) fn clear(&mut self) {
        for i in 0..BINS {
            self.trace[i * 4] = EMPTY;
            self.trace[i * 4 + 1] = GAP;
            self.trace[i * 4 + 2] = EMPTY;
            self.trace[i * 4 + 3] = EMPTY;
        }
        self.pump_trace.fill(EMPTY);
        self.pressure_trace.fill(EMPTY);
        self.weight_trace.fill(EMPTY);
        self.inlet_trace.fill(EMPTY);
        self.target_pressure_trace.fill(EMPTY);
    }

    fn extend(&mut self, old: u32, span: u32) {
        if span <= old {
            return;
        }
        for i in 1..BINS {
            let dst = ((i as u64 * u64::from(old) / u64::from(span)) as usize).min(LAST);
            let from = i * 4;
            let to = dst * 4;
            let (lo, hi) = (self.trace[from], self.trace[from + 1]);
            if (lo, hi) != (EMPTY, GAP) && (self.trace[to], self.trace[to + 1]) != (GAP, GAP) {
                self.trace[to] = lo;
                self.trace[to + 1] = hi;
            }
            self.trace[to + 2] = merged(self.trace[to + 2], self.trace[from + 2]);
            self.trace[to + 3] = merged(self.trace[to + 3], self.trace[from + 3]);
            self.trace[from] = EMPTY;
            self.trace[from + 1] = GAP;
            self.trace[from + 2] = EMPTY;
            self.trace[from + 3] = EMPTY;
            if self.pump_trace[i] != EMPTY {
                self.pump_trace[dst] = self.pump_trace[i];
            }
            if self.target_pressure_trace[i] != EMPTY {
                self.target_pressure_trace[dst] = self.target_pressure_trace[i];
            }
            self.weight_trace[dst] = merged(self.weight_trace[dst], self.weight_trace[i]);
            self.inlet_trace[dst] = merged(self.inlet_trace[dst], self.inlet_trace[i]);
            self.pressure_trace[dst] = merged(self.pressure_trace[dst], self.pressure_trace[i]);
            self.pump_trace[i] = EMPTY;
            self.target_pressure_trace[i] = EMPTY;
            self.weight_trace[i] = EMPTY;
            self.inlet_trace[i] = EMPTY;
            self.pressure_trace[i] = EMPTY;
        }
    }

    pub(super) fn record(&mut self, o: &Observation, elapsed: u32, span: u32) {
        let bin = (u64::from(elapsed) * LAST as u64)
            .checked_div(u64::from(span))
            .unwrap_or(0)
            .min(LAST as u64) as usize;
        self.target_pressure_trace[bin] =
            if o.pressure_commanded != 0 && (0.0..=16.0).contains(&o.pressure_target) {
                (o.pressure_target * 10.0 + 0.5) as u8
            } else {
                GAP
            };
        if self.inlet_trace[bin] != GAP {
            self.inlet_trace[bin] = if (0.0..=25.3).contains(&o.inlet) {
                (o.inlet * 10.0 + 0.5) as u8
            } else {
                GAP
            };
        }
        if self.weight_trace[bin] != GAP {
            self.weight_trace[bin] = if o.weight_valid != 0 && o.weight <= 126.5 {
                (o.weight * 2.0 + 0.5) as u8
            } else {
                GAP
            };
        }
        let base = bin * 4;
        if o.temperature_gap != 0 {
            self.trace[base] = GAP;
            self.trace[base + 1] = GAP;
        } else if o.temperature.is_finite()
            && (self.trace[base], self.trace[base + 1]) != (GAP, GAP)
        {
            let temp = (o.temperature.clamp(0.0, 150.0) * 10.0 + 0.5) as u16;
            [self.trace[base], self.trace[base + 1]] = temp.to_le_bytes();
        }
        if self.trace[base + 2] != GAP {
            self.trace[base + 2] = if o.heater.is_finite() {
                (o.heater + 0.5) as u8
            } else {
                GAP
            };
        }
        if self.trace[base + 3] != GAP {
            self.trace[base + 3] = if o.flow.is_finite() && o.scale_gap == 0 {
                (o.flow.clamp(0.0, 2.5) * 100.0 + 0.5) as u8
            } else {
                GAP
            };
        }
        self.pump_trace[bin] = if o.pump.is_finite() {
            o.pump as u8
        } else {
            GAP
        };
        if self.pressure_trace[bin] != GAP {
            self.pressure_trace[bin] = if o.pressure.is_finite() && o.pressure_gap == 0 {
                (o.pressure.clamp(0.0, 16.0) * 10.0 + 0.5) as u8
            } else {
                GAP
            };
        }
    }
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_graph_extend(frame: &mut Frame, span: u32) {
    frame.graph.extend(frame.span_ms, span);
    frame.span_ms = frame.span_ms.max(span);
}
