//! Present the detached model. A navigation page may replace fields on
//! the screen without overwriting the executing recipe or its time windows.
#![forbid(unsafe_code)]
use super::{
    canvas::palette as color,
    field as f, goal,
    model::{BREW, HISTORY, PLAN, READY, RECIPES, RESULT, SHOT_TIMER, STANDBY, STATISTICS},
    projection_adapter::{Page, page},
};
use crate::{
    recorder::{constants::INTERRUPTED, same_id},
    snapshots::{DisplayProjection as State, DisplayTransition as Turn, Frame, Model, copy_text},
};

impl State {
    pub(super) fn remember(&mut self) {
        self.previous_frame = self.frame;
        self.graph_sequence = self.machine.graph_sequence;
    }

    // A missing reading is represented by NaN. Compare its representation
    // so a stable missing sensor does not force a redraw on every cycle.
    pub(super) fn unchanged(&self) -> bool {
        use super::projection_adapter::{Output, output};
        let (a, b) = (&self.frame, &self.previous_frame);
        self.graph_sequence == self.machine.graph_sequence
            && a.view == b.view
            && a.value
                .iter()
                .zip(&b.value)
                .all(|(x, y)| x.to_bits() == y.to_bits())
            && a.recipe_name == b.recipe_name
            && a.timestamp == b.timestamp
            && a.review_stop == b.review_stop
            && a.graph == b.graph
            && a.span_ms == b.span_ms
            && a.observed_ms == b.observed_ms
            && a.bloom_start_ms == b.bloom_start_ms
            && a.bloom_end_ms == b.bloom_end_ms
            && a.pump_start_ms == b.pump_start_ms
            && a.dismissed_result_start_us == b.dismissed_result_start_us
            && a.graph_mask == b.graph_mask
            && a.temperature_state == b.temperature_state
            && a.stage_entries == b.stage_entries
            && a.stage_count == b.stage_count
            && a.inspected_stage_plus_one == b.inspected_stage_plus_one
            && a.stage_end_ms == b.stage_end_ms
            && a.stage_start_ms == b.stage_start_ms
            && match (output(a), output(b)) {
                (Output::Brew(x), Output::Brew(y)) => {
                    x.target_ms == y.target_ms
                        && x.exit_ms == y.exit_ms
                        && x.value.to_bits() == y.value.to_bits()
                        && x.projected_c.to_bits() == y.projected_c.to_bits()
                }
                (Output::Plan(x), Output::Plan(y)) => x == y,
                (Output::Statistics(x), Output::Statistics(y)) => x == y,
                (Output::Other, Output::Other) => true,
                _ => false,
            }
    }
}

const CLEANING_TIMER: u8 = 5;
const PUMP_READY: u8 = 2;
const PUMP_ERROR: u8 = 3;
const CALIBRATED: u8 = 6;
const TRACKING: u8 = 5;
const PRESSURE_FAULT: u8 = 4;

fn flag(value: bool) -> f64 {
    f64::from(u8::from(value))
}
fn reading(value: impl Into<f64>, valid: bool) -> f64 {
    if valid { value.into() } else { f64::NAN }
}
use super::model::coffee_display_temperature_three_digits as three_digits;

fn history(frame: &mut Frame, c: &Frame) {
    frame.review_stop = c.review_stop;
    frame.stage_count = c.stage_count;
    frame.inspected_stage_plus_one = c.inspected_stage_plus_one;
    frame.stage_entries = c.stage_entries;
    frame.stage_end_ms = c.stage_end_ms;
    frame.stage_start_ms = c.stage_start_ms;
    frame.graph = c.graph;
    frame.span_ms = c.span_ms;
    frame.observed_ms = c.observed_ms;
    frame.bloom_start_ms = c.bloom_start_ms;
    frame.bloom_end_ms = c.bloom_end_ms;
    frame.pump_start_ms = c.pump_start_ms;
}

