

void heater_prune(TelemetryState *state, uint64_t now) {
    while (state->heater_count != 0 &&
           now - state->heater_times[state->heater_head] > 5000000ULL) {
        if (state->heater_values[state->heater_head] && state->heater_on != 0) {
            --state->heater_on;
        }
        state->heater_head = (state->heater_head + 1U) % 1024U;
        --state->heater_count;
    }
}

void heater_add(TelemetryState *state, uint64_t at, bool active) {
    if (state->heater_count == 1024) {
        if (state->heater_values[state->heater_head] && state->heater_on != 0) {
            --state->heater_on;
        }
        state->heater_head = (state->heater_head + 1U) % 1024U;
        --state->heater_count;
    }
    size_t index = (state->heater_head + state->heater_count) % 1024U;
    state->heater_times[index] = at;
    state->heater_values[index] = active;
    ++state->heater_count;
    if (active) {
        ++state->heater_on;
    }
}

void graph_reset(TelemetryState *state) {
    for (uint8_t i = 0; i < COFFEE_GRAPH_POINTS; ++i) {
        state->graph[i] = kNoGraphPoint;
        state->heater_graph[i] = kNoGraphPoint;
        state->graph_timestamps_us[i] = 0;
    }
    state->graph_count = 0;
    state->graph_at_us = 0;
    if (++state->graph_epoch == 0) state->graph_epoch = 1;
}

void graph_add(TelemetryState *state, int16_t value, int16_t heater,
               uint64_t at_us) {
    if (state->graph_count < COFFEE_GRAPH_POINTS) {
        const uint8_t index = state->graph_count++;
        state->graph[index] = value;
        state->heater_graph[index] = heater;
        state->graph_timestamps_us[index] = at_us;
    } else {
        memmove(state->graph, state->graph + 1,
                (COFFEE_GRAPH_POINTS - 1) * sizeof(state->graph[0]));
        state->graph[COFFEE_GRAPH_POINTS - 1] = value;
        memmove(state->heater_graph, state->heater_graph + 1,
                (COFFEE_GRAPH_POINTS - 1) * sizeof(state->heater_graph[0]));
        state->heater_graph[COFFEE_GRAPH_POINTS - 1] = heater;
        memmove(state->graph_timestamps_us, state->graph_timestamps_us + 1,
                (COFFEE_GRAPH_POINTS - 1) * sizeof(state->graph_timestamps_us[0]));
        state->graph_timestamps_us[COFFEE_GRAPH_POINTS - 1] = at_us;
    }
    if (++state->graph_sequence == 0) {
        if (++state->graph_epoch == 0) state->graph_epoch = 1;
        state->graph_sequence = 1;
    }
    state->graph_at_us = at_us;
}

int32_t thermal_milli(float value, bool *valid) {
    if (valid == nullptr || !isfinite(value) || value < -1000000.0f ||
        value > 1000000.0f) {
        if (valid != nullptr) *valid = false;
        return 0;
    }
    *valid = true;
    return static_cast<int32_t>(lrintf(value * 1000.0f));
}

