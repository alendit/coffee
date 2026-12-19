/* Included by the single native display owner, after its drawing helpers. */
#include "display_stage_targets.hpp"

struct DisplayRenderState {
    coffee_display_model_t model;
    coffee_display_frame_t frame, previous_frame, context;
    coffee_machine_snapshot_t machine;
    coffee_brew_runtime_snapshot_t input;
    coffee_brew_status_t brew;
    coffee_pump_strength_status_t pump;
    coffee_pressure_status_t pressure;
    coffee_ble_output_stop_snapshot_t scale;
    coffee_shot_recipe_t recipe;
    coffee_profile_stage_t stage;
    uint64_t stage_shot_us;
    uint16_t counted;
    uint8_t stage_number;
    coffee_display_layout_t layout;
    DisplayCoefficient coefficient;
    double temperatures[COFFEE_GRAPH_POINTS], heaters[COFFEE_GRAPH_POINTS];
    uint64_t graph_sequence;
    uint32_t pressure_generation, scale_epoch;
    uint64_t pressure_quality_us;
    wifi_ap_record_t network;
};

__attribute__((noinline))
void display_refresh_model(DisplayRenderState &state) {
    auto &model = state.model;
    auto &frame = state.frame;
    auto &machine = state.machine;
    auto &input = state.input;
    auto &brew = state.brew;
    auto &pump = state.pump;
    auto &pressure = state.pressure;
    auto &scale = state.scale;
    auto &recipe = state.recipe;
    auto &context = state.context;
    uint64_t stage_shot_start;
    uint8_t stage_entries;
    char stop_reason[COFFEE_SHOT_STOP_REASON_BYTES] = {};
    coffee_data_plane_snapshot(&machine);
    coffee_data_plane_brew_runtime_snapshot(&input);
    coffee_brew_runtime_status(&brew);
    coffee_data_plane_pump_strength_status(&pump);
    coffee_data_plane_pressure_status(&pressure);
    coffee_ble_output_stop_snapshot(&scale);
    portENTER_CRITICAL(&s_lock);
    recipe = s_recipes.status().recording_pending ? s_recipes.requested().recipe :
        input.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ? s_recipes.live().recipe : s_recipes.selected().recipe;
    context = s_display_context;
    const auto &progress = s_recipes.status().progress;
    if (model.machine_start_us && model.machine_start_us == progress.stopped_shot_us)
        memcpy(stop_reason, progress.stop_reason, sizeof(stop_reason));
    stage_shot_start = progress.shot_start_us;
    stage_entries = progress.entries;
    if (stage_entries)
        memcpy(model.frame.stage_start_ms, progress.stage_start_ms, stage_entries * sizeof(uint32_t));
    // The executing program is immutable. Copy one stage per transition,
    // never the editable selection or a full program on the display stack.
    if (stage_shot_start && stage_entries &&
        (state.stage_shot_us != stage_shot_start || state.stage_number != stage_entries) &&
        (s_recipes.status().recording_pending ?
            s_recipes.status().request.execution_start_us == stage_shot_start :
            s_status.shot_live.start_monotonic_us == stage_shot_start)) {
        const auto &program = s_recipes.status().recording_pending ?
            s_recipes.requested().program : s_recipes.live().program;
        if (program.version && stage_entries <= program.stage_count) {
            state.stage = program.stages[stage_entries - 1];
            state.counted = program.count_time_from[stage_entries - 1];
            state.stage_shot_us = stage_shot_start;
            state.stage_number = stage_entries;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    const auto &shot = input.shot_live;
    const uint64_t now = now_us();
    coffee_display_observation_t observation = {};
    observation.now_us = now;
    observation.sample_age_ms = machine.sample_age_ms;
    observation.timer = machine.timer_state;
    const bool stock_timer = machine.timer_state == COFFEE_MACHINE_TIMER_SHOT &&
        !input.native_request.valid && shot.phase == COFFEE_SHOT_LIVE_IDLE;
    const bool live_matches = !stock_timer &&
        coffee_display_shot_observation(&observation, &input.native_request, &shot);
    if (stock_timer) {
        // The stock timer has no recording. The last completed shot and
        // the selected recipe do not supply its identity, loading or goals.
        const uint64_t elapsed = (uint64_t)machine.timer_seconds * 1000000;
        observation.start_us = model.frame.view == COFFEE_DISPLAY_BREW && model.machine_start_us ?
            model.machine_start_us : now > elapsed ? now - elapsed : 1;
        recipe = {};
        recipe.is_unspecified = 1;
        recipe.target_output_g = NAN;
        coffee_text_copy(recipe.name, sizeof(recipe.name), "Stock brew");
    }
    observation.temperature = machine.temperature_c;
    observation.target = machine.steam_mode ? machine.steam_target_temperature_c :
        isfinite(recipe.target_temperature_c) && recipe.target_temperature_c > 0 ?
            recipe.target_temperature_c : machine.target_temperature_c;
    observation.heater = machine.heater_samples ? machine.heater_percent : NAN;
    observation.inlet = input.pump_decision.profile_active ? input.pump_decision.profile_inlet_ml_s : NAN;
    observation.pressure_commanded = input.pump_decision.profile_active &&
        input.pump_decision.profile_pump == COFFEE_PROFILE_PUMP_PRESSURE;
    observation.pressure_target = input.pump_decision.profile_target;
    const auto &measure = input.pump_measurements;
    observation.flow = !(observation.request_valid && !observation.start_us) &&
        measure.scale_valid && measure.scale_flow_valid &&
        measure.scale_received_us && now - measure.scale_received_us <= 2000000 ?
        measure.reported_flow_cg_s / 100.0 : NAN;
    observation.pressure = pressure.sample_valid && pressure.sample_fresh ?
        pressure.filtered_pressure_millibar / 1000.0 : NAN;
    observation.pump = observation.phase == COFFEE_SHOT_LIVE_TAIL ? 0.0 :
        pump.shot_active && pump.desired_valid &&
        strcmp(pump.shot_id, observation.shot_id) == 0 ? pump.desired_percent : NAN;
    observation.temperature_gap = machine.sample_age_ms > 5000;
    observation.scale_gap = !isfinite(observation.flow) ||
        (state.scale_epoch && state.scale_epoch != measure.scale_flow_epoch);
    observation.pressure_gap = !isfinite(observation.pressure) ||
        (state.pressure_generation && state.pressure_generation != pressure.generation) ||
        (state.pressure_quality_us && state.pressure_quality_us != pressure.quality_received_us);
    state.scale_epoch = measure.scale_flow_epoch;
    state.pressure_generation = pressure.generation;
    state.pressure_quality_us = pressure.quality_received_us;
    const auto &plot_recipe = model.frame.view == COFFEE_DISPLAY_BREW &&
        !strcmp(model.shot_id, observation.shot_id) ? model.recipe : recipe;
    observation.recipe_time = plot_recipe.target_time_s;
    observation.recipe_output = plot_recipe.target_output_g;
    observation.recipe_temperature = plot_recipe.target_temperature_c;
    observation.preinfusion_enabled = observation.request_valid ?
        input.native_request.preinfusion_enabled : recipe.preinfusion_enabled;
    const uint8_t previous_view = model.frame.view;
    const uint64_t previous_plot_start = model.plot_start_us;
    const bool previous_on = model.machine_on;
    const uint8_t previous_temperature_state = model.frame.temperature_state;
    const double previous_bluetooth = model.frame.value[COFFEE_DISPLAY_FIELD_bluetooth];
    const double previous_bluetooth_enabled = model.frame.value[COFFEE_DISPLAY_FIELD_bluetooth_enabled];
    coffee_display_update(&model, &observation, &shot);
    if (model.frame.view == COFFEE_DISPLAY_RESULT && context.dismissed_result_start_us &&
        context.dismissed_result_start_us == model.machine_start_us)
        model.frame.view = COFFEE_DISPLAY_READY;
    auto &live = model.frame;
    live.stage_entries = 0;
    live.stage_count = 0;
    if (live.view == COFFEE_DISPLAY_BREW || live.view == COFFEE_DISPLAY_RESULT) {
        if (stage_shot_start == model.machine_start_us) live.stage_entries = stage_entries;
    }
    const bool new_shot = live.view == COFFEE_DISPLAY_BREW &&
        (previous_view != COFFEE_DISPLAY_BREW || previous_plot_start != model.plot_start_us);
    if ((live.view != COFFEE_DISPLAY_BREW && live.view != COFFEE_DISPLAY_RESULT) || new_shot) {
        model.recipe = recipe;
        coffee_text_copy(live.recipe_name, sizeof(live.recipe_name), recipe.name);
        live.value[COFFEE_DISPLAY_FIELD_dose] = recipe.coffee_weight_g;
        live.value[COFFEE_DISPLAY_FIELD_output] = recipe.target_output_g;
        live.value[COFFEE_DISPLAY_FIELD_duration] = recipe.target_time_s;
        live.value[COFFEE_DISPLAY_FIELD_recipe_temperature] = recipe.target_temperature_c;
    }
    if (new_shot) {
        live.review_stop[0] = 0;
        static_assert(sizeof(live.timestamp) == 24, "display UTC buffer");
        coffee_display_timing::coffee_display_utc(time(nullptr), live.timestamp);
    }
    live.graph_mask = context.graph_mask;
    if (model.recipe.profile_kind == COFFEE_RECIPE_STAGES &&
        (live.view == COFFEE_DISPLAY_BREW || live.view == COFFEE_DISPLAY_RESULT)) {
        live.stage_count = model.recipe.stage_count;
        const double seconds = live.value[COFFEE_DISPLAY_FIELD_total_time];
        live.stage_end_ms = isfinite(seconds) ?
            seconds * 1000 : live.observed_ms > live.pump_start_ms ?
            live.observed_ms - live.pump_start_ms : 0;
    }
    frame = live;
    if (frame.view == COFFEE_DISPLAY_BREW && frame.stage_entries &&
        context.view == COFFEE_DISPLAY_BREW && model.recipe.revision == context.stage_labels.revision &&
        strcmp(model.recipe.id, context.stage_labels.recipe_id) == 0)
        coffee_text_copy(frame.review_stop, sizeof(frame.review_stop),
            context.stage_labels.names[frame.stage_entries - 1]);
    const bool statistics_idle =
        ((live.view == COFFEE_DISPLAY_STANDBY && !model.machine_on) ||
         (live.view == COFFEE_DISPLAY_READY && model.machine_on && model.ready)) &&
        machine.timer_state != COFFEE_MACHINE_TIMER_SHOT &&
        machine.timer_state != COFFEE_MACHINE_TIMER_CLEANING &&
        !brew.brew_path_flushing &&
        !(machine.steam_mode_known && machine.steam_mode);
    if (model.machine_on && live.view == COFFEE_DISPLAY_READY &&
        context.view == COFFEE_DISPLAY_PLAN &&
        machine.timer_state != COFFEE_MACHINE_TIMER_CLEANING &&
        !(machine.steam_mode_known && machine.steam_mode)) {
        frame.view = COFFEE_DISPLAY_PLAN;
        coffee_text_copy(frame.recipe_name, sizeof(frame.recipe_name), context.recipe_name);
        frame.plan = context.plan;
        for (unsigned field = COFFEE_DISPLAY_FIELD_dose;
             field <= COFFEE_DISPLAY_FIELD_recipe_temperature; ++field)
            frame.value[field] = context.value[field];
    } else if (model.machine_on && live.view != COFFEE_DISPLAY_BREW &&
               (context.view == COFFEE_DISPLAY_RECIPES || context.view == COFFEE_DISPLAY_HISTORY)) {
        frame.view = context.view;
        coffee_text_copy(frame.recipe_name, sizeof(frame.recipe_name), context.recipe_name);
        coffee_text_copy(frame.timestamp, sizeof(frame.timestamp), context.timestamp);
        for (unsigned field = COFFEE_DISPLAY_FIELD_dose; field <= COFFEE_DISPLAY_FIELD_count; ++field)
            frame.value[field] = context.value[field];
        if (context.view == COFFEE_DISPLAY_HISTORY) {
            memcpy(frame.review_stop, context.review_stop, sizeof(frame.review_stop));
            frame.stage_count = context.stage_count;
            frame.inspected_stage_plus_one = context.inspected_stage_plus_one;
            frame.stage_entries = context.stage_entries;
            frame.stage_end_ms = context.stage_end_ms;
            memcpy(frame.stage_start_ms, context.stage_start_ms, sizeof(frame.stage_start_ms));
            frame.graph = context.graph;
            frame.span_ms = context.span_ms;
            frame.observed_ms = context.observed_ms;
            frame.bloom_start_ms = context.bloom_start_ms;
            frame.bloom_end_ms = context.bloom_end_ms;
            frame.pump_start_ms = context.pump_start_ms;
        }
    } else if (statistics_idle &&
               (context.view == COFFEE_DISPLAY_STATISTICS ||
                (live.view == COFFEE_DISPLAY_STANDBY && context.statistics.loaded &&
                 context.view == COFFEE_DISPLAY_READY))) {
        frame.statistics = context.statistics;
        if (context.view == COFFEE_DISPLAY_STATISTICS)
            frame.view = COFFEE_DISPLAY_STATISTICS;
    }
    const bool flushing = model.machine_on && brew.brew_path_flushing;
    if (flushing) frame.view = COFFEE_DISPLAY_READY;
    auto *v = frame.value;
#define VALUE(name) v[COFFEE_DISPLAY_FIELD_##name]
    VALUE(standby) = frame.view == COFFEE_DISPLAY_STANDBY;
    VALUE(brew) = frame.view == COFFEE_DISPLAY_BREW;
    const bool staged = VALUE(brew) && !VALUE(shot_loading) && input.pump_decision.profile_active;
    VALUE(staged) = staged;
    VALUE(stage_fraction) = staged ? input.pump_decision.profile_fraction : NAN;
    VALUE(yield_g) = frame.view == COFFEE_DISPLAY_HISTORY ? context.value[COFFEE_DISPLAY_FIELD_yield_g] :
        model.weight_valid ? model.weight : NAN;
    VALUE(profile_stage) = staged ? input.pump_decision.profile_stage : NAN;
    VALUE(profile_pump) = staged ? input.pump_decision.profile_pump : NAN;
    VALUE(profile_target) = staged ? input.pump_decision.profile_target : NAN;
    VALUE(profile_goal_g) = staged ? input.pump_decision.profile_goal_g : NAN;
    VALUE(profile_water) = staged ? input.pump_decision.profile_water_ml : NAN;
    VALUE(result) = frame.view == COFFEE_DISPLAY_RESULT;
    if (VALUE(result) && context.view == COFFEE_DISPLAY_RESULT && context.inspected_stage_plus_one) {
        frame.inspected_stage_plus_one = context.inspected_stage_plus_one;
        coffee_text_copy(frame.timestamp, sizeof(frame.timestamp), context.timestamp);
    }
    if (VALUE(result) && shot.completed.available && !strcmp(shot.completed.shot_id, model.shot_id)) {
        if (shot.completed.has_final_yield) VALUE(yield_g) = shot.completed.final_yield_cg / 100.0;
        const char *reason = shot.completed.terminal_status == COFFEE_SHOT_INTERRUPTED ?
            "Interrupted" : stop_reason;
        const bool partial = !shot.completed.has_final_yield && isfinite(VALUE(yield_g));
        coffee_text_join(frame.review_stop, sizeof(frame.review_stop),
            partial ? "Partial / " : "", reason[0] ? reason : "Stop unknown", "");
        for (char &c : frame.review_stop) if (c == '_') c = ' ';
    }
    if (VALUE(result)) coffee_text_copy(live.review_stop, sizeof(live.review_stop), frame.review_stop);
    VALUE(review_details) = context.view == frame.view && context.value[COFFEE_DISPLAY_FIELD_review_details] == 1;
    VALUE(history) = frame.view == COFFEE_DISPLAY_HISTORY;
    VALUE(recipes) = frame.view == COFFEE_DISPLAY_RECIPES;
    VALUE(cleaning) = machine.timer_state == COFFEE_MACHINE_TIMER_CLEANING;
    VALUE(flushing) = flushing;
    if (flushing) VALUE(ready) = 0;
    VALUE(steam) = machine.steam_mode_known && machine.steam_mode &&
        machine.timer_state != COFFEE_MACHINE_TIMER_SHOT && !VALUE(cleaning) && !VALUE(standby);
    VALUE(review_page) = !VALUE(steam) && (VALUE(result) || VALUE(history));
    VALUE(temperature_three_digits) =
        coffee_display_temperature_three_digits(VALUE(temperature));
    VALUE(ready_page) = !VALUE(steam) && (frame.view == COFFEE_DISPLAY_READY || VALUE(recipes));
    VALUE(shot_page) = !VALUE(steam) && (VALUE(brew) || VALUE(result) || VALUE(history));
    VALUE(common_page) = VALUE(ready_page) || VALUE(brew) || VALUE(steam) || VALUE(review_page);
    VALUE(mode_elapsed) = VALUE(steam) ?
        (now - machine.steam_mode_on_us) / 1000000.0 :
        VALUE(brew) ? VALUE(brew_mode_elapsed) : NAN;
    VALUE(display_elapsed) = VALUE(review_page) ? VALUE(total_time) : VALUE(mode_elapsed);
    if (VALUE(brew) && model.machine_start_us) VALUE(display_elapsed) = VALUE(total_time);
    VALUE(min_three_digits) = coffee_display_temperature_three_digits(VALUE(temperature_min));
    VALUE(max_three_digits) = coffee_display_temperature_three_digits(VALUE(temperature_max));
    VALUE(common_temperature_accent) = VALUE(ready) || VALUE(brew) || VALUE(steam);
    VALUE(display_target) = VALUE(steam) ? machine.steam_target_temperature_c :
        VALUE(review_page) ? VALUE(recipe_temperature) : VALUE(target);
    VALUE(wifi) = coffee_display_wifi(&state.network);
    VALUE(bluetooth) = scale.connected;
    VALUE(bluetooth_enabled) = scale.selected;
    VALUE(lcc) = input.input.last_lcc_rx_us && now - input.input.last_lcc_rx_us <= 1000000;
    VALUE(gicar) = input.input.last_gicar_rx_us && now - input.input.last_gicar_rx_us <= 1000000;
    VALUE(pump_ready) = pump.readiness == COFFEE_PUMP_STRENGTH_READY;
    VALUE(pump_fault) = pump.readiness == COFFEE_PUMP_STRENGTH_ERROR;
    VALUE(pressure_ready) = pressure.sample_valid && pressure.sample_fresh;
    VALUE(pressure_fault) = !VALUE(pressure_ready) && pressure.bus_available;
    VALUE(override) = brew.brew_override_enabled;
    VALUE(cleaning_count) = machine.cleaning_flush_count;
    VALUE(cleaning_uncertain) = machine.cleaning_flush_count_uncertain;
    VALUE(steam_override) = brew.steam_override_enabled;
    VALUE(steam_active) = brew.control_mode == 2;
    VALUE(steam_target) = machine.steam_target_temperature_c;
    VALUE(reading_flow) = VALUE(review_page) ? VALUE(average_flow) : VALUE(flow);
    VALUE(reading_heat) = VALUE(review_page) ? VALUE(average_heat) : VALUE(heater);
    VALUE(flow_reading_valid) = isfinite(VALUE(reading_flow));
    VALUE(average_flow_reading_valid) = isfinite(VALUE(average_flow));
    VALUE(pump_reading_valid) = isfinite(VALUE(pump));
    VALUE(sensor_temperature) = machine.sample_age_ms <= 500 ? machine.sensor_temperature_c : NAN;
    VALUE(sensor_fresh) = machine.sample_age_ms <= 500;
    VALUE(brew_reference) = machine.target_temperature_c;
    VALUE(boiler_target) = machine.steam_mode ? machine.steam_target_temperature_c :
        machine.target_temperature_c + machine.display_offset_c;
    VALUE(estimated_flow) = staged ? observation.inlet : brew.estimated_flow_ml_s;
    VALUE(uptime) = now / 1000000.0;
    VALUE(pid) = brew.steam_pid_demand;
    VALUE(flow_control) = VALUE(brew) ? pump.flow_shot_enabled : pump.flow_enabled;
    VALUE(flow_active) = pump.flow_shot_enabled;
    VALUE(flow_limited) = pump.flow_pressure_limited;
    VALUE(flow_fault) = pump.link.interface_error[0] || pump.set_ack_uncertain ||
        !pump.link.interface_connected;
    VALUE(preinfusion_fault) = VALUE(history) ? context.value[COFFEE_DISPLAY_FIELD_preinfusion_fault] :
        live_matches ? shot.preinfusion.stop_request_failed ? 3 : shot.preinfusion.failure_reason : 0;
    VALUE(bloom) = observation.bloom_start_us && !observation.bloom_end_us;
    VALUE(preinfusion) = model.recipe.preinfusion_enabled;
    if (VALUE(brew)) {
        const bool pinned = staged && live.stage_entries && state.stage_shot_us == model.machine_start_us &&
            state.stage_number == live.stage_entries && input.pump_decision.profile_stage + 1 == live.stage_entries;
        display_brew_goal(frame, model.recipe, input.native_request, brew.loading,
                          pinned ? &state.stage : nullptr, state.counted);
    }
    VALUE(navigation) = VALUE(recipes) && !VALUE(steam) && !VALUE(cleaning);
    VALUE(flow_state) = pump.flow_state;
    VALUE(flow_reason) = pump.flow_reason;
    const bool pump_synchronized = pump.startup_calibration_valid &&
        pump.startup_calibration_state == COFFEE_PUMP_STARTUP_CALIBRATION_READY &&
        pump.startup_calibration_frequency_valid && pump.startup_calibration_get_valid &&
        pump.startup_calibration_get_percent == 0;
    VALUE(pump_color) = pump.link.interface_connected ?
        pump_synchronized && !pump.link.interface_error[0] && !pump.startup_calibration_error[0] ?
        kDisplayPump : kDisplayAmber : kDisplayError;
    VALUE(bluetooth_color) = scale.connected ? kDisplayWeight : scale.selected ? kDisplayAmber : kDisplayLine;
    VALUE(pressure_color) = pressure.state == COFFEE_PRESSURE_STATE_FAULT ?
        pressure.quality_flags & 1 ? kDisplayError : kDisplayAmber :
        VALUE(pressure_ready) ? kDisplayBlue : kDisplayLine;
    VALUE(flow_color) = !VALUE(flow_control) ? kDisplayMuted :
        pump.flow_state == COFFEE_PUMP_FLOW_TRACKING ? kDisplayAccent : kDisplayAmber;
    VALUE(steam_color) = VALUE(steam_override) ? VALUE(steam_active) ? kDisplayAccent : kDisplayAmber : kDisplayMuted;
#undef VALUE
    for (unsigned field = 1; field < COFFEE_DISPLAY_FIELD_COUNT; ++field) {
        if (!(field >= COFFEE_DISPLAY_FIELD_dose && field <= COFFEE_DISPLAY_FIELD_recipe_temperature) &&
            !(field >= COFFEE_DISPLAY_FIELD_total_time && field <= COFFEE_DISPLAY_FIELD_count))
            model.frame.value[field] = frame.value[field];
    }
    portENTER_CRITICAL(&s_lock);
    s_display_model = model;
    s_display_model_available = true;
    portEXIT_CRITICAL(&s_lock);
    if (previous_view != live.view || previous_on != model.machine_on ||
        previous_temperature_state != live.temperature_state ||
        previous_bluetooth != scale.connected || previous_bluetooth_enabled != scale.selected)
        coffee_data_plane_control_owner_wake_ui();
}

#include "display_canvas.hpp"

static void display_chart(M5Canvas &canvas, DisplayRenderState &state, bool windows) {
    const auto &machine = state.machine;
    const auto &frame = state.frame;
    const bool temperature = frame.graph_mask & 1, heat = frame.graph_mask & 2;
    auto output = display_surface(canvas);
    const unsigned count = machine.graph_count < COFFEE_GRAPH_POINTS ?
        machine.graph_count : COFFEE_GRAPH_POINTS;
    for (unsigned j = 0; j < count; ++j) {
        state.temperatures[j] = temperature && machine.graph_tenths[j] != kNoGraphPoint ?
            machine.graph_tenths[j] / 10.0 : NAN;
        state.heaters[j] = heat && machine.heater_graph_percent[j] != kNoGraphPoint ?
            machine.heater_graph_percent[j] : NAN;
    }
    const coffee_chart_readings_t data = {
        temperature ? frame.value[COFFEE_DISPLAY_FIELD_display_target] : NAN,
        machine.graph_head_us, state.temperatures, state.heaters, machine.graph_timestamps_us,
        windows ? &state.model : nullptr, static_cast<uint16_t>(count),
        static_cast<uint16_t>(count), temperature, heat};
    coffee_display_paint(&output, nullptr, nullptr, &data);
}

static __attribute__((noinline)) uint64_t display_render_pass(M5Canvas *canvas,
    const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph, DisplayRenderState &state) {
    const auto &frame = state.frame;
    DisplayPass pass = {
        state.machine.graph_head_us, &frame, &state.model, graph,
        frame.view == COFFEE_DISPLAY_PLAN ? &frame.plan : nullptr,
        frame.view == COFFEE_DISPLAY_STATISTICS ||
            (frame.view == COFFEE_DISPLAY_STANDBY && frame.statistics.loaded) ?
                &frame.statistics : nullptr,
        frame.view == COFFEE_DISPLAY_BREW ? &frame.goal : nullptr,
        commands, count, canvas != nullptr, {},
    };
    coffee_text_copy(pass.firmware, sizeof(pass.firmware), coffee_firmware_version);
    coffee_display_cursor_t cursor = {};
    for (;;) {
        const auto action = coffee_display_next(&pass, &cursor, &state.coefficient);
        if (action == DisplayAction::Done) return cursor.signature;
        if (!canvas) return 0;
        switch (action) {
            case DisplayAction::Paint: {
                auto output = display_surface(*canvas);
                coffee_display_paint(&output, &pass, &cursor, nullptr);
                break;
            }
            case DisplayAction::Chart:
            case DisplayAction::ChartWithWindows:
                display_chart(*canvas, state, action == DisplayAction::ChartWithWindows);
                break;
            case DisplayAction::Primitive:
                display_ui_apply(*canvas, cursor.command);
                break;
            default: return 0;
        }
    }
}

#ifndef ESP_PLATFORM
uint64_t display_frame_signature(const coffee_display_ui_command_t *commands, size_t count,
    const coffee_display_ui_graph_t *graph, DisplayRenderState &state) {
    return display_render_pass(nullptr, commands, count, graph, state);
}
void display_retained_apply(M5Canvas &canvas, const coffee_display_ui_command_t *commands,
    size_t count, const coffee_display_ui_graph_t *graph, DisplayRenderState &state) {
    display_render_pass(&canvas, commands, count, graph, state);
}
#endif
