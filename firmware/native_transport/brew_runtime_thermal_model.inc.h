static void status_write_begin(void) {
    __atomic_add_fetch(&s_status_sequence, 1U, __ATOMIC_RELEASE);
}

static void status_write_end(void) {
    s_status.sequence = __atomic_add_fetch(&s_status_sequence, 1U,
                                           __ATOMIC_RELEASE);
}

static void set_reason(const char *reason, brew_phase_t phase) {
    status_write_begin();
    s_status.phase = (uint8_t)phase;
    coffee_text_copy(s_status.reason, sizeof(s_status.reason), reason);
    status_write_end();
}

static void record_last_stop(const char *reason, uint64_t stop_us) {
    if (s_request_us == 0 && !s_shot_active) return;
    coffee_brew_last_stop_t last_stop = {0};
    coffee_text_copy(last_stop.reason, sizeof(last_stop.reason),
        reason == NULL ? "unknown" : reason);
    last_stop.monotonic_us = stop_us;
    last_stop.requested_monotonic_us = s_thermal_model.request_us != 0 ?
        s_thermal_model.request_us : s_request_us;
    last_stop.recorder_started = s_recorder_started ? 1U : 0U;
    last_stop.first_pump_on_us = s_first_pump_on_us;
    portENTER_CRITICAL(&s_identity_mux);
    s_last_stop = last_stop;
    portEXIT_CRITICAL(&s_identity_mux);
}

static void publish_path_output(bool bloom_active) {
    const bool owner_active = s_output_claimed && !s_cleaning_handoff_done;
    const bool path_on = owner_active && s_path_on;
    status_write_begin();
    s_status.brew_path_owner_active = owner_active ? 1U : 0U;
    s_status.brew_path_pump_on = path_on && !bloom_active ? 1U : 0U;
    s_status.brew_path_valve_on = path_on ? 1U : 0U;
    s_status.brew_path_flushing = path_on && s_flush_active ? 1U : 0U;
    status_write_end();
}