fn navigation(s: &mut State) {
    let c = &s.context;
    let m = &s.model;
    let frame = &mut s.frame;
    *frame = m.frame;
    let machine = &s.machine;
    let on = m.machine_on != 0;
    let steam = machine.steam_mode_known != 0 && machine.steam_mode != 0;
    let cleaning = machine.timer_state == CLEANING_TIMER;
    let idle = ((frame.view == STANDBY && !on) || (frame.view == READY && on && m.ready != 0))
        && machine.timer_state != SHOT_TIMER
        && !cleaning
        && s.brew.brew_path_flushing == 0
        && !steam;
    match page(c) {
        Page::Labels(labels)
            if frame.view == BREW
                && frame.stage_entries != 0
                && m.recipe.revision == labels.revision
                && same_id(&m.recipe.id, &labels.recipe_id) =>
        {
            if let Some(name) = labels.names.get(usize::from(frame.stage_entries - 1)) {
                copy_text(&mut frame.review_stop, name);
            }
        }
        Page::Plan(plan) if on && frame.view == READY && !cleaning && !steam => {
            frame.view = PLAN;
            copy_text(&mut frame.recipe_name, &c.recipe_name);
            frame.page.plan = *plan;
            frame.value[f::DOSE..=f::RECIPE_TEMPERATURE]
                .copy_from_slice(&c.value[f::DOSE..=f::RECIPE_TEMPERATURE]);
        }
        Page::Statistics(stats) if idle => {
            if c.view == STATISTICS || (frame.view == STANDBY && stats.loaded != 0) {
                frame.page.statistics = *stats;
                if c.view == STATISTICS {
                    frame.view = STATISTICS;
                }
            }
        }
        _ if on && frame.view != BREW && matches!(c.view, RECIPES | HISTORY) => {
            frame.view = c.view;
            copy_text(&mut frame.recipe_name, &c.recipe_name);
            copy_text(&mut frame.timestamp, &c.timestamp);
            frame.value[f::DOSE..=f::COUNT].copy_from_slice(&c.value[f::DOSE..=f::COUNT]);
            if c.view == HISTORY {
                history(frame, c);
            }
        }
        _ => {}
    }
    if on && s.brew.brew_path_flushing != 0 {
        frame.view = READY;
    }
}

fn result(s: &mut State, turn: &Turn) {
    let m = &mut s.model;
    let c = &s.context;
    let frame = &mut s.frame;
    if c.view == RESULT && c.inspected_stage_plus_one != 0 {
        frame.inspected_stage_plus_one = c.inspected_stage_plus_one;
        copy_text(&mut frame.timestamp, &c.timestamp);
    }
    let completed = &s.input.shot_live.completed;
    if completed.available != 0 && same_id(&completed.shot_id, &m.shot_id) {
        if completed.has_final_yield != 0 {
            frame.value[f::YIELD_G] = f64::from(completed.final_yield_cg) / 100.0;
        }
        let reason: &[u8] = if completed.terminal_status == INTERRUPTED {
            b"Interrupted"
        } else if turn.stop_reason[0] == 0 {
            b"Stop unknown"
        } else {
            &turn.stop_reason
        };
        let partial = completed.has_final_yield == 0 && frame.value[f::YIELD_G].is_finite();
        let prefix: &[u8] = if partial { b"Partial / " } else { b"" };
        frame.review_stop.fill(0);
        let capacity = frame.review_stop.len() - 1;
        for (byte, &source) in frame
            .review_stop
            .iter_mut()
            .take(capacity)
            .zip(prefix.iter().chain(reason))
        {
            if source == 0 {
                break;
            }
            *byte = if source == b'_' { b' ' } else { source };
        }
    }
    m.frame.review_stop = frame.review_stop;
}

