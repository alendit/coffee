/* Included by the single native display owner, after its drawing helpers. */
#include "display_shot_plot.hpp"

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
    coffee_display_ui_graph_t graph;
    coffee_display_ui_command_t commands[COFFEE_DISPLAY_UI_MAX_COMMANDS];
    double temperatures[COFFEE_GRAPH_POINTS], heaters[COFFEE_GRAPH_POINTS];
    uint64_t graph_sequence;
    uint64_t signature;
    uint32_t layout_generation;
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
            if ((state.frame.view == COFFEE_DISPLAY_STATISTICS ||
                 state.frame.view == COFFEE_DISPLAY_STANDBY ||
                 state.frame.view == COFFEE_DISPLAY_READY) &&
                (state.frame.statistics.loaded ||
                 state.frame.view == COFFEE_DISPLAY_STATISTICS)) {
                hash = display_hash(hash, &command, sizeof(command));
                hash = display_hash(hash, &state.frame.statistics,
                                    sizeof(state.frame.statistics));
            }
            continue;
        }
        display_resolve_command(command, state.frame);
        hash = display_hash(hash, &command, sizeof(command));
        if (command.opcode == COFFEE_DISPLAY_UI_READY_GRAPH || command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH) {
            hash = display_hash(hash, state.machine.graph_tenths, state.machine.graph_count * sizeof(int16_t));
            hash = display_hash(hash, state.machine.heater_graph_percent, state.machine.graph_count * sizeof(int16_t));
            hash = display_hash(hash, &state.machine.effective_target_temperature_c, sizeof(float));
            hash = display_hash(hash, &state.frame.graph_mask, 1);
            if (command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH) {
                const uint64_t second = state.model.last_observed_us / 1000000;
                hash = display_hash(hash, state.model.windows, state.model.window_count * sizeof(state.model.windows[0]));
                if (state.model.window_count) hash = display_hash(hash, &second, sizeof(second));
            }
        } else if (command.opcode == COFFEE_DISPLAY_UI_LIVE_GRAPH) {
            hash = display_hash(hash, &state.frame.graph, sizeof(state.frame.graph));
            hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_recipe_temperature], sizeof(double));
            hash = display_hash(hash, &state.frame.span_ms, 5 * sizeof(uint32_t));
            hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_preheat_time], 4 * sizeof(double));
            hash = display_hash(hash, &state.frame.graph_mask, 1);
            if (state.frame.stage_count) {
                hash = display_hash(hash, state.frame.stage_start_ms, state.frame.stage_entries * sizeof(uint32_t));
                hash = display_hash(hash, &state.frame.stage_end_ms, sizeof(uint32_t));
                hash = display_hash(hash, &state.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction], sizeof(double));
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
    recipe = s_native_request_recipe_valid ? s_native_request_recipe :
        input.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE ? s_live_recipe : s_selected_recipe;
    context = s_display_context;
    if (model.machine_start_us && model.machine_start_us == s_display_stop_start_us)
        memcpy(stop_reason, s_display_stop_reason, sizeof(stop_reason));
    stage_shot_start = s_stage_shot_start_us;
    stage_entries = s_stage_entries;
    if (stage_entries)
        memcpy(model.frame.stage_start_ms, s_stage_start_ms, stage_entries * sizeof(uint32_t));
    portEXIT_CRITICAL(&s_lock);
    const auto &shot = input.shot_live;
    const uint64_t now = now_us();
    coffee_display_observation_t observation = {};
    observation.now_us = now;
    observation.sample_age_ms = machine.sample_age_ms;
    observation.timer = machine.timer_state;
    const bool live_matches = coffee_display_shot_observation(&observation, &input.native_request, &shot);
    if (!observation.request_valid && !observation.start_us && machine.timer_state == COFFEE_MACHINE_TIMER_SHOT) {
        const uint64_t elapsed = (uint64_t)machine.timer_seconds * 1000000;
        observation.start_us = model.frame.view == COFFEE_DISPLAY_BREW && model.machine_start_us ?
            model.machine_start_us : now > elapsed ? now - elapsed : 1;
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
    observation.recipe_time = recipe.target_time_s;
    observation.recipe_output = recipe.target_output_g;
    observation.recipe_temperature = recipe.target_temperature_c;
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
        live.stage_end_ms = live.view == COFFEE_DISPLAY_RESULT && isfinite(seconds) ?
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
                (context.statistics.loaded &&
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
    const bool staged = VALUE(brew) && input.pump_decision.profile_active;
    VALUE(staged) = staged;
    VALUE(stage_fraction) = staged ? input.pump_decision.profile_fraction : NAN;
    VALUE(yield_g) = frame.view == COFFEE_DISPLAY_HISTORY ? context.value[COFFEE_DISPLAY_FIELD_yield_g] :
        model.weight_valid ? model.weight : NAN;
    VALUE(profile_stage) = staged ? input.pump_decision.profile_stage : NAN;
    VALUE(profile_pump) = staged ? input.pump_decision.profile_pump : NAN;
    VALUE(profile_target) = staged ? input.pump_decision.profile_target : NAN;
    VALUE(profile_water) = staged ? input.pump_decision.profile_water_ml : NAN;
    VALUE(result) = frame.view == COFFEE_DISPLAY_RESULT;
    if (VALUE(result) && shot.completed.available && !strcmp(shot.completed.shot_id, model.shot_id)) {
        if (shot.completed.has_final_yield) VALUE(yield_g) = shot.completed.final_yield_cg / 100.0;
        const char *reason = shot.completed.terminal_status == COFFEE_SHOT_INTERRUPTED ?
            "Interrupted" : stop_reason;
        snprintf(frame.review_stop, sizeof(frame.review_stop), "%s%.13s",
            !shot.completed.has_final_yield && isfinite(VALUE(yield_g)) ? "Partial " : "", reason);
    }
    VALUE(review_details) = context.value[COFFEE_DISPLAY_FIELD_review_details] == 1;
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
    if (staged && model.machine_start_us)
        VALUE(display_elapsed) = coffee_display_elapsed_ms(now, model.machine_start_us) / 1000.0;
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
    VALUE(preinfusion) = recipe.preinfusion_enabled;
    VALUE(navigation) = VALUE(recipes);
    VALUE(flow_state) = pump.flow_state;
    VALUE(flow_reason) = pump.flow_reason;
    const bool pump_synchronized = pump.startup_calibration_valid &&
        pump.startup_calibration_state == COFFEE_PUMP_STARTUP_CALIBRATION_READY &&
        pump.startup_calibration_frequency_valid && pump.startup_calibration_get_valid &&
        pump.startup_calibration_get_percent == 0;
    VALUE(pump_color) = pump.link.interface_connected ?
        pump_synchronized && !pump.link.interface_error[0] && !pump.startup_calibration_error[0] ?
        kDisplayAccent : kDisplayAmber : rgb565(0xa44f49);
    VALUE(bluetooth_color) = scale.connected ? kDisplayAccent : scale.selected ? kDisplayAmber : kDisplayMuted;
    VALUE(pressure_color) = pressure.state == COFFEE_PRESSURE_STATE_FAULT ?
        pressure.quality_flags & 1 ? rgb565(0xa44f49) : kDisplayAmber :
        VALUE(pressure_ready) ? kDisplayAccent : kDisplayMuted;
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

void display_ready_emit(void *opaque, unsigned kind, int x, int y, int x2,
                        int y2, uint16_t color, const char *text) {
    auto &canvas = *static_cast<M5Canvas *>(opaque);
    switch (kind) {
        case COFFEE_READY_LINE: canvas.drawLine(x, y, x2, y2, color); break;
        case COFFEE_READY_DOT: canvas.fillCircle(x, y, x2, color); break;
        case COFFEE_READY_FONT: canvas.setFont(&fonts::Font0); break;
        case COFFEE_READY_COLOR: canvas.setTextColor(color, kDisplayBackground); break;
        case COFFEE_READY_TEXT: canvas.drawString(text, x, y); break;
        case COFFEE_READY_TEXT_RIGHT: canvas.drawRightString(text, x, y); break;
    }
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

void display_statistics_summary(M5Canvas &canvas,
                               const coffee_display_frame_t &frame) {
    const auto &stats = frame.statistics;
    if (!stats.loaded) return;
    const int width = canvas.width();
    const int height = canvas.height();
    const bool landscape = width > height;
    constexpr size_t summary_text_bytes = sizeof("^ Today /") +
        (sizeof(stats.today_count) - 1U) +
        (sizeof(stats.today_dose) - 1U);
    char source[summary_text_bytes];
    char text[COFFEE_DISPLAY_UI_TEXT_BYTES];
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    if (frame.view == COFFEE_DISPLAY_STANDBY) {
        const int top = height - 80;
        const int middle = width / 2;
        canvas.drawLine(8, top, width - 8, top, kDisplayLine);
        canvas.setFont(&fonts::Font0);
        canvas.drawString("TODAY", 8, top + 7);
        canvas.drawString("THIS MONTH", middle + 3, top + 7);
        canvas.setFont(&fonts::DejaVu12);
        canvas.setTextColor(kDisplayText, kDisplayBackground);
        snprintf(source, sizeof(source), "%s shots", stats.today_count);
        canvas.drawString(source, 8, top + 21);
        snprintf(source, sizeof(source), "%s shots", stats.month_count);
        canvas.drawString(source, middle + 3, top + 21);
        canvas.setFont(&fonts::DejaVu9);
        canvas.setTextColor(kDisplayAccent, kDisplayBackground);
        int dose_limit = middle - 18;
        snprintf(source, sizeof(source), "%s coffee", stats.today_dose);
        fit_plan_text(canvas, source, text, dose_limit);
        canvas.drawString(text, 8, top + 42);
        snprintf(source, sizeof(source), "%s coffee", stats.month_dose);
        fit_plan_text(canvas, source, text, width - middle - 12);
        canvas.drawString(text, middle + 3, top + 42);
        canvas.setFont(&fonts::Font0);
        canvas.setTextColor(kDisplayMuted, kDisplayBackground);
        canvas.drawString("^ Swipe up for statistics", 8, height - 13);
        return;
    }
    canvas.setFont(&fonts::Font0);
    canvas.setTextColor(kDisplayMuted, kDisplayBackground);
    if (landscape) {
        snprintf(source, sizeof(source), "^Today %s/%s",
            stats.today_count, stats.today_dose);
        fit_plan_text(canvas, source, text, 116);
        canvas.drawString(text, 8, height - 9);
        snprintf(source, sizeof(source), "%.3s %s/%s", stats.month_label,
            stats.month_count, stats.month_dose);
        fit_plan_text(canvas, source, text, width - 184);
        canvas.drawString(text, 130, height - 9);
    } else {
        snprintf(source, sizeof(source), "^ Today %s/%s",
            stats.today_count, stats.today_dose);
        fit_plan_text(canvas, source, text, width - 16);
        canvas.drawString(text, 8, height - 26);
        snprintf(source, sizeof(source), "%.3s %s/%s", stats.month_label,
            stats.month_count, stats.month_dose);
        fit_plan_text(canvas, source, text, width - 96);
        canvas.drawString(text, 8, height - 13);
    }
}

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
                    rgb565(0x80d8b9) : rgb565(0x9fb8b3);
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
    // The phase legend and its chart bands share the same measured durations.
    const bool landscape = canvas.width() > canvas.height();
    const unsigned fields[] = {COFFEE_DISPLAY_FIELD_preheat_time,
        COFFEE_DISPLAY_FIELD_preinfusion_time, COFFEE_DISPLAY_FIELD_brewing_time,
        COFFEE_DISPLAY_FIELD_finishing_time};
    const char *names[] = {"preheat",
        landscape ? "preinf" : "preinfusion",
        landscape ? "brew" : "brewing", "finishing"};
    const uint16_t foreground[] = {rgb565(0xd8b78b), rgb565(0xb7a6cb),
        rgb565(0x9fc7bf), rgb565(0x9aabb9)};
    const uint16_t background[] = {rgb565(0x28251e), rgb565(0x282330),
        rgb565(0x1b2b28), rgb565(0x222a31)};
    coffee_display_graph_layout_t layout = {};
    if (!coffee_display_graph_layout_for_canvas(canvas.width(), canvas.height(),
            (frame.graph_mask & 16) != 0, &layout)) return;
    const uint32_t span_ms = frame.view != COFFEE_DISPLAY_BREW && frame.observed_ms ?
        frame.observed_ms : frame.span_ms ? frame.span_ms : 40000;
    double elapsed_ms = 0;
    char labels[4][32] = {};
    int label_widths[4] = {}, total_width = 0, phase_count = 0;
    canvas.setFont(&fonts::Font0);
    for (unsigned i = 0; !frame.stage_count && i < 4; ++i) {
        const double duration = frame.value[fields[i]];
        if (!isfinite(duration)) continue;
        snprintf(labels[i], sizeof(labels[i]), "%s %.1fs", names[i], duration);
        label_widths[i] = canvas.textWidth(labels[i]);
        total_width += label_widths[i];
        ++phase_count;
        const int x1 = layout.left + (int)(fmin(span_ms, elapsed_ms) * layout.width / span_ms + .5);
        elapsed_ms += duration * 1000;
        const int x2 = layout.left + (int)(fmin(span_ms, elapsed_ms) * layout.width / span_ms + .5);
        if (x2 > x1) canvas.fillRect(x1, layout.top, x2 - x1, layout.height, background[i]);
    }
    if (frame.stage_count) {
        for (unsigned i = 0; i < frame.stage_entries; ++i) {
            const double start = frame.pump_start_ms + frame.stage_start_ms[i];
            const double end = frame.pump_start_ms + (i + 1 < frame.stage_entries ?
                frame.stage_start_ms[i + 1] : frame.stage_end_ms);
            const int left = layout.left + (int)(fmin(span_ms, start) * layout.width / span_ms);
            const int right = layout.left + (int)(fmin(span_ms, end) * layout.width / span_ms);
            canvas.fillRect(left, layout.top, right > left ? right - left : 1,
                            layout.height, frame.inspected_stage_plus_one == i + 1 ?
                            rgb565(0x23506a) : background[i % 2 + 2]);
            if (frame.view != COFFEE_DISPLAY_BREW)
                canvas.fillRect(left, layout.footer_y, right > left ? right - left : 1, 4,
                    i % 2 ? rgb565(0x24a4e8) : rgb565(0x5bcbbb));
        }
        const int width = canvas.width() - 16;
        for (unsigned i = 0; frame.view == COFFEE_DISPLAY_BREW && i < frame.stage_count; ++i) {
            int left = i * width / frame.stage_count;
            int right = (i + 1) * width / frame.stage_count;
            canvas.fillRect(8 + left, layout.footer_y, right - left - 1, 4,
                i + 1 == frame.stage_entries ? rgb565(0x24a4e8) :
                i < frame.stage_entries ? rgb565(0x5bcbbb) : rgb565(0x526170));
            const double fraction = frame.value[COFFEE_DISPLAY_FIELD_stage_fraction];
            if (i + 1 == frame.stage_entries && isfinite(fraction))
                canvas.fillRect(8 + left, layout.footer_y, (int)((right - left - 1) *
                    fmax(0, fmin(1, fraction))), 4, rgb565(0x5bcbbb));
        }
    }
    coffee_display_ui_command_t command = {};
    command.opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    command.args[0] = frame.graph_mask;
    const double target = frame.value[COFFEE_DISPLAY_FIELD_recipe_temperature];
    command.args[1] = isfinite(target) ? (int16_t)(target * 10 + .5) : -32768;
    const uint32_t spans[] = {frame.span_ms ? frame.span_ms : 40000,
        frame.observed_ms, frame.bloom_start_ms, frame.bloom_end_ms};
    for (unsigned i = 0; i < 4; ++i) {
        int16_t *destination = i < 2 ? command.args + 2 + i * 2 :
            command.payload.graph_args + (i - 2) * 2;
        destination[0] = spans[i] & 65535; destination[1] = spans[i] >> 16;
    }
    // The full preinfusion band includes pressure acquisition and bloom.
    // Do not overlay the old bloom-only tint on these phase bands.
    command.payload.graph_args[4] = 0;
    command.payload.graph_args[5] = frame.pump_start_ms & 65535;
    command.payload.graph_args[6] = frame.pump_start_ms >> 16;
    command.payload.graph_args[7] = frame.pump_start_ms != 0;
    if (frame.stage_count || frame.view != COFFEE_DISPLAY_BREW)
        display_shot_plot(canvas, frame, layout);
    else display_ui_draw_task_graph(canvas, command, frame.graph);
    canvas.setFont(&fonts::Font0);
    const char *separator = landscape && total_width + (phase_count - 1) * 18 > canvas.width() - 16 ? ">" : " > ";
    const int separator_width = canvas.textWidth(separator);
    // The compact landscape legend uses a 6 px inset to retain the full
    // preheat and finishing names on its single row.
    int x = landscape && phase_count > 3 ? 6 : 8;
    int y = layout.footer_y - (landscape ? 0 : 12);
    bool first = true;
    for (unsigned i = 0; i < 4; ++i) {
        if (!labels[i][0]) continue;
        if (!first) {
            if (!landscape && x + separator_width + label_widths[i] > canvas.width() - 8) {
                x = 8;
                y += 12;
            }
            canvas.setTextColor(kTaskGraphMutedColor, kTaskGraphBackgroundColor);
            canvas.drawString(separator, x, y);
            x += separator_width;
        }
        canvas.setTextColor(foreground[i], kTaskGraphBackgroundColor);
        canvas.drawString(labels[i], x, y);
        x += label_widths[i];
        first = false;
    }
}

void display_extraction_windows(M5Canvas &canvas, const DisplayRenderState &state, bool edges) {
    coffee_display_graph_layout_t layout = {};
    if (!coffee_display_graph_layout_for_canvas(
            static_cast<uint16_t>(canvas.width()),
            static_cast<uint16_t>(canvas.height()), false, &layout)) return;
    const int left = layout.left, top = layout.top;
    const int width = layout.width, height = layout.height;
    const int64_t now = state.model.last_observed_us;
    const int64_t span = (state.machine.graph_count > 1 ? state.machine.graph_count - 1 : 1) * 1000000LL;
    const int64_t earliest = (now / 1000000) * 1000000 - span;
    for (unsigned i = 0; i < state.model.window_count; ++i) {
        const auto &window = state.model.windows[i];
        const int64_t start = window.start_us;
        const int64_t end = window.end_us ? window.end_us : now;
        if (start > now || end < earliest || end < start) continue;
        const int x1 = left + (int)(fmin(span, fmax(0, start - earliest)) * width / span);
        const int x2 = left + (int)(fmin(span, end - earliest) * width / span);
        if (!edges) {
            for (int y = top + 1; x2 > x1 && y < top + height; y += 16)
                canvas.drawLine(x1, y, x2, y, rgb565(0x263e36));
        } else {
            const uint16_t color = rgb565(0x5f9e85);
            if (start >= earliest) canvas.drawLine(x1, top, x1, top + height, color);
            if (window.end_us && window.complete) canvas.drawLine(x2, top, x2, top + height, color);
            if (i + 1 == state.model.window_count && x2 - x1 >= 64) {
                char label[24];
                snprintf(label, sizeof(label), "Extraction %ds", (int)((end - start) / 1000000));
                canvas.setFont(&fonts::Font0);
                canvas.setTextColor(color, kDisplayBackground);
                canvas.drawString(label, x1 + 5 < canvas.width() - 96 ? x1 + 5 : canvas.width() - 96, top + 3);
            }
        }
    }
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
            else if (frame.statistics.loaded &&
                    (frame.view == COFFEE_DISPLAY_STANDBY ||
                     frame.view == COFFEE_DISPLAY_READY) &&
                    !frame.value[COFFEE_DISPLAY_FIELD_steam] &&
                    !frame.value[COFFEE_DISPLAY_FIELD_cleaning] &&
                    !frame.value[COFFEE_DISPLAY_FIELD_flushing] &&
                    !frame.value[COFFEE_DISPLAY_FIELD_brew] &&
                    !frame.value[COFFEE_DISPLAY_FIELD_result])
                display_statistics_summary(canvas, frame);
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_LIVE_GRAPH) {
            display_live_graph(canvas, frame);
            continue;
        }
        if (command.opcode == COFFEE_DISPLAY_UI_READY_GRAPH || command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH) {
            if (command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH)
                display_extraction_windows(canvas, state, false);
            for (unsigned j = 0; j < machine.graph_count; ++j) {
                state.temperatures[j] = frame.graph_mask & 1 && machine.graph_tenths[j] != kNoGraphPoint ?
                    machine.graph_tenths[j] / 10.0 : NAN;
                state.heaters[j] = frame.graph_mask & 2 && machine.heater_graph_percent[j] != kNoGraphPoint ?
                    machine.heater_graph_percent[j] : NAN;
            }
            coffee_temperature_graph_emit(state.temperatures, machine.graph_count, state.heaters,
                machine.graph_count, frame.graph_mask & 1 ? machine.effective_target_temperature_c : NAN,
                canvas.width(), canvas.height(), display_ready_emit, &canvas);
            if (command.opcode == COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH)
                display_extraction_windows(canvas, state, true);
            continue;
        }
        display_resolve_command(command, frame);
        display_ui_apply(canvas, command, graph);
    }
}
