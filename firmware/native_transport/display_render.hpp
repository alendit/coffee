/* Included by the single native display owner, after its drawing helpers. */
#include "display_shot_plot.hpp"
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
    DisplayLayout layout;
    double temperatures[COFFEE_GRAPH_POINTS], heaters[COFFEE_GRAPH_POINTS];
    uint64_t graph_sequence;
    uint64_t signature;
    uint32_t pressure_generation, scale_epoch;
    uint64_t pressure_quality_us;
};

uint64_t display_hash(uint64_t hash, const void *data, size_t size) {
    const auto *bytes = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 1099511628211ULL;
    return hash;
}

uint64_t display_frame_signature(const coffee_display_ui_command_t *commands,
    size_t count, const coffee_display_ui_graph_t *graph, const DisplayRenderState &state) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i = 0; i < count; ++i) {
        auto command = commands[i];
        if (command.opcode == COFFEE_DISPLAY_UI_WHEN) {
            if (display_binding_true(state.frame, command.binding) != (command.args[1] != 0))
                i = command.args[0];
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_END_WHEN) continue;
        if (command.opcode == COFFEE_DISPLAY_UI_PLAN) {
            if (state.frame.view == COFFEE_DISPLAY_PLAN) {
                hash = display_hash(hash, &command, sizeof(command));
                hash = display_hash(hash, &state.frame.plan,
                                    sizeof(state.frame.plan));
                hash = display_hash(hash, state.frame.recipe_name, sizeof(state.frame.recipe_name));
                hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_dose],
                                    4 * sizeof(double));
            }
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_STATISTICS) {
            if (state.frame.view == COFFEE_DISPLAY_STATISTICS ||
                (state.frame.view == COFFEE_DISPLAY_STANDBY && state.frame.statistics.loaded)) {
                hash = display_hash(hash, &command, sizeof(command));
                hash = display_hash(hash, &state.frame.statistics,
                                    sizeof(state.frame.statistics));
            }
            continue;
        }
        display_resolve_command(command, state.frame);
        hash = display_hash(hash, &command, sizeof(command));
        if (command.opcode == COFFEE_DISPLAY_UI_READY_GRAPH || command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH) {
            // Both traces and their timestamps advance together in graph_add.
            hash = display_hash(hash, &state.machine.graph_head_us, sizeof(state.machine.graph_head_us));
            hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_display_target], sizeof(double));
            hash = display_hash(hash, &state.frame.graph_mask, 1);
            if (command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH) {
                hash = display_hash(hash, state.model.windows, state.model.window_count * sizeof(state.model.windows[0]));
            }
        } else if (command.opcode == COFFEE_DISPLAY_UI_LIVE_GRAPH) {
            hash = display_hash(hash, &state.frame.graph, sizeof(state.frame.graph));
            hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_recipe_temperature], sizeof(double));
            hash = display_hash(hash, &state.frame.span_ms, 5 * sizeof(uint32_t));
            hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_preheat_time], 4 * sizeof(double));
            hash = display_hash(hash, &state.frame.graph_mask, 1);
            hash = display_hash(hash, &state.frame.view, sizeof(state.frame.view));
            hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_profile_pump], sizeof(double));
            hash = display_hash(hash, &state.frame.stage_count, sizeof(state.frame.stage_count));
            hash = display_hash(hash, &state.frame.inspected_stage_plus_one, sizeof(state.frame.inspected_stage_plus_one));
            if (state.frame.view == COFFEE_DISPLAY_BREW) {
                hash = display_hash(hash, &state.frame.goal, sizeof(state.frame.goal));
                hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_shot_loading], sizeof(double));
                hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction], sizeof(double));
            }
            if (state.frame.stage_count) {
                hash = display_hash(hash, state.frame.stage_start_ms, state.frame.stage_entries * sizeof(uint32_t));
                hash = display_hash(hash, &state.frame.stage_end_ms, sizeof(uint32_t));
            }
        } else if (command.opcode == COFFEE_DISPLAY_UI_TASK_GRAPH && graph != nullptr)
            hash = display_hash(hash, graph, sizeof(*graph));
    }
    return hash;
}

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
    recipe = s_recipes.recording_pending ? s_recipes.requested.recipe :
        input.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ? s_recipes.live.recipe : s_recipes.selected.recipe;
    context = s_display_context;
    if (model.machine_start_us && model.machine_start_us == s_progress.stopped_shot_us)
        memcpy(stop_reason, s_progress.stop_reason, sizeof(stop_reason));
    stage_shot_start = s_progress.shot_start_us;
    stage_entries = s_progress.entries;
    if (stage_entries)
        memcpy(model.frame.stage_start_ms, s_progress.stage_start_ms, stage_entries * sizeof(uint32_t));
    // The executing program is immutable. Copy one stage per transition,
    // never the editable selection or a full program on the display stack.
    if (stage_shot_start && stage_entries &&
        (state.stage_shot_us != stage_shot_start || state.stage_number != stage_entries) &&
        (s_recipes.recording_pending ?
            s_recipes.request.execution_start_us == stage_shot_start :
            s_status.shot_live.start_monotonic_us == stage_shot_start)) {
        const auto &program = s_recipes.recording_pending ?
            s_recipes.requested.program : s_recipes.live.program;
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
    coffee_display_model_observe(&model, &observation);
    coffee_display_model_shot_review(&model, &shot);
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
        time_t timestamp = time(nullptr);
        struct tm utc = {};
        gmtime_r(&timestamp, &utc);
        strftime(live.timestamp, sizeof(live.timestamp), "%d.%m.%Y %H:%M UTC", &utc);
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
        snprintf(frame.review_stop, sizeof(frame.review_stop), "%s%.*s",
            partial ? "Partial / " : "", partial ? 13 : 23, reason[0] ? reason : "Stop unknown");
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
    wifi_ap_record_t wifi = {};
    VALUE(wifi) = esp_wifi_sta_get_ap_info(&wifi) == ESP_OK;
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

int display_chart_emit(void *opaque, unsigned kind, int x, int y, int x2,
                        int y2, uint16_t color, const char *text) {
    auto &canvas = *static_cast<M5Canvas *>(opaque);
    switch (kind) {
        case COFFEE_CHART_MEASURE: return canvas.textWidth(text);
        case COFFEE_CHART_LINE: canvas.drawLine(x, y, x2, y2, color); break;
        case COFFEE_CHART_DOT: canvas.fillCircle(x, y, x2, color); break;
        case COFFEE_CHART_FONT: canvas.setFont(&fonts::DejaVu12); break;
        case COFFEE_CHART_COLOR: canvas.setTextColor(color, kDisplayBackground); break;
        case COFFEE_CHART_TEXT: canvas.drawString(text, x, y); break;
        case COFFEE_CHART_TEXT_RIGHT: canvas.drawRightString(text, x, y); break;
    }
    return 0;
}

static void fit_plan_text(M5Canvas &canvas, const char *source,
                          char (&buffer)[COFFEE_DISPLAY_UI_TEXT_BYTES], int width) {
    coffee_text_copy(buffer, sizeof(buffer), source);
    size_t length = strlen(buffer);
    while (length && canvas.textWidth(buffer) > width) {
        do { --length; } while (length && (buffer[length] & 0xc0) == 0x80);
        buffer[length] = '\0';
    }
}

void display_plan(M5Canvas &canvas, const coffee_display_frame_t &frame) {
    const auto &plan = frame.plan;
    const int right = canvas.width() - 8;
    const bool landscape = canvas.width() > canvas.height();
    const bool overview = plan.heading[0] == '\0';
    char buffer[COFFEE_DISPLAY_UI_TEXT_BYTES];
    canvas.setFont(&fonts::DejaVu12);
    canvas.setTextColor(kDisplayAccent, kDisplayBackground);
    canvas.drawString(display_bound_text(frame, COFFEE_DISPLAY_FIELD_mode_label,
                                        buffer, sizeof(buffer)), 8, 39);
    canvas.setFont(landscape ? &fonts::DejaVu12 : &fonts::DejaVu9);
    canvas.setTextColor(kDisplayText, kDisplayBackground);
    fit_plan_text(canvas, frame.recipe_name, buffer, right - 108);
    canvas.drawRightString(buffer, right, 39);
    canvas.setFont(&fonts::DejaVu9);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    canvas.drawString(display_bound_text(frame, COFFEE_DISPLAY_FIELD_recipe_footer,
                                        buffer, sizeof(buffer)), 8, 60);
    canvas.drawLine(8, 77, right, 77, kDisplayLine);

    if (overview) {
        canvas.setFont(&fonts::Font0);
        canvas.drawString("STAGE", 8, 86);
        canvas.drawRightString("PUMP TARGET", right, 86);
    } else {
        canvas.setFont(&fonts::DejaVu18);
        canvas.setTextColor(kDisplayText, kDisplayBackground);
        fit_plan_text(canvas, plan.heading, buffer, right - 8);
        canvas.drawString(buffer, 8, 84);
    }
    for (uint8_t row = 0; row < plan.row_count; ++row) {
        const bool finish = overview && row == plan.row_count - 1;
        const int y = finish ? canvas.height() - 37 : overview ?
            103 + row * 21 : 109 + row * (landscape ? 16 : 21);
        if (finish) canvas.drawLine(8, y - 8, right, y - 8, kDisplayLine);
        canvas.setFont(&fonts::DejaVu12);
        const int target_width = canvas.textWidth(plan.rows[row][1]);
        canvas.setFont(overview && !finish ? &fonts::DejaVu12 : &fonts::DejaVu9);
        canvas.setTextColor(overview && !finish ? kDisplayText : kDisplayMuted,
                            kDisplayBackground);
        fit_plan_text(canvas, plan.rows[row][0], buffer, right - 16 - target_width);
        canvas.drawString(buffer, 8, y);
        canvas.setFont(&fonts::DejaVu12);
        canvas.setTextColor(kDisplayText, kDisplayBackground);
        canvas.drawRightString(plan.rows[row][1], right, y);
    }
    canvas.setFont(&fonts::Font0);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    snprintf(buffer, sizeof(buffer), "%u / %u", plan.page, plan.count);
    canvas.drawRightString(buffer, right, canvas.height() - 14);
}

#include "display_standby.hpp"

void display_statistics(M5Canvas &canvas,
                        const coffee_display_frame_t &frame) {
    const auto &stats = frame.statistics;
    const bool landscape = canvas.width() > canvas.height();
    const int width = canvas.width();
    const int right = width - 8;
    char buffer[COFFEE_DISPLAY_UI_TEXT_BYTES];
    canvas.setFont(&fonts::DejaVu12);
    canvas.setTextColor(kDisplayAccent, kDisplayBackground);
    canvas.fillRect(8, 44, 2, 4, kDisplayAccent);
    canvas.fillRect(12, 41, 2, 7, kDisplayAccent);
    canvas.fillRect(16, 38, 2, 10, kDisplayAccent);
    canvas.drawString("STATISTICS", 28, 39);
    if (!stats.loaded) {
        canvas.setFont(&fonts::DejaVu12);
        canvas.setTextColor(kDisplayMuted, kDisplayBackground);
        fit_plan_text(canvas, stats.status, buffer,
                      canvas.width() - 16);
        canvas.drawString(buffer, 8, canvas.height() / 2);
        canvas.setFont(&fonts::Font0);
        canvas.drawString("v Swipe down to return", 8,
                          canvas.height() - 13);
        return;
    }
    canvas.setFont(&fonts::Font0);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    canvas.drawRightString(stats.date_label, right, 43);
    canvas.drawString("SHOTS", landscape ? width - 172 : width - 132, 59);
    canvas.drawRightString("DRY COFFEE", right, 59);
    canvas.setFont(&fonts::DejaVu12);
    canvas.setTextColor(kDisplayText, kDisplayBackground);
    canvas.drawString("Today", 8, 76);
    canvas.drawString("This month", 8, 98);
    canvas.setTextColor(kDisplayAccent, kDisplayBackground);
    canvas.drawRightString(stats.today_count,
        landscape ? width - 146 : width - 112, 76);
    canvas.drawRightString(stats.month_count,
        landscape ? width - 146 : width - 112, 98);
    canvas.setTextColor(kDisplayText, kDisplayBackground);
    canvas.drawRightString(stats.today_dose, right, 76);
    canvas.drawRightString(stats.month_dose, right, 98);
    canvas.setFont(&fonts::Font0);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    fit_plan_text(canvas, stats.coverage_note, buffer, width - 16);
    canvas.drawString(buffer, 8, 115);
    const int divider = landscape ? 130 : 132;
    canvas.drawLine(8, divider, right, divider, kDisplayLine);
    canvas.drawString("SHOTS PER WEEK", 8, divider + 8);
    canvas.drawRightString(stats.month_label, right, divider + 8);

    const int chart_left = 12;
    const int chart_right = right - 4;
    const int baseline = landscape ? canvas.height() - 33 : canvas.height() - 42;
    const int chart_top = divider + (landscape ? 29 : 34);
    const int maximum_height = baseline - chart_top - 12;
    canvas.drawLine(chart_left, baseline, chart_right, baseline, kDisplayLine);
    uint32_t maximum = 0;
    for (uint8_t i = 0; i < stats.week_count; ++i)
        if (stats.week_counts[i] > maximum) maximum = stats.week_counts[i];
    if (stats.week_count != 0) {
        const int slot = (chart_right - chart_left) / stats.week_count;
        int bar_width = slot * 52 / 100;
        if (bar_width > 36) bar_width = 36;
        for (uint8_t i = 0; i < stats.week_count; ++i) {
            const int center = chart_left + slot * i + slot / 2;
            const int bar_height = maximum == 0 ? 0 : static_cast<int>(
                (static_cast<uint64_t>(stats.week_counts[i]) * maximum_height +
                 maximum / 2) / maximum);
            if (bar_height > 0) {
                const uint16_t color = i + 1 == stats.week_count ?
                    kDisplayAccent : kDisplayMuted;
                canvas.fillRect(center - bar_width / 2,
                    baseline - bar_height, bar_width, bar_height, color);
            }
            snprintf(buffer, sizeof(buffer), "%lu",
                static_cast<unsigned long>(stats.week_counts[i]));
            canvas.setTextColor(kDisplayText, kDisplayBackground);
            canvas.drawString(buffer, center - canvas.textWidth(buffer) / 2,
                              baseline - bar_height - 12);
            canvas.setTextColor(kDisplayMuted, kDisplayBackground);
            canvas.drawString(stats.week_labels[i],
                center - canvas.textWidth(stats.week_labels[i]) / 2,
                baseline + 3);
        }
    }
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    canvas.drawString("v Swipe down to return", 8, canvas.height() - 13);
}

void display_live_graph(M5Canvas &canvas, const coffee_display_frame_t &frame) {
    canvas.setFont(&fonts::DejaVu12);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    display_shot_plot(canvas, frame, display_chart_emit);
}

void display_extraction_windows(M5Canvas &canvas, const DisplayRenderState &state,
                                const coffee_chart_t &chart, bool edges) {
    const int top = chart.layout.top, height = chart.layout.height;
    const uint64_t now = state.machine.graph_head_us;
    if (!now) return;
    for (unsigned i = 0; i < state.model.window_count; ++i) {
        const auto &window = state.model.windows[i];
        const uint64_t end = window.end_us && window.end_us < now ? window.end_us : now;
        if (window.start_us > now || now - end > 60000000ULL) continue;
        const int x1 = coffee_chart_x(&chart, coffee_thermal_ms(now - window.start_us));
        const int x2 = coffee_chart_x(&chart, coffee_thermal_ms(now - end));
        if (!edges) {
            if (x2 > x1) canvas.fillRect(x1, top, x2 - x1, height, kDisplayStageAlternate);
        } else {
            const uint16_t color = kDisplayWeight;
            if (now - window.start_us <= 60000000ULL)
                canvas.drawLine(x1, top, x1, top + height, color);
            if (window.end_us && window.end_us <= now && window.complete)
                canvas.drawLine(x2, top, x2, top + height, color);
        }
    }
}

static bool display_panel_binding(const coffee_display_frame_t &frame, unsigned field) {
    const bool shot = display_binding_true(frame, COFFEE_DISPLAY_FIELD_shot_page);
    switch (field) {
        case COFFEE_DISPLAY_FIELD_firmware:
        case COFFEE_DISPLAY_FIELD_thermal_reading:
        case COFFEE_DISPLAY_FIELD_thermal_warning:
            return true;
        case COFFEE_DISPLAY_FIELD_recipe_name:
            return shot || display_binding_true(frame, COFFEE_DISPLAY_FIELD_ready_page);
        case COFFEE_DISPLAY_FIELD_recipe_footer:
            return display_binding_true(frame, COFFEE_DISPLAY_FIELD_ready_page);
        case COFFEE_DISPLAY_FIELD_stage_caption:
        case COFFEE_DISPLAY_FIELD_shot_target:
        case COFFEE_DISPLAY_FIELD_shot_warning:
        case COFFEE_DISPLAY_FIELD_timestamp:
        case COFFEE_DISPLAY_FIELD_objective_reading:
        case COFFEE_DISPLAY_FIELD_yield_g:
        case COFFEE_DISPLAY_FIELD_review_stop:
            return shot;
        default: return false;
    }
}

// Four pixels per digit, one nibble per row. The full stamped version
// occupies the same 74 pixels as the five status icons.
static void display_version(M5Canvas &canvas, const char *text, int right, int y) {
    static constexpr uint32_t digits[] = {
        0x699996, 0x262227, 0x69124f, 0xe1611e, 0x1359f1,
        0xf8e196, 0x68e996, 0xf11244, 0x696996, 0x699716
    };
    if (text[0] != 'v' || strlen(text) != 15 || strspn(text + 1, "0123456789") != 14) {
        canvas.drawRightString(text, right, y);
        return;
    }
    const int left = right - 74;
    canvas.drawLine(left, y + 2, left, y + 4, kDisplayMuted);
    canvas.drawLine(left + 2, y + 2, left + 2, y + 4, kDisplayMuted);
    canvas.drawPixel(left + 1, y + 5, kDisplayMuted);
    for (int i = 1; i <= 14; ++i) {
        const uint32_t glyph = digits[text[i] - '0'];
        for (int bit = 0; bit < 24; ++bit) {
            if (glyph & (0x800000U >> bit))
                canvas.drawPixel(left + i * 5 + bit % 4, y + bit / 4, kDisplayMuted);
        }
    }
}

// Fit variable text against the other reading in its row. Measure using
// the actual canvas font, including on a rotated display.
static void display_panel_text(M5Canvas &canvas, unsigned field, coffee_display_ui_command_t &command,
                               const coffee_display_frame_t &frame) {
    char *text = command.payload.text;
    const int width = canvas.width();
    const bool landscape = width > canvas.height();
    if (field == COFFEE_DISPLAY_FIELD_firmware) {
        if (command.opcode == COFFEE_DISPLAY_UI_TEXT_RIGHT)
            display_version(canvas, text, command.args[0], command.args[1]);
        else canvas.drawString(text, command.args[0], command.args[1]);
        return;
    }
    if (field == COFFEE_DISPLAY_FIELD_timestamp) {
        const int beside_hint = width - 76;
        if (canvas.textWidth(text) > beside_hint) canvas.setFont(&fonts::DejaVu9);
        // Inspecting a stage replaces the date with its label and duration.
        // Preserve the measured time even with a wide imported stage name.
        if (canvas.textWidth(text) > beside_hint) {
            const char *suffix = text;
            const int available = beside_hint - canvas.textWidth("...");
            while (*suffix && (suffix - text < 3 || canvas.textWidth(suffix) > available)) {
                do { ++suffix; } while ((*suffix & 0xc0) == 0x80);
            }
            memmove(text + 3, suffix, strlen(suffix) + 1);
            memcpy(text, "...", 3);
        }
        canvas.drawString(text, command.args[0], command.args[1]);
        canvas.setFont(&fonts::DejaVu12);
        return;
    }
    if (field == COFFEE_DISPLAY_FIELD_shot_target) {
        if (landscape && canvas.textWidth(text) > 122) canvas.setFont(&fonts::DejaVu9);
        if (command.opcode == COFFEE_DISPLAY_UI_TEXT_RIGHT)
            canvas.drawRightString(text, command.args[0], command.args[1]);
        else canvas.drawString(text, command.args[0], command.args[1]);
        return;
    }
    if (field == COFFEE_DISPLAY_FIELD_shot_warning) {
        if (landscape && canvas.textWidth(text) > 142) canvas.setFont(&fonts::DejaVu9);
        if (text[0] >= '0' && text[0] <= '9') canvas.setTextColor(kDisplayMuted, kDisplayBackground);
        canvas.drawRightString(text, command.args[0], command.args[1]);
        return;
    }
    const bool thermal = field == COFFEE_DISPLAY_FIELD_thermal_reading;
    if (thermal || field == COFFEE_DISPLAY_FIELD_objective_reading || field == COFFEE_DISPLAY_FIELD_yield_g) {
        const bool large = thermal && !display_binding_true(frame, COFFEE_DISPLAY_FIELD_navigation);
        const int room = field == COFFEE_DISPLAY_FIELD_yield_g ? width - 104 :
            landscape ? width - (large ? 116 : 138) : width - 16;
        char *unit = strchr(text, ' ');
        if (unit) *unit++ = 0;
        const int y = command.args[1];
        if (large && canvas.textWidth(text) + 32 > room) {
            canvas.setFont(&fonts::DejaVu40);
            command.args[1] = y + 14;
        }
        if (canvas.textWidth(text) + 32 > room) {
            canvas.setFont(&fonts::DejaVu18);
            command.args[1] = y + (large ? 32 : 18);
        }
        canvas.drawString(text, command.args[0], command.args[1]);
        if (unit) {
            const int x = command.args[0] + canvas.textWidth(text) + (large ? 3 : 5);
            const int pump = coffee_display_profile_pump(&frame);
            const uint16_t unit_color = thermal ? kDisplayBlue :
                field == COFFEE_DISPLAY_FIELD_yield_g || coffee_display_weight_objective(&frame) ?
                kDisplayWeight : pump == COFFEE_PROFILE_PUMP_DRIVE ? kDisplayPump : kDisplayBlue;
            canvas.setTextColor(unit_color, kDisplayBackground);
            canvas.setFont(large ? &fonts::DejaVu24 : &fonts::DejaVu18);
            if (canvas.textWidth(unit) + x > room + 8) canvas.setFont(&fonts::DejaVu12);
            canvas.drawString(unit, x, y + (large ? 27 : 18));
        }
        return;
    }
    if (field == COFFEE_DISPLAY_FIELD_stage_caption) {
        const bool loading = frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1;
        if (loading || (frame.stage_entries && !isfinite(frame.value[COFFEE_DISPLAY_FIELD_finishing_time]))) {
            const unsigned index = loading ? kDisplayHeatLoading : (frame.stage_entries - 1) % kDisplayStageColors;
            canvas.setTextColor(kDisplayStages[index].ink, kDisplayBackground);
        }
    }
    const bool beside_heat = command.opcode == COFFEE_DISPLAY_UI_TEXT_RIGHT &&
        (field == COFFEE_DISPLAY_FIELD_thermal_warning || field == COFFEE_DISPLAY_FIELD_recipe_name);
    const bool heading = field == COFFEE_DISPLAY_FIELD_stage_caption ||
        (field == COFFEE_DISPLAY_FIELD_recipe_name &&
         (frame.value[COFFEE_DISPLAY_FIELD_navigation] == 1 ||
          frame.value[COFFEE_DISPLAY_FIELD_review_page] == 1));
    const int room = beside_heat ? width - 100 : heading ? width - 94 :
        frame.view == COFFEE_DISPLAY_HISTORY ? width - 120 : width - 16;
    if (canvas.textWidth(text) > room) {
        canvas.setFont(&fonts::DejaVu12);
        if (canvas.textWidth(text) > room) canvas.setFont(&fonts::DejaVu9);
    }
    char fitted[COFFEE_DISPLAY_UI_TEXT_BYTES];
    if (canvas.textWidth(text) > room) {
        fit_plan_text(canvas, text, fitted, room - canvas.textWidth("..."));
        if (strlen(fitted) + 3 < sizeof(fitted)) strcat(fitted, "...");
    } else coffee_text_copy(fitted, sizeof(fitted), text);
    if (command.opcode == COFFEE_DISPLAY_UI_TEXT_RIGHT)
        canvas.drawRightString(fitted, command.args[0], command.args[1]);
    else canvas.drawString(fitted, command.args[0], command.args[1]);
}

void display_retained_apply(M5Canvas &canvas, const coffee_display_ui_command_t *commands,
    size_t count, const coffee_display_ui_graph_t *graph,
    DisplayRenderState &state) {
    const auto &frame = state.frame;
    const auto &machine = state.machine;
    for (size_t i = 0; i < count; ++i) {
        auto command = commands[i];
        if (command.opcode == COFFEE_DISPLAY_UI_WHEN) {
            if (display_binding_true(frame, command.binding) != (command.args[1] != 0))
                i = command.args[0];
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_END_WHEN) continue;
        if (command.opcode == COFFEE_DISPLAY_UI_PLAN) {
            if (frame.view == COFFEE_DISPLAY_PLAN) display_plan(canvas, frame);
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_STATISTICS) {
            if (frame.view == COFFEE_DISPLAY_STATISTICS)
                display_statistics(canvas, frame);
            else if (frame.view == COFFEE_DISPLAY_STANDBY && frame.statistics.loaded)
                display_statistics_summary(canvas, frame);
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_LIVE_GRAPH) {
            display_live_graph(canvas, frame);
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_READY_GRAPH || command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH) {
            const bool temperature = frame.graph_mask & 1, heat = frame.graph_mask & 2;
            const auto chart = coffee_thermal_chart(canvas.width(), canvas.height(),
                temperature, heat, display_chart_emit, &canvas);
            const bool windows = command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH && temperature;
            if (windows)
                display_extraction_windows(canvas, state, chart, false);
            for (unsigned j = 0; j < machine.graph_count; ++j) {
                state.temperatures[j] = temperature && machine.graph_tenths[j] != kNoGraphPoint ?
                    machine.graph_tenths[j] / 10.0 : NAN;
                state.heaters[j] = heat && machine.heater_graph_percent[j] != kNoGraphPoint ?
                    machine.heater_graph_percent[j] : NAN;
            }
            coffee_temperature_graph_emit(&chart, state.temperatures, machine.graph_count, state.heaters,
                machine.graph_count, temperature ? frame.value[COFFEE_DISPLAY_FIELD_display_target] : NAN,
                machine.graph_timestamps_us);
            if (windows)
                display_extraction_windows(canvas, state, chart, true);
            continue;
        }
        const unsigned field = command.binding;
        display_resolve_command(command, frame);
        if ((command.opcode == COFFEE_DISPLAY_UI_TEXT || command.opcode == COFFEE_DISPLAY_UI_TEXT_RIGHT) &&
            display_panel_binding(frame, field)) {
            display_panel_text(canvas, field, command, frame);
            continue;
        }
        display_ui_apply(canvas, command, graph);
    }
}