fn status(s: &mut State, now: u64, wifi: bool, staged: bool) {
    let (machine, brew, pump, pressure, scale) =
        (&s.machine, &s.brew, &s.pump, &s.pressure, &s.scale);
    let frame = &mut s.frame;
    let v = &mut frame.value;
    let review = v[f::REVIEW_PAGE] != 0.0;
    let recent = |at: u64| flag(at != 0 && now.wrapping_sub(at) <= 1_000_000);
    v[f::WIFI] = flag(wifi);
    v[f::BLUETOOTH] = scale.connected.into();
    v[f::BLUETOOTH_ENABLED] = scale.selected.into();
    v[f::LCC] = recent(s.input.input.last_lcc_rx_us);
    v[f::GICAR] = recent(s.input.input.last_gicar_rx_us);
    v[f::PUMP_READY] = flag(pump.readiness == PUMP_READY);
    v[f::PUMP_FAULT] = flag(pump.readiness == PUMP_ERROR);
    let fresh = pressure.sample_valid != 0 && pressure.sample_fresh != 0;
    v[f::PRESSURE_READY] = flag(fresh);
    v[f::PRESSURE_FAULT] = flag(!fresh && pressure.bus_available != 0);
    v[f::OVERRIDE] = brew.brew_override_enabled.into();
    v[f::CLEANING_COUNT] = machine.cleaning_flush_count.into();
    v[f::CLEANING_UNCERTAIN] = machine.cleaning_flush_count_uncertain.into();
    v[f::STEAM_OVERRIDE] = brew.steam_override_enabled.into();
    v[f::STEAM_ACTIVE] = flag(brew.control_mode == 2);
    v[f::STEAM_TARGET] = machine.steam_target_temperature_c.into();
    v[f::READING_FLOW] = if review {
        v[f::AVERAGE_FLOW]
    } else {
        v[f::FLOW]
    };
    v[f::READING_HEAT] = if review {
        v[f::AVERAGE_HEAT]
    } else {
        v[f::HEATER]
    };
    v[f::FLOW_READING_VALID] = flag(v[f::READING_FLOW].is_finite());
    v[f::AVERAGE_FLOW_READING_VALID] = flag(v[f::AVERAGE_FLOW].is_finite());
    v[f::PUMP_READING_VALID] = flag(v[f::PUMP].is_finite());
    v[f::SENSOR_TEMPERATURE] = reading(machine.sensor_temperature_c, machine.sample_age_ms <= 500);
    v[f::SENSOR_FRESH] = flag(machine.sample_age_ms <= 500);
    v[f::BREW_REFERENCE] = machine.target_temperature_c.into();
    v[f::BOILER_TARGET] = f64::from(if machine.steam_mode != 0 {
        machine.steam_target_temperature_c
    } else {
        machine.target_temperature_c + machine.display_offset_c
    });
    v[f::ESTIMATED_FLOW] = f64::from(if staged {
        s.input.pump_decision.profile_inlet_ml_s
    } else {
        brew.estimated_flow_ml_s
    });
    v[f::UPTIME] = now as f64 / 1e6;
    v[f::PID] = brew.steam_pid_demand.into();
    v[f::FLOW_CONTROL] = f64::from(if frame.view == BREW {
        pump.flow_shot_enabled
    } else {
        pump.flow_enabled
    });
    v[f::FLOW_ACTIVE] = pump.flow_shot_enabled.into();
    v[f::FLOW_LIMITED] = pump.flow_pressure_limited.into();
    v[f::FLOW_FAULT] = flag(
        pump.link.interface_error[0] != 0
            || pump.set_ack_uncertain != 0
            || pump.link.interface_connected == 0,
    );
    v[f::FLOW_STATE] = pump.flow_state.into();
    v[f::FLOW_REASON] = pump.flow_reason.into();
    let synced = pump.startup_calibration_valid != 0
        && pump.startup_calibration_state == CALIBRATED
        && pump.startup_calibration_frequency_valid != 0
        && pump.startup_calibration_get_valid != 0
        && pump.startup_calibration_get_percent == 0;
    v[f::PUMP_COLOR] = f64::from(if pump.link.interface_connected == 0 {
        color::ERROR
    } else if synced && pump.link.interface_error[0] == 0 && pump.startup_calibration_error[0] == 0
    {
        color::PUMP
    } else {
        color::AMBER
    });
    v[f::BLUETOOTH_COLOR] = f64::from(if scale.connected != 0 {
        color::WEIGHT
    } else if scale.selected != 0 {
        color::AMBER
    } else {
        color::LINE
    });
    v[f::PRESSURE_COLOR] = f64::from(if pressure.state == PRESSURE_FAULT {
        if pressure.quality_flags & 1 != 0 {
            color::ERROR
        } else {
            color::AMBER
        }
    } else if fresh {
        color::BLUE
    } else {
        color::LINE
    });
    v[f::FLOW_COLOR] = f64::from(if v[f::FLOW_CONTROL] == 0.0 {
        color::MUTED
    } else if pump.flow_state == TRACKING {
        color::ACCENT
    } else {
        color::AMBER
    });
    v[f::STEAM_COLOR] = f64::from(if brew.steam_override_enabled == 0 {
        color::MUTED
    } else if brew.control_mode == 2 {
        color::ACCENT
    } else {
        color::AMBER
    });
}

