//! Derive a shot observation only from the detached snapshots. The selected
//! recipe may already have changed by the time the display gets a turn.
#![forbid(unsafe_code)]
use super::{
    field as f,
    model::{
        BREW, READY, RESULT, SHOT_TIMER, coffee_display_shot_observation, coffee_display_update,
    },
};
use crate::{
    brew::profile::PRESSURE,
    recorder::{
        constants::{LIVE_IDLE, LIVE_TAIL},
        same_id,
    },
    snapshots::{
        DisplayProjection as State, DisplayTransition as Turn, Observation, Recipe, copy_text,
    },
};

const STAGES: u8 = 1;

fn sample(s: &mut State, o: &mut Observation) -> bool {
    let (machine, input, model, pump, pressure, recipe) = (
        &s.machine,
        &s.input,
        &s.model,
        &s.pump,
        &s.pressure,
        &mut s.recipe,
    );
    let request = &input.native_request;
    let shot = &input.shot_live;
    let now = o.now_us;
    o.sample_age_ms = machine.sample_age_ms;
    o.timer = machine.timer_state;
    let stock = o.timer == SHOT_TIMER && request.valid == 0 && shot.phase == LIVE_IDLE;
    let matches = !stock && coffee_display_shot_observation(o, request, shot);
    if stock {
        // A stock timer has no recording. Neither the last completed shot
        // nor the edited selection supplies an identity, loading or goals.
        let elapsed = u64::from(machine.timer_seconds) * 1_000_000;
        o.start_us = if model.frame.view == BREW && model.machine_start_us != 0 {
            model.machine_start_us
        } else {
            now.saturating_sub(elapsed).max(1)
        };
        *recipe = Recipe::EMPTY;
        recipe.is_unspecified = 1;
        recipe.target_output_g = f32::NAN;
        copy_text(&mut recipe.name, b"Stock brew");
    }
    o.temperature = machine.temperature_c.into();
    o.target = f64::from(if machine.steam_mode != 0 {
        machine.steam_target_temperature_c
    } else if recipe.target_temperature_c.is_finite() && recipe.target_temperature_c > 0.0 {
        recipe.target_temperature_c
    } else {
        machine.target_temperature_c
    });
    o.heater = if machine.heater_samples != 0 {
        machine.heater_percent.into()
    } else {
        f64::NAN
    };
    let d = &input.pump_decision;
    o.inlet = if d.profile_active != 0 {
        d.profile_inlet_ml_s.into()
    } else {
        f64::NAN
    };
    o.pressure_commanded = u8::from(d.profile_active != 0 && u32::from(d.profile_pump) == PRESSURE);
    o.pressure_target = d.profile_target.into();
    let m = &input.pump_measurements;
    o.flow = if (o.request_valid == 0 || o.start_us != 0)
        && m.scale_valid != 0
        && m.scale_flow_valid != 0
        && m.scale_received_us != 0
        && now.wrapping_sub(m.scale_received_us) <= 2_000_000
    {
        f64::from(m.reported_flow_cg_s) / 100.0
    } else {
        f64::NAN
    };
    o.pressure = if pressure.sample_valid != 0 && pressure.sample_fresh != 0 {
        f64::from(pressure.filtered_pressure_millibar) / 1000.0
    } else {
        f64::NAN
    };
    o.pump = if o.phase == LIVE_TAIL {
        0.0
    } else if pump.shot_active != 0 && pump.desired_valid != 0 && same_id(&pump.shot_id, &o.shot_id)
    {
        pump.desired_percent.into()
    } else {
        f64::NAN
    };
    o.temperature_gap = u8::from(machine.sample_age_ms > 5000);
    o.scale_gap = u8::from(
        !o.flow.is_finite() || (s.scale_epoch != 0 && s.scale_epoch != m.scale_flow_epoch),
    );
    o.pressure_gap = u8::from(
        !o.pressure.is_finite()
            || (s.pressure_generation != 0 && s.pressure_generation != pressure.generation)
            || (s.pressure_quality_us != 0
                && s.pressure_quality_us != pressure.quality_received_us),
    );
    s.scale_epoch = m.scale_flow_epoch;
    s.pressure_generation = pressure.generation;
    s.pressure_quality_us = pressure.quality_received_us;
    let plot = if model.frame.view == BREW && same_id(&model.shot_id, &o.shot_id) {
        &model.recipe
    } else {
        &*recipe
    };
    o.recipe_time = plot.target_time_s.into();
    o.recipe_output = plot.target_output_g.into();
    o.recipe_temperature = plot.target_temperature_c.into();
    o.preinfusion_enabled = if o.request_valid != 0 {
        request.preinfusion_enabled
    } else {
        recipe.preinfusion_enabled
    };
    matches
}