static float thermal_clamp(float value, float minimum, float maximum) {
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

static void thermal_model_select_parameters(thermal_model_state_t *model,
        const coffee_temperature_learning_control_state_t *learned) {
    if (model == NULL) return;
    model->heater_delay_us = THERMAL_HEATER_DELAY_SEED_US;
    model->heater_tau_us = THERMAL_HEATER_TAU_SEED_US;
    model->water_delay_us = THERMAL_WATER_DELAY_SEED_US;
    model->water_tau_us = THERMAL_WATER_TAU_SEED_US;
    model->gain_c_s = THERMAL_HEATER_GAIN_C_S;
    model->params_initialized = 1U;
    model->params_learned = 0U;
    if (learned != NULL && learned->thermal_model_available &&
        learned->heater_delay_ms <= 30000U &&
        learned->heater_gain_micro_c_s != 0U) {
        model->heater_delay_us = learned->heater_delay_ms * 1000U;
        model->gain_c_s =
            (float)learned->heater_gain_micro_c_s / 1000000.0f;
        model->params_learned = 1U;
    }
}

static void thermal_model_request(thermal_model_state_t *model,
                                  const coffee_brew_request_snapshot_t *request,
                                  const coffee_temperature_learning_control_state_t *learned,
                                  float display_offset_c,
                                  float configured_flow_g_s,
                                  bool shot_active) {
    if (model == NULL || request == NULL || !request->valid) {
        if (model != NULL && !shot_active) {
            model->request_active = 0;
            model->loading_active = 0;
            model->request_us = 0;
            model->admission_us = 0;
            model->normal_brew_start_us = 0;
            model->planned_end_us = 0;
            model->horizon_latched = 0;
            model->projection_valid = 0;
            model->request_recipe_id[0] = '\0';
        }
        return;
    }
    if (!model->request_active ||
        strcmp(model->request_recipe_id, request->shot_id) != 0) {
        model->projection_valid = 0;
        model->request_active = 1;
        model->loading_active = 0;
        model->request_us = request->requested_us;
        model->admission_us = request->admission_us;
        model->normal_brew_start_us = 0;
        model->planned_end_us = 0;
        thermal_model_select_parameters(model, learned);
        model->recipe_revision = request->recipe_revision;
        model->target_raw_c = request->target_temperature_c > 0.0f &&
            isfinite(request->target_temperature_c) ?
                request->target_temperature_c + display_offset_c :
                s_config.target_temperature_c + s_config.e_c;
        model->target_output_g = request->target_output_g;
        model->target_time_s = request->target_time_s;
        model->preinfusion_bloom_s = request->bloom_duration_s;
        model->planned_water_g_s = isfinite(configured_flow_g_s) &&
            configured_flow_g_s > 0.0f ? configured_flow_g_s : 1.3f;
        model->preinfusion_enabled = request->preinfusion_enabled;
        coffee_text_copy(model->request_recipe_id,
            sizeof(model->request_recipe_id), request->shot_id);
        model->horizon_latched = 0;
    } else {
        if (request->admission_us > model->admission_us) {
            model->admission_us = request->admission_us;
            model->projection_valid = 0;
        }
        model->loading_active = model->admission_us != 0 && !shot_active;
        model->target_raw_c = request->target_temperature_c > 0.0f &&
            isfinite(request->target_temperature_c) ?
                request->target_temperature_c + display_offset_c :
                s_config.target_temperature_c + s_config.e_c;
    }
}

static void thermal_model_update(thermal_model_state_t *model,
                                 const coffee_brew_input_t *input,
                                 const coffee_brew_runtime_snapshot_t *snapshot,
                                 bool bloom_active) {
    if (model == NULL || input == NULL || snapshot == NULL ||
        input->now_us == 0 || input->sensor_rx_us == 0 ||
        input->sensor_rx_us > input->now_us ||
        input->now_us - input->sensor_rx_us > THERMAL_MAX_INPUT_AGE_US ||
        !isfinite(input->sensor_temperature_c)) return;
    if (!model->params_initialized) {
        thermal_model_select_parameters(model,
            &snapshot->temperature_learning);
    }
    const bool request_owner_active = s_shot_active || model->loading_active;
    thermal_model_request(model,
        request_owner_active ? &snapshot->native_request : NULL,
        &snapshot->temperature_learning, s_config.e_c,
        s_config.flow_ml_s,
        s_shot_active != 0);
    const bool owner = s_output_claimed && !s_cleaning_handoff_done;
    const bool native_path = owner && s_path_on;
    const bool pump_on = owner ? (native_path && !bloom_active) :
        (input->pump != 0 && input->valve != 0);
    const bool valve_on = owner ? native_path : input->valve != 0;
    const bool heater_valid = input->heater_actual_valid &&
        input->heater_actual_rx_us != 0 &&
        input->heater_actual_rx_us <= input->now_us &&
        input->now_us - input->heater_actual_rx_us <= THERMAL_MAX_INPUT_AGE_US;
    float heater_duty = heater_valid ?
        (float)input->heater_actual_permille / 1000.0f : THERMAL_IDLE_DUTY;
    bool water_valid = !pump_on || !valve_on;
    float water_g_s = 0.0f;
    if (pump_on && valve_on) {
        const bool cup_onset = snapshot->shot_live.has_cup_onset &&
            snapshot->shot_live.cup_onset_us != 0 &&
            input->now_us >= snapshot->shot_live.cup_onset_us;
        const bool reported_fresh = input->reported_output_flow_valid &&
            input->reported_output_flow_rx_us != 0 &&
            input->reported_output_flow_rx_us <= input->now_us &&
            input->now_us - input->reported_output_flow_rx_us <=
                THERMAL_MAX_INPUT_AGE_US &&
            input->reported_output_flow_cg_s >= 0;
        const bool pump_model_fresh = input->pump_model_flow_valid &&
            input->pump_model_flow_rx_us != 0 &&
            input->pump_model_flow_rx_us <= input->now_us &&
            input->now_us - input->pump_model_flow_rx_us <=
                THERMAL_MAX_INPUT_AGE_US &&
            input->pump_model_flow_milli_g_s >= 0;
        if (!cup_onset) {
            water_g_s = 1.3f;
            water_valid = true;
        } else if (reported_fresh) {
            water_g_s = (float)input->reported_output_flow_cg_s / 100.0f;
            water_valid = isfinite(water_g_s) && water_g_s >= 0.0f;
        } else if (pump_model_fresh) {
            water_g_s = (float)input->pump_model_flow_milli_g_s / 1000.0f;
            water_valid = isfinite(water_g_s) && water_g_s >= 0.0f;
        } else {
            water_g_s = 1.3f;
            water_valid = true;
        }
    }
    if (pump_on && valve_on && water_valid && water_g_s > 0.0f)
        model->planned_water_g_s = water_g_s;
    coffee_thermal_update(model, input->now_us, input->sensor_rx_us,
        input->sensor_temperature_c, heater_duty, water_g_s, heater_valid, water_valid);
    model->loading_active = model->request_active && model->admission_us != 0 &&
        !s_shot_active;
    const uint64_t normal_start = snapshot->native_request.preinfusion_enabled ?
        snapshot->shot_live.preinfusion.normal_brew_start_us : s_shot_start_us;
    if (s_shot_active && normal_start != 0 &&
        model->normal_brew_start_us == 0) {
        model->projection_valid = 0;
        model->normal_brew_start_us = normal_start;
        if (!model->horizon_latched && model->target_time_s > 0.0f)
            model->planned_end_us = normal_start +
                (uint64_t)(model->target_time_s * 1000000.0f);
    }
    if (s_shot_active && snapshot->native_request.flow_ramp_complete &&
        snapshot->native_request.flow_ramp_complete_us != 0 &&
        !model->horizon_latched &&
        snapshot->native_request.target_flow_g_s > 0.0f &&
        isfinite(snapshot->native_request.target_flow_g_s)) {
        float output_g = snapshot->shot_live.has_last_weight_delta &&
            snapshot->shot_live.last_weight_delta_cg > 0 ?
            (float)snapshot->shot_live.last_weight_delta_cg / 100.0f : 0.0f;
        float remaining = model->target_output_g - output_g;
        if (remaining < 0.0f) remaining = 0.0f;
        model->planned_end_us = snapshot->native_request.flow_ramp_complete_us +
            (uint64_t)(remaining /
                snapshot->native_request.target_flow_g_s * 1000000.0f);
        model->horizon_latched = 1;
        model->projection_valid = 0;
    }
}

static uint64_t thermal_bloom_end_us(
    const coffee_shot_live_summary_t *live, float bloom_duration_s) {
    if (live == NULL || !live->preinfusion.has_bloom_start_us ||
        live->preinfusion.bloom_start_us == 0) return 0;
    if (live->preinfusion.has_bloom_end_us &&
        live->preinfusion.bloom_end_us != 0)
        return live->preinfusion.bloom_end_us;
    if (!isfinite(bloom_duration_s) || bloom_duration_s <= 0.0f) return 0;
    const uint64_t duration_us = (uint64_t)(bloom_duration_s * 1000000.0f);
    return UINT64_MAX - live->preinfusion.bloom_start_us < duration_us ?
        UINT64_MAX : live->preinfusion.bloom_start_us + duration_us;
}

static float thermal_project_at_heater_delay(
    thermal_model_state_t *model, uint64_t now_us,
    uint64_t bloom_start_us, uint64_t bloom_end_us) {
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    if (model && model->initialized && now_us &&
        (!model->projection_valid || now_us >= model->projection_valid_until_us))
        ++s_thermal_projection_calculations;
#endif
    return coffee_thermal_project(model, now_us, bloom_start_us, bloom_end_us);
}