fn pages(s: &mut State, now: u64) {
    let (frame, c, machine) = (&mut s.frame, &s.context, &s.machine);
    let v = &mut frame.value;
    let standby = frame.view == STANDBY;
    let brewing = frame.view == BREW;
    let recipes = frame.view == RECIPES;
    let cleaning = machine.timer_state == CLEANING_TIMER;
    let flushing = s.model.machine_on != 0 && s.brew.brew_path_flushing != 0;
    let steam = machine.steam_mode_known != 0
        && machine.steam_mode != 0
        && machine.timer_state != SHOT_TIMER
        && !cleaning
        && !standby;
    let review = !steam && matches!(frame.view, RESULT | HISTORY);
    let ready = !steam && (frame.view == READY || recipes);
    v[f::STANDBY] = flag(standby);
    v[f::BREW] = flag(brewing);
    v[f::RESULT] = flag(frame.view == RESULT);
    v[f::REVIEW_DETAILS] = flag(c.view == frame.view && c.value[f::REVIEW_DETAILS] == 1.0);
    v[f::HISTORY] = flag(frame.view == HISTORY);
    v[f::RECIPES] = flag(recipes);
    v[f::CLEANING] = flag(cleaning);
    v[f::FLUSHING] = flag(flushing);
    if flushing {
        v[f::READY] = 0.0;
    }
    v[f::STEAM] = flag(steam);
    v[f::REVIEW_PAGE] = flag(review);
    v[f::TEMPERATURE_THREE_DIGITS] = flag(three_digits(v[f::TEMPERATURE]));
    v[f::READY_PAGE] = flag(ready);
    v[f::SHOT_PAGE] = flag(!steam && (brewing || review));
    v[f::COMMON_PAGE] = flag(ready || brewing || steam || review);
    v[f::MODE_ELAPSED] = if steam {
        now.wrapping_sub(machine.steam_mode_on_us) as f64 / 1e6
    } else {
        reading(v[f::BREW_MODE_ELAPSED], brewing)
    };
    v[f::DISPLAY_ELAPSED] = if review || (brewing && s.model.machine_start_us != 0) {
        v[f::TOTAL_TIME]
    } else {
        v[f::MODE_ELAPSED]
    };
    v[f::MIN_THREE_DIGITS] = flag(three_digits(v[f::TEMPERATURE_MIN]));
    v[f::MAX_THREE_DIGITS] = flag(three_digits(v[f::TEMPERATURE_MAX]));
    v[f::COMMON_TEMPERATURE_ACCENT] = flag(v[f::READY] != 0.0 || brewing || steam);
    v[f::DISPLAY_TARGET] = if steam {
        machine.steam_target_temperature_c.into()
    } else if review {
        v[f::RECIPE_TEMPERATURE]
    } else {
        v[f::TARGET]
    };
    v[f::NAVIGATION] = flag(recipes && !steam && !cleaning);
}