void sample_shot_thermal_context(TelemetryState *state, uint64_t now,
                                 float display_offset_c) {
    if (state == nullptr || now == 0) return;

    coffee_shot_thermal_observation_t observation = {};
    observation.at_us = now;
    coffee_shot_thermal_sample_t &sample = observation.sample;
    bool raw_valid = false;
    sample.sensor_temperature_milli_c =
        thermal_milli(state->sensor_c, &raw_valid);
    bool offset_valid = false;
    sample.display_offset_milli_c = thermal_milli(
        display_offset_c, &offset_valid);
    const uint64_t sensor_rx_us = state->brew_input.sensor_rx_us;
    const bool sensor_fresh = sensor_rx_us != 0 && sensor_rx_us <= now &&
        now - sensor_rx_us <= static_cast<uint64_t>(kFreshMs) * 1000ULL;
    sample.sensor_temperature_valid = raw_valid && sensor_fresh ? 1U : 0U;
    sample.display_offset_valid = offset_valid ? 1U : 0U;

    coffee_brew_runtime_status(&state->thermal_brew_status);
    const coffee_brew_status_t &brew = state->thermal_brew_status;
    if (brew.engaged && brew.control_mode == 1U &&
        brew.brew_override_enabled && isfinite(brew.total_demand) &&
        brew.total_demand >= 0.0f && brew.total_demand <= 1.0f) {
        sample.heater_request_permille = static_cast<int32_t>(
            lrintf(brew.total_demand * 1000.0f));
        sample.heater_request_valid = 1;
        sample.heater_owner_id = COFFEE_BREW_OWNER_ID;
    }
    const uint64_t heater_window_start_us = now > 1000000ULL ?
        now - 1000000ULL : 0;
    uint32_t heater_window_count = 0;
    uint32_t heater_window_on = 0;
    uint64_t heater_window_last_us = 0;
    for (size_t i = 0; i < state->heater_count; ++i) {
        const size_t slot = (state->heater_head + i) % 1024U;
        const uint64_t sample_us = state->heater_times[slot];
        if (sample_us < heater_window_start_us || sample_us > now) continue;
        ++heater_window_count;
        if (state->heater_values[slot]) ++heater_window_on;
        if (sample_us > heater_window_last_us)
            heater_window_last_us = sample_us;
    }
    if (heater_window_count != 0 && heater_window_last_us != 0 &&
        now - heater_window_last_us <= 1000000ULL) {
        sample.heater_actual_permille = static_cast<int32_t>(
            (heater_window_on * 1000U) / heater_window_count);
        sample.heater_actual_valid = 1;
    }

    state->brew_input.heater_actual_rx_us =
        sample.heater_actual_valid ? heater_window_last_us : 0;
    state->brew_input.heater_actual_permille =
        sample.heater_actual_valid ?
            static_cast<uint16_t>(sample.heater_actual_permille) : 0U;
    state->brew_input.heater_actual_valid = sample.heater_actual_valid;

    if (brew.brew_path_owner_active)
        sample.path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
    sample.pump_on = brew.brew_path_pump_on ? 1U : 0U;
    sample.valve_on = brew.brew_path_valve_on ? 1U : 0U;

    bool output_flow_valid = false;
    bool request_pending = false;
    int32_t reported_output_flow_cg_s = 0;
    uint64_t reported_output_flow_at_us = 0;
    portENTER_CRITICAL(&s_lock);
    coffee_pump_view(&s_pump_strength, nullptr, nullptr, nullptr, &state->thermal_flow);
    request_pending = s_recipes.recording_pending;
    output_flow_valid = s_brew_observations.recent_output_flow_locked(
        now, &reported_output_flow_cg_s, &reported_output_flow_at_us);
    portEXIT_CRITICAL(&s_lock);
    if (output_flow_valid) {
        sample.reported_output_flow_valid = 1;
        sample.reported_output_flow_cg_s = reported_output_flow_cg_s;
        sample.reported_output_flow_at_us = reported_output_flow_at_us;
        sample.reported_output_flow_source =
            COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED;
    }
    state->brew_input.reported_output_flow_rx_us =
        sample.reported_output_flow_valid ?
            sample.reported_output_flow_at_us : 0;
    state->brew_input.reported_output_flow_cg_s =
        sample.reported_output_flow_valid ?
            sample.reported_output_flow_cg_s : 0;
    state->brew_input.reported_output_flow_valid =
        sample.reported_output_flow_valid;
    if (sample.pump_on && sample.valve_on &&
        state->thermal_flow.state == COFFEE_PUMP_FLOW_TRACKING &&
        isfinite(state->thermal_flow.predicted_flow_g_s) &&
        state->thermal_flow.last_sample_us != 0 &&
        state->thermal_flow.last_sample_us <= now &&
        now - state->thermal_flow.last_sample_us <=
            COFFEE_PUMP_FLOW_MAX_SAMPLE_AGE_US) {
        bool inlet_valid = false;
        sample.pump_inlet_estimate_milli_g_s = thermal_milli(
            state->thermal_flow.predicted_flow_g_s, &inlet_valid);
        sample.pump_inlet_estimate_valid = inlet_valid ? 1U : 0U;
        sample.pump_inlet_estimate_at_us = state->thermal_flow.last_sample_us;
        if (inlet_valid)
            sample.pump_inlet_estimate_source =
                COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL;
    }
    state->brew_input.pump_model_flow_rx_us =
        sample.pump_inlet_estimate_valid ?
            sample.pump_inlet_estimate_at_us : 0;
    state->brew_input.pump_model_flow_milli_g_s =
        sample.pump_inlet_estimate_valid ?
            sample.pump_inlet_estimate_milli_g_s : 0;
    state->brew_input.pump_model_flow_valid =
        sample.pump_inlet_estimate_valid;
    uint64_t cup_onset_us = 0;
    const bool cup_onset = state->shot_recorder.thermal_cup_onset(
        &cup_onset_us) && now >= cup_onset_us;
    if (!sample.pump_on || !sample.valve_on) {
        sample.water_load_valid = 1;
        sample.water_load_milli_g_s = 0;
    } else if ((state->shot_recorder.thermal_recording_active() ||
        request_pending) && !cup_onset) {
        sample.water_load_valid = 1;
        sample.water_load_milli_g_s = 1300;
        sample.water_load_source = COFFEE_SHOT_WATER_LOAD_INITIAL_1P3_G_S;
    } else if (cup_onset && sample.reported_output_flow_valid &&
        sample.reported_output_flow_at_us >= cup_onset_us &&
        sample.reported_output_flow_cg_s >= 0 &&
        sample.reported_output_flow_cg_s <= INT32_MAX / 10) {
        sample.water_load_valid = 1;
        sample.water_load_milli_g_s =
            sample.reported_output_flow_cg_s * 10;
        sample.water_load_source = COFFEE_SHOT_WATER_LOAD_REPORTED_OUTPUT;
    }
    if (state->thermal_last_sample_us != 0 &&
        now >= state->thermal_last_sample_us &&
        now - state->thermal_last_sample_us < 1000000ULL) return;
    state->thermal_last_sample_us = now;
    state->shot_recorder.thermal_observation(observation);
}

void telemetry_publish_shot_timer(TelemetryState *state,
        coffee_machine_snapshot_t *snapshot, uint64_t now) {
    if (state == nullptr || snapshot == nullptr) return;
    if (state->cleaning.active) {
        snapshot->timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    } else if (snapshot->sample_age_ms <= kFreshMs && state->powered) {
        const uint64_t start_us = state->native_shot_timer_owned ?
            state->native_shot_start_us : state->shot_started_us;
        if (start_us != 0 && now >= start_us) {
            snapshot->timer_state = COFFEE_MACHINE_TIMER_SHOT;
            snapshot->timer_seconds = static_cast<uint32_t>(
                (now - start_us) / 1000000ULL);
        } else if (state->last_shot_ms != 0) {
            snapshot->timer_state = COFFEE_MACHINE_TIMER_LAST_SHOT;
            snapshot->timer_seconds = state->last_shot_ms / 1000U;
        } else {
            snapshot->timer_state = coffee_machine_temperature_state(
                snapshot->temperature_c, snapshot->effective_target_temperature_c);
        }
    }
}
