//! Retained display view and recent extraction windows. Only the display
//! task writes the model. Bindings receive a separate published snapshot.
use super::{field as f, graph::coffee_display_graph_extend};
use crate::{
    recorder::same_id,
    snapshots::{Live, Model, Observation, Request, Window},
};

pub(super) const STANDBY: u8 = 0;
pub(super) const READY: u8 = 1;
pub(super) const BREW: u8 = 2;
pub(super) const RESULT: u8 = 3;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) const RECIPES: u8 = 4;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) const HISTORY: u8 = 5;
pub(super) const PLAN: u8 = 6;
pub(super) const STATISTICS: u8 = 7;
pub(super) const SHOT_TIMER: u8 = 3;
pub(super) const LAST_SHOT_TIMER: u8 = 4;
const TAIL: u8 = 2;

#[inline(never)]
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_shot_observation(
    o: &mut Observation,
    request: &Request,
    shot: &Live,
) -> bool {
    let previous = &shot.completed;
    let requested = request.valid != 0;
    let live = !requested
        || (shot.phase != 0
            && same_id(&request.shot_id, &shot.shot_id)
            && shot.start_monotonic_us >= request.requested_us);
    let completed = previous.available != 0
        && (!requested
            || (same_id(&request.shot_id, &previous.shot_id)
                && request.requested_us <= previous.machine_end_us));
    let matches = live || completed;
    o.request_valid = request.valid;
    o.request_us = request.requested_us;
    o.admission_us = if requested { request.admission_us } else { 0 };
    o.phase = if live { shot.phase } else { 0 };
    o.shot_id = if requested {
        request.shot_id
    } else if shot.phase == 0 && completed {
        previous.shot_id
    } else {
        shot.shot_id
    };
    o.start_us = if o.phase != 0 {
        shot.start_monotonic_us
    } else {
        0
    };
    o.end_us = if live && shot.has_machine_end != 0 {
        shot.machine_end_us
    } else if completed {
        previous.machine_end_us
    } else {
        0
    };
    o.tail_end_us = if completed { previous.tail_end_us } else { 0 };
    o.cup_us = if matches { shot.cup_onset_us } else { 0 };
    o.cup_valid = u8::from(
        matches
            && shot.has_cup_onset != 0
            && shot.cup_onset_us >= shot.start_monotonic_us
            && shot.cup_onset_us <= o.now_us,
    );
    o.weight_valid = u8::from(
        matches
            && shot.has_last_weight_delta != 0
            && shot.scale_eligible != 0
            && shot.scale_quality_flags == 0
            && shot.last_weight_delta_cg >= 0,
    );
    o.weight = f64::from(shot.last_weight_delta_cg) / 100.0;
    let pre = if o.phase != 0 {
        Some(&shot.preinfusion)
    } else if completed {
        Some(&previous.preinfusion)
    } else {
        None
    };
    o.bloom_start_us = pre
        .filter(|p| p.has_bloom_start_us != 0)
        .map_or(0, |p| p.bloom_start_us);
    o.bloom_end_us = pre
        .filter(|p| p.has_bloom_end_us != 0)
        .map_or(0, |p| p.bloom_end_us);
    o.normal_start_us = pre
        .filter(|p| p.has_normal_brew_start_us != 0)
        .map_or(0, |p| p.normal_brew_start_us);
    matches
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_model_shot_review(m: &mut Model, shot: &Live) {
    let stats = if shot.phase != 0 && same_id(&m.shot_id, &shot.shot_id) {
        &shot.review
    } else if shot.completed.available != 0 && same_id(&m.shot_id, &shot.completed.shot_id) {
        &shot.completed.review
    } else {
        return;
    };
    let v = &mut m.frame.value;
    v[f::TEMPERATURE_MIN] = if stats.temperature_intervals != 0 {
        f64::from(stats.temperature_min_c)
    } else {
        f64::NAN
    };
    v[f::TEMPERATURE_MAX] = if stats.temperature_intervals != 0 {
        f64::from(stats.temperature_max_c)
    } else {
        f64::NAN
    };
    v[f::AVERAGE_HEAT] = if stats.heater_observations != 0 {
        stats.heat_sum / f64::from(stats.heater_observations)
    } else {
        f64::NAN
    };
}

fn elapsed(end: u64, start: u64) -> u32 {
    if start == 0 {
        0
    } else {
        (end.saturating_sub(start) / 1000) as u32
    }
}

fn seconds(end: u64, start: u64) -> f64 {
    f64::from(elapsed(end, start)) / 1000.0
}

fn valid_or(at: u64, fallback: u64) -> u64 {
    if at != 0 { at } else { fallback }
}

impl Model {
    fn windows(&mut self, o: &Observation, on: bool, active: bool) {
        let mut count = (self.window_count as usize).min(self.windows.len());
        let last = count.wrapping_sub(1);
        let last_start = self.windows.get(last).map(|w| w.start_us);
        // A stock timer can return to idle with no confirmed shot.
        if on
            && !active
            && self.frame.view == BREW
            && self.shot_id[0] == 0
            && o.timer != LAST_SHOT_TIMER
        {
            if last_start == Some(self.machine_start_us) {
                count = last;
            }
            self.frame.view = READY;
        }
        if on && active && o.start_us != 0 {
            if last_start != Some(o.start_us) {
                if count == self.windows.len() {
                    self.shift();
                    count -= 1;
                }
                if let Some(window) = self.windows.get_mut(count) {
                    *window = Window {
                        start_us: o.start_us,
                        end_us: 0,
                        complete: 0,
                    };
                    count += 1;
                }
            }
        } else if let Some(w) = self.windows.get_mut(count.wrapping_sub(1)) {
            if w.end_us == 0 {
                w.end_us = valid_or(o.tail_end_us, valid_or(o.end_us, o.now_us));
                w.complete = u8::from(on);
            }
        }
        while count != 0
            && self.windows[0].end_us != 0
            && o.now_us.saturating_sub(self.windows[0].end_us) > 60_000_000
        {
            self.shift();
            count -= 1;
        }
        self.window_count = count as u32;
    }

    fn shift(&mut self) {
        self.windows[0] = self.windows[1];
        self.windows[1] = self.windows[2];
        self.windows[2] = self.windows[3];
    }

    fn timing(&mut self, end: u64, tail: Option<u64>) {
        let pump = self.machine_start_us;
        let pre = self.preinfusion_enabled != 0;
        let brew = if pre { self.normal_start_us } else { pump };
        let v = &mut self.frame.value;
        v[f::PREHEAT_TIME] = seconds(valid_or(pump, end), self.plot_start_us);
        v[f::PREINFUSION_TIME] = if pump != 0 && pre {
            seconds(valid_or(brew, end), pump)
        } else {
            f64::NAN
        };
        v[f::BREWING_TIME] = if brew != 0 {
            seconds(end, brew)
        } else {
            f64::NAN
        };
        v[f::FINISHING_TIME] = tail
            .filter(|&t| t >= end)
            .map_or(f64::NAN, |t| seconds(t, end));
        v[f::TOTAL_TIME] = seconds(end, pump);
        v[f::COFFEE_TIME] = if self.cup_us != 0 {
            seconds(end, self.cup_us)
        } else {
            f64::NAN
        };
        v[f::AVERAGE_FLOW] = if self.weight_valid != 0 && v[f::COFFEE_TIME] > 0.0 {
            self.weight / v[f::COFFEE_TIME]
        } else {
            f64::NAN
        };
    }

    fn begin(&mut self, o: &Observation) {
        self.frame.graph.clear();
        self.plot_start_us = valid_or(o.request_us, valid_or(o.start_us, o.now_us));
        self.brew_mode_start_us = valid_or(o.admission_us, o.start_us);
        self.machine_start_us = o.start_us;
        self.normal_start_us = 0;
        self.preinfusion_enabled = u8::from(o.preinfusion_enabled != 0);
        self.weight_valid = 0;
        self.frame.span_ms = o.span(0);
        self.result_since_us = 0;
        self.frame.value[f::TEMPERATURE_MIN] = f64::NAN;
        self.frame.value[f::TEMPERATURE_MAX] = f64::NAN;
        self.frame.value[f::AVERAGE_HEAT] = f64::NAN;
        self.shot_id = o.shot_id;
    }

    fn brewing(&mut self, o: &Observation) {
        if self.frame.view != BREW
            || (o.shot_id[0] != 0 && self.shot_id[0] != 0 && !same_id(&o.shot_id, &self.shot_id))
        {
            self.begin(o);
        }
        self.machine_start_us = valid_or(o.start_us, self.machine_start_us);
        self.normal_start_us = valid_or(o.normal_start_us, self.normal_start_us);
        self.cup_us = if o.cup_valid != 0 { o.cup_us } else { 0 };
        let tail = o.phase == TAIL;
        if !tail {
            self.weight = o.weight;
            self.weight_valid = o.weight_valid;
        }
        if self.shot_id[0] == 0 {
            self.shot_id = o.shot_id;
        }
        let frame = &mut self.frame;
        frame.view = BREW;
        frame.observed_ms = elapsed(o.now_us, self.plot_start_us);
        coffee_display_graph_extend(frame, o.span(frame.observed_ms));
        frame.graph.record(o, frame.observed_ms, frame.span_ms);
        frame.bloom_start_ms = elapsed(o.bloom_start_us, self.plot_start_us);
        frame.bloom_end_ms = elapsed(
            valid_or(
                o.bloom_end_us,
                if o.bloom_start_us != 0 { o.now_us } else { 0 },
            ),
            self.plot_start_us,
        );
        frame.pump_start_ms = elapsed(self.machine_start_us, self.plot_start_us);
        let end = if tail {
            valid_or(o.end_us, o.now_us)
        } else {
            o.now_us
        };
        self.timing(end, tail.then_some(o.now_us));
        self.trace_revision = self.trace_revision.wrapping_add(1);
    }

    fn finish(&mut self, o: &Observation) {
        let end = valid_or(o.end_us, o.now_us);
        self.normal_start_us = valid_or(o.normal_start_us, self.normal_start_us);
        self.timing(end, (o.tail_end_us > end).then_some(o.tail_end_us));
        self.frame.observed_ms = elapsed(o.tail_end_us.max(end), self.plot_start_us);
        self.frame.view = if self.frame.value[f::TOTAL_TIME] >= 5.0 {
            RESULT
        } else {
            READY
        };
        self.result_since_us = o.now_us;
    }
}
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_model_observe(m: &mut Model, o: &Observation) {
    let fresh = o.sample_age_ms <= 5000;
    let on = fresh && o.timer != 0;
    let pending = o.request_valid != 0 && o.start_us == 0;
    let loading = pending && o.admission_us != 0;
    let active = loading || (!pending && (matches!(o.phase, 1 | TAIL) || o.timer == SHOT_TIMER));
    m.windows(o, on, active);
    if m.observed == 0 {
        m.observed = 1;
        m.off_since_us = if on { 0 } else { o.now_us };
    }
    if !on {
        if m.machine_on != 0 {
            m.off_since_us = o.now_us;
            m.off_duration_known = 1;
        }
        m.frame.view = STANDBY;
        m.result_since_us = 0;
    } else {
        if m.machine_on == 0 {
            m.cold = u8::from(
                m.off_duration_known == 0 || o.now_us.wrapping_sub(m.off_since_us) > 3_600_000_000,
            );
            m.on_since_us = o.now_us;
            m.frame.view = READY;
        }
        if active {
            m.brewing(o);
        } else if m.frame.view == BREW {
            m.finish(o);
        } else if m.frame.view == RESULT && o.now_us.wrapping_sub(m.result_since_us) >= 60_000_000 {
            m.frame.view = READY;
        }
    }
    m.machine_on = u8::from(on);
    m.frame.temperature_state =
        crate::temperature::state(on, o.temperature as f32, o.target as f32);
    m.ready = u8::from(m.frame.temperature_state == 2);
    m.last_observed_us = o.now_us;
    let v = &mut m.frame.value;
    v[f::MACHINE_ON] = f64::from(on);
    v[f::READY] = f64::from(m.ready);
    v[f::COLD] = f64::from(m.cold);
    v[f::TEMPERATURE] = if fresh { o.temperature } else { f64::NAN };
    v[f::TARGET] = o.target;
    v[f::HEATER] = o.heater;
    v[f::FLOW] = o.flow;
    v[f::PRESSURE] = o.pressure;
    v[f::PUMP] = o.pump;
    v[f::SHOT_LOADING] = f64::from(on && loading);
    v[f::BREW_MODE_ELAPSED] =
        if m.frame.view == BREW && m.brew_mode_start_us != 0 && o.now_us >= m.brew_mode_start_us {
            (o.now_us - m.brew_mode_start_us) as f64 / 1e6
        } else {
            f64::NAN
        };
}

#[inline(never)]
#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub extern "C" fn coffee_display_update(m: &mut Model, o: &Observation, shot: &Live) {
    coffee_display_model_observe(m, o);
    coffee_display_model_shot_review(m, shot);
}

#[cfg_attr(not(target_arch = "xtensa"), unsafe(no_mangle))]
pub(super) extern "C" fn coffee_display_temperature_three_digits(value: f64) -> bool {
    value.is_finite() && value >= 100.0
}

pub(super) const GRAPH_MASK: u8 = 31;

pub(super) fn initialize(model: &mut Model) {
    model.cold = 1;
    model.frame.graph_mask = GRAPH_MASK;
    model.frame.value.fill(f64::NAN);
    model.frame.graph.clear();
}