// Request a single wall-clock sample only when a new shot starts.
#[inline(never)]
pub(super) fn observe(s: &mut State, turn: &mut Turn, now: u64) -> bool {
    let mut observation = Observation {
        now_us: now,
        ..Observation::EMPTY
    };
    turn.live_matches = u8::from(sample(s, &mut observation));
    turn.bloom = u8::from(observation.bloom_start_us != 0 && observation.bloom_end_us == 0);
    let model = &mut s.model;
    let before = &model.frame;
    let (view, plot, on, temp) = (
        before.view,
        model.plot_start_us,
        model.machine_on,
        before.temperature_state,
    );
    let radio_changed = before.value[f::BLUETOOTH] != f64::from(s.scale.connected)
        || before.value[f::BLUETOOTH_ENABLED] != f64::from(s.scale.selected);
    coffee_display_update(model, &observation, &s.input.shot_live);
    let live = &mut model.frame;
    if live.view == RESULT
        && s.context.dismissed_result_start_us != 0
        && s.context.dismissed_result_start_us == model.machine_start_us
    {
        live.view = READY;
    }
    turn.wake = u8::from(
        view != live.view
            || on != model.machine_on
            || temp != live.temperature_state
            || radio_changed,
    );
    let showing = matches!(live.view, BREW | RESULT);
    live.stage_entries = if showing && turn.stage_start_us == model.machine_start_us {
        turn.entries
    } else {
        0
    };
    let new_shot = live.view == BREW && (view != BREW || plot != model.plot_start_us);
    if !showing || new_shot {
        model.recipe = s.recipe;
        let recipe = &model.recipe;
        copy_text(&mut live.recipe_name, &recipe.name);
        live.value[f::DOSE] = recipe.coffee_weight_g.into();
        live.value[f::OUTPUT] = recipe.target_output_g.into();
        live.value[f::DURATION] = recipe.target_time_s.into();
        live.value[f::RECIPE_TEMPERATURE] = recipe.target_temperature_c.into();
    }
    if new_shot {
        live.review_stop[0] = 0;
    }
    live.graph_mask = s.context.graph_mask;
    live.stage_count = 0;
    if showing && model.recipe.profile_kind == STAGES {
        live.stage_count = model.recipe.stage_count;
        let seconds = live.value[f::TOTAL_TIME];
        live.stage_end_ms = if seconds.is_finite() {
            (seconds * 1000.0) as u32
        } else {
            live.observed_ms.saturating_sub(live.pump_start_ms)
        };
    }
    new_shot
}

// Both platform samples and the UI wake run outside the publication lock.
pub(super) fn refresh(
    s: &mut State,
    turn: &mut Turn,
    now: u64,
    wall: impl FnOnce() -> i64,
    wifi: impl FnOnce() -> bool,
) {
    if observe(s, turn, now) {
        super::calendar::coffee_display_utc(wall(), &mut s.model.frame.timestamp);
    }
    super::projection::project(s, turn, now, wifi());
    super::projection_adapter::publish(&s.model);
    if turn.wake != 0 {
        crate::wake_adapter::ui();
    }
}
