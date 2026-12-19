//! Rolling minute display and editor. Time-based streams carry missing
//! intervals, while the editor supplies a newest-last second per sample.
use super::{
    axes::{Lane, Source, Trace},
    *,
};

#[repr(C)]
pub struct Readings<'a> {
    target: f64,
    now: u64,
    temperatures: *const f64,
    heaters: *const f64,
    timestamps: *const u64,
    windows: Option<&'a Model>,
    temperature_count: u16,
    heater_count: u16,
    temperature_axis: bool,
    heat_axis: bool,
}

fn time(age: u64) -> u32 {
    if age >= 60000000 {
        0
    } else {
        60000 - ((age + 500) / 1000) as u32
    }
}

#[derive(Clone, Copy)]
pub(super) struct Window<'a> {
    times: &'a [u64],
    first: usize,
    count: usize,
}

impl Window<'_> {
    pub(super) fn point(&self, values: &[f64], index: usize) -> Option<(u32, f64, bool)> {
        let i = self.first + index;
        if i >= self.count {
            return None;
        }
        let (age, gap) = if let Some(&last) = self.times.last() {
            let at = *self.times.get(i)?;
            (
                last.wrapping_sub(at),
                index > 0 && at.wrapping_sub(*self.times.get(i - 1)?) >= 2000000,
            )
        } else {
            ((self.count - 1 - i) as u64 * 1000000, false)
        };
        Some((time(age), values.get(i).copied().unwrap_or(f64::NAN), gap))
    }
}

impl Canvas<'_> {
    fn windows(&mut self, chart: &Chart, data: &Readings, edges: bool) {
        let now = data.now;
        let Some(model) = data.windows.filter(|_| now > 0) else {
            return;
        };
        let (y, h) = (chart.top, chart.height);
        for w in model.windows.iter().take(model.window_count as usize) {
            let end = if w.end_us != 0 {
                w.end_us.min(now)
            } else {
                now
            };
            if w.start_us > now || now - end > 60000000 {
                continue;
            }
            let x = chart.x(time(now - w.start_us));
            let x2 = chart.x(time(now - end));
            if edges {
                if now - w.start_us <= 60000000 {
                    self.line(x, y, x, y + h, WEIGHT);
                }
                if w.end_us != 0 && w.end_us <= now && w.complete != 0 {
                    self.line(x2, y, x2, y + h, WEIGHT);
                }
            } else if x2 > x {
                self.rect(x, y, x2 - x, h, STAGEALTERNATE);
            }
        }
    }

    pub(super) unsafe fn rolling(&mut self, data: &Readings) {
        let mut chart = Chart::new(self, Mode::Rolling, 60000, 60000);
        if data.heat_axis {
            chart.left = if data.temperature_axis { 55 } else { 22 };
            chart.width = i32::from(self.width) - chart.left - 55;
            chart.axis = chart.left + chart.width + 8;
        }
        // SAFETY: all borrowed inputs remain valid until the last trace.
        let lanes = unsafe { Self::thermal(data) };
        self.windows(&chart, data, false);
        if lanes.0.is_some() || lanes.1.is_some() {
            self.chart(&chart, lanes.0.as_ref(), lanes.1.as_ref(), None);
        }
        self.windows(&chart, data, true);
    }

    #[inline(never)]
    unsafe fn thermal<'a>(data: &'a Readings) -> (Option<Lane<'a>>, Option<Lane<'a>>) {
        let target = data.target;
        let n = usize::from(data.temperature_count.min(60));
        let m = usize::from(data.heater_count.min(60));
        let count = n.max(m);
        // SAFETY: the C bridge lends at most one minute of samples from
        // arrays that outlive this pass. Empty streams may be null.
        let (values, heaters, times) = unsafe {
            (
                if data.temperatures.is_null() {
                    &[][..]
                } else {
                    core::slice::from_raw_parts(data.temperatures, n)
                },
                if data.heaters.is_null() {
                    &[][..]
                } else {
                    core::slice::from_raw_parts(data.heaters, m)
                },
                if data.timestamps.is_null() {
                    &[][..]
                } else {
                    core::slice::from_raw_parts(data.timestamps, count)
                },
            )
        };
        let times = if times.last().copied().unwrap_or(0) != 0 {
            times
        } else {
            &[]
        };
        let first = times
            .iter()
            .take_while(|&&at| {
                times
                    .last()
                    .is_some_and(|last| last.wrapping_sub(at) > 60000000)
            })
            .count();
        let window = Window {
            times,
            first,
            count,
        };
        let heat = heaters.iter().skip(window.first).any(|x| x.is_finite());
        let request = Lane {
            low: 0,
            high: 100,
            unit: b"%",
            trace: Trace::Heat,
            series: Source::History(window, heaters),
            target: None,
        };
        let mut low = f64::INFINITY;
        let mut high = f64::NEG_INFINITY;
        for &value in values
            .iter()
            .skip(window.first)
            .chain(core::iter::once(&target))
        {
            if !value.is_finite() {
                continue;
            }
            if value < low {
                low = value;
            }
            if value > high {
                high = value;
            }
        }
        if !low.is_finite() || low < f64::from(i32::MIN / 4) || high > f64::from(i32::MAX / 4) {
            return (None, heat.then_some(request));
        }
        let pad = (high - low) / 10.;
        let pad = if pad > 2. { pad } else { 2. };
        let reading = Lane {
            low: floor(low - pad),
            high: ceil(high + pad),
            unit: b" C",
            trace: Trace::Reading,
            series: Source::History(window, values),
            target: target.is_finite().then_some(Source::Guide(target)),
        };
        (Some(reading), heat.then_some(request))
    }
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
impl<'a> Readings<'a> {
    #[inline(never)]
    pub(in crate::display) fn panel(
        out: &mut MaybeUninit<Self>,
        pass: &Pass<'a>,
        machine: &crate::snapshots::MachineSnapshot,
        temperatures: &mut [f64; 60],
        heaters: &mut [f64; 60],
        windows: bool,
    ) {
        let temperature = pass.frame.graph_mask & 1 != 0;
        let heat = pass.frame.graph_mask & 2 != 0;
        let count = usize::from(machine.graph_count).min(temperatures.len());
        for i in 0..count {
            let reading = machine.graph_tenths[i];
            let duty = machine.heater_graph_percent[i];
            temperatures[i] = if temperature && reading != i16::MIN {
                f64::from(reading) / 10.0
            } else {
                f64::NAN
            };
            heaters[i] = if heat && duty != i16::MIN {
                f64::from(duty)
            } else {
                f64::NAN
            };
        }
        out.write(Self {
            target: if temperature {
                pass.frame.value[f::DISPLAY_TARGET]
            } else {
                f64::NAN
            },
            now: machine.graph_head_us,
            temperatures: temperatures.as_ptr(),
            heaters: heaters.as_ptr(),
            timestamps: machine.graph_timestamps_us.as_ptr(),
            windows: windows.then_some(pass.model),
            temperature_count: count as u16,
            heater_count: count as u16,
            temperature_axis: temperature,
            heat_axis: heat,
        });
    }
}