fn shot(s: &mut State, turn: &Turn) -> bool {
    let (frame, m, c, d) = (&mut s.frame, &s.model, &s.context, &s.input.pump_decision);
    let v = &mut frame.value;
    let staged = frame.view == BREW && v[f::SHOT_LOADING] == 0.0 && d.profile_active != 0;
    v[f::STAGED] = flag(staged);
    v[f::STAGE_FRACTION] = reading(d.profile_fraction, staged);
    v[f::YIELD_G] = if frame.view == HISTORY {
        c.value[f::YIELD_G]
    } else {
        reading(m.weight, m.weight_valid != 0)
    };
    v[f::PROFILE_STAGE] = reading(d.profile_stage, staged);
    v[f::PROFILE_PUMP] = reading(d.profile_pump, staged);
    v[f::PROFILE_TARGET] = reading(d.profile_target, staged);
    v[f::PROFILE_GOAL_G] = reading(d.profile_goal_g, staged);
    v[f::PROFILE_WATER] = reading(d.profile_water_ml, staged);
    let pre = &s.input.shot_live.preinfusion;
    v[f::PREINFUSION_FAULT] = if frame.view == HISTORY {
        c.value[f::PREINFUSION_FAULT]
    } else if turn.live_matches == 0 {
        0.0
    } else if pre.stop_request_failed != 0 {
        3.0
    } else {
        pre.failure_reason.into()
    };
    v[f::BLOOM] = turn.bloom.into();
    v[f::PREINFUSION] = m.recipe.preinfusion_enabled.into();
    if frame.view == BREW {
        let entries = m.frame.stage_entries;
        let pinned = staged
            && entries != 0
            && s.stage_shot_us == m.machine_start_us
            && s.stage_number == entries
            && d.profile_stage == entries - 1;
        goal::brew(
            frame,
            &m.recipe,
            &s.input.native_request,
            &s.brew.loading,
            pinned.then_some(&s.stage),
            s.counted,
        );
    } else if frame.view == RESULT {
        result(s, turn);
    }
    staged
}

pub(super) fn project(s: &mut State, turn: &Turn, now: u64, wifi: bool) {
    navigation(s);
    pages(s, now);
    let staged = shot(s, turn);
    status(s, now, wifi, staged);
    let live = &mut s.model.frame.value;
    let shown = &s.frame.value;
    live[1..f::DOSE].copy_from_slice(&shown[1..f::DOSE]);
    live[f::RECIPE_TEMPERATURE + 1..f::TOTAL_TIME]
        .copy_from_slice(&shown[f::RECIPE_TEMPERATURE + 1..f::TOTAL_TIME]);
    live[f::COUNT + 1..].copy_from_slice(&shown[f::COUNT + 1..]);
}

// The UI writes navigation and reads the last completed sensor model.
// A refresh holds the data-plane lock only for the two detached copies.
pub(super) struct Publication {
    context: Frame,
    model: Model,
    available: bool,
    configured: bool,
}
impl Publication {
    pub(super) const EMPTY: Self = Self {
        context: Frame::EMPTY,
        model: Model::EMPTY,
        available: false,
        configured: false,
    };
    pub(super) fn set_context(&mut self, context: &Frame) {
        self.context = *context;
        self.configured = true;
    }
    pub(super) fn context(&self, out: &mut Frame) {
        *out = self.context;
        if !self.configured {
            out.graph_mask = super::model::GRAPH_MASK;
        }
    }
    pub(super) fn publish(&mut self, model: &Model) {
        self.model = *model;
        self.available = true;
    }
    pub(super) fn read(&self) -> Option<&Model> {
        self.available.then_some(&self.model)
    }
}
