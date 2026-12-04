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

static void thermal_history_push(thermal_model_state_t *model, uint64_t at_us,
                                 float heater_duty, float water_g_s,
                                 bool heater_valid, bool water_valid) {
    if (model == NULL || at_us == 0 ||
        (model->history_count != 0 &&
         at_us <= model->history[(model->history_head +
             model->history_count - 1U) % THERMAL_HISTORY_CAPACITY].at_us))
        return;
    uint16_t index;
    if (model->history_count < THERMAL_HISTORY_CAPACITY) {
        index = (uint16_t)((model->history_head + model->history_count) %
            THERMAL_HISTORY_CAPACITY);
        ++model->history_count;
    } else {
        index = model->history_head;
        model->history_head = (uint16_t)((model->history_head + 1U) %
            THERMAL_HISTORY_CAPACITY);
    }
    thermal_history_slot_t *slot = &model->history[index];
    slot->at_us = at_us;
    slot->heater_permille = (uint16_t)lrintf(
        thermal_clamp(heater_duty, 0.0f, 1.0f) * 1000.0f);
    slot->water_mg_s = (uint16_t)lrintf(
        thermal_clamp(water_g_s, 0.0f, 65.535f) * 1000.0f);
    slot->heater_valid = heater_valid ? 1U : 0U;
    slot->water_valid = water_valid ? 1U : 0U;
}

static void thermal_history_sample(thermal_model_state_t *model,
                                   uint64_t at_us, float heater_duty,
                                   float water_g_s, bool heater_valid,
                                   bool water_valid) {
    if (model == NULL || at_us == 0) return;
    if (model->history_count == 0) {
        thermal_history_push(model, at_us, heater_duty, water_g_s,
            heater_valid, water_valid);
        model->history_next_us = at_us + THERMAL_HISTORY_STEP_US;
        return;
    }
    if (model->history_next_us == 0)
        model->history_next_us = model->history[
            (model->history_head + model->history_count - 1U) %
                THERMAL_HISTORY_CAPACITY].at_us + THERMAL_HISTORY_STEP_US;
    while (at_us >= model->history_next_us) {
        thermal_history_push(model, model->history_next_us, heater_duty,
            water_g_s, heater_valid, water_valid);
        model->history_next_us += THERMAL_HISTORY_STEP_US;
    }
}

static bool thermal_history_value(const thermal_model_state_t *model,
                                  uint64_t at_us, bool heater,
                                  float fallback, float *value) {
    if (model == NULL || value == NULL || model->history_count == 0)
        return false;
    const thermal_history_slot_t *first = &model->history[model->history_head];
    const bool first_valid = heater ? first->heater_valid : first->water_valid;
    if (at_us <= first->at_us) {
        *value = first_valid ? (heater ? first->heater_permille / 1000.0f :
            first->water_mg_s / 1000.0f) : fallback;
        return first_valid != 0;
    }
    uint16_t low = 1U;
    uint16_t high = model->history_count;
    while (low < high) {
        const uint16_t middle = (uint16_t)(low + (high - low) / 2U);
        const thermal_history_slot_t *slot = &model->history[
            (model->history_head + middle) % THERMAL_HISTORY_CAPACITY];
        if (slot->at_us < at_us) low = (uint16_t)(middle + 1U);
        else high = middle;
    }
    const uint16_t upper_offset = low < model->history_count ? low :
        (uint16_t)(model->history_count - 1U);
    const uint16_t lower_offset = upper_offset == 0 ? 0 :
        (uint16_t)(upper_offset - 1U);
    const thermal_history_slot_t *previous = &model->history[
        (model->history_head + lower_offset) % THERMAL_HISTORY_CAPACITY];
    const thermal_history_slot_t *next = &model->history[
        (model->history_head + upper_offset) % THERMAL_HISTORY_CAPACITY];
    if (at_us >= next->at_us) previous = next;
    if (previous == next) {
        const bool valid = heater ? previous->heater_valid :
            previous->water_valid;
        *value = valid ? (heater ? previous->heater_permille / 1000.0f :
            previous->water_mg_s / 1000.0f) : fallback;
        return valid != 0;
    }
    const bool previous_valid = heater ? previous->heater_valid :
        previous->water_valid;
    const bool next_valid = heater ? next->heater_valid : next->water_valid;
    if (!previous_valid || !next_valid || next->at_us <= previous->at_us) {
        *value = fallback;
        return false;
    }
    const float before = heater ? previous->heater_permille / 1000.0f :
        previous->water_mg_s / 1000.0f;
    const float after = heater ? next->heater_permille / 1000.0f :
        next->water_mg_s / 1000.0f;
    const float fraction = (float)(at_us - previous->at_us) /
        (float)(next->at_us - previous->at_us);
    *value = before + (after - before) * fraction;
    return true;
}

/* Predicted idle off-now coast peak. The
 * delayed input queue is integrated over its learned delay; after that, the
 * existing first-order heater lag is integrated analytically only until it
 * returns to the idle-loss duty. This never touches the shot projection cache. */
static bool thermal_off_now_coast_peak(const thermal_model_state_t *model,
                                       uint64_t now_us, float *peak_c,
                                       float *delay_end_c) {
    if (model == NULL || peak_c == NULL || !model->initialized ||
        !model->params_initialized || now_us == 0 ||
        model->heater_delay_us > 30000000U || model->heater_tau_us == 0 ||
        !isfinite(model->raw_temperature_c) ||
        !isfinite(model->heater_lag) || !isfinite(model->gain_c_s) ||
        model->gain_c_s <= 0.0f || model->history_count == 0) return false;
    const thermal_history_slot_t *first =
        &model->history[model->history_head];
    const thermal_history_slot_t *last = &model->history[
        (model->history_head + model->history_count - 1U) %
            THERMAL_HISTORY_CAPACITY];
    if (now_us < model->heater_delay_us ||
        first->at_us > now_us - model->heater_delay_us ||
        now_us < last->at_us || now_us - last->at_us >
            2U * THERMAL_HISTORY_STEP_US) return false;

    float temperature = model->raw_temperature_c;
    float peak = temperature;
    float heater_lag = model->heater_lag;
    const uint32_t steps = (model->heater_delay_us +
        THERMAL_HISTORY_STEP_US - 1U) / THERMAL_HISTORY_STEP_US;
    uint64_t elapsed_us = 0;
    for (uint32_t i = 1; i <= steps; ++i) {
        const uint64_t next_elapsed = i == steps ? model->heater_delay_us :
            (uint64_t)i * THERMAL_HISTORY_STEP_US;
        const uint64_t delayed_at = now_us + next_elapsed -
            model->heater_delay_us;
        float delayed_heater = 0.0f;
        if (!thermal_history_value(model, delayed_at, true, 0.0f,
                                   &delayed_heater)) return false;
        const uint64_t dt_us = next_elapsed - elapsed_us;
        const float dt = (float)dt_us / 1000000.0f;
        const float a = expf(-(float)dt_us /
            (float)model->heater_tau_us);
        heater_lag = a * heater_lag + (1.0f - a) * delayed_heater;
        temperature += model->gain_c_s *
            (heater_lag - THERMAL_IDLE_DUTY) * dt;
        if (!isfinite(temperature) || !isfinite(heater_lag)) return false;
        if (temperature > peak) peak = temperature;
        elapsed_us = next_elapsed;
    }
    if (delay_end_c != NULL) *delay_end_c = temperature;
    if (heater_lag > THERMAL_IDLE_DUTY) {
        const float ratio = heater_lag / THERMAL_IDLE_DUTY;
        const float tau_s = (float)model->heater_tau_us / 1000000.0f;
        const float tail_c = model->gain_c_s * tau_s *
            (heater_lag - THERMAL_IDLE_DUTY -
             THERMAL_IDLE_DUTY * logf(ratio));
        const float tail_peak = temperature + tail_c;
        if (!isfinite(tail_peak)) return false;
        if (tail_peak > peak) peak = tail_peak;
    }
    *peak_c = peak;
    return isfinite(peak);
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
    if (!model->initialized) {
        model->raw_temperature_c = input->sensor_temperature_c;
        model->heater_lag = heater_duty;
        model->water_lag_g_s = water_g_s;
        model->initial_heater_duty = heater_duty;
        model->initial_water_g_s = water_g_s;
        model->last_update_us = input->now_us;
        model->last_sensor_rx_us = input->sensor_rx_us;
        model->history_next_us = input->now_us + THERMAL_HISTORY_STEP_US;
        model->initialized = 1;
        thermal_history_sample(model, input->now_us, heater_duty, water_g_s,
            heater_valid, water_valid);
    } else if (input->now_us > model->last_update_us) {
        const uint64_t elapsed_us = input->now_us - model->last_update_us;
        if (elapsed_us > THERMAL_MAX_INPUT_AGE_US) {
            model->last_update_us = input->now_us;
            model->raw_temperature_c = input->sensor_temperature_c;
            model->heater_lag = heater_duty;
            model->water_lag_g_s = water_g_s;
            model->initial_heater_duty = heater_duty;
            model->initial_water_g_s = water_g_s;
            model->last_sensor_rx_us = input->sensor_rx_us;
            model->history_head = 0;
            model->history_count = 0;
            model->history_next_us = input->now_us +
                THERMAL_HISTORY_STEP_US;
            model->projection_valid = 0;
            thermal_history_sample(model, input->now_us, heater_duty,
                water_g_s, heater_valid, water_valid);
        } else {
            uint64_t cursor_us = model->last_update_us;
            while (cursor_us < input->now_us) {
                uint64_t step_us = input->now_us - cursor_us;
                if (step_us > THERMAL_HISTORY_STEP_US)
                    step_us = THERMAL_HISTORY_STEP_US;
                const uint64_t next_us = cursor_us + step_us;
                const uint64_t heater_at = next_us > model->heater_delay_us ?
                    next_us - model->heater_delay_us : 0;
                const uint64_t water_at = next_us > model->water_delay_us ?
                    next_us - model->water_delay_us : 0;
                float delayed_heater = model->initial_heater_duty;
                float delayed_water = model->initial_water_g_s;
                (void)thermal_history_value(model, heater_at, true,
                    model->initial_heater_duty, &delayed_heater);
                (void)thermal_history_value(model, water_at, false,
                    0.0f, &delayed_water);
                const float dt = (float)step_us / 1000000.0f;
                const float heater_a = expf(-dt * 1000000.0f /
                    (float)model->heater_tau_us);
                const float water_a = expf(-dt * 1000000.0f /
                    (float)model->water_tau_us);
                model->heater_lag = heater_a * model->heater_lag +
                    (1.0f - heater_a) * delayed_heater;
                model->water_lag_g_s = water_a * model->water_lag_g_s +
                    (1.0f - water_a) * delayed_water;
                const float cooling_a = expf(-4.18f /
                    THERMAL_CAPACITY_J_K * model->water_lag_g_s * dt);
                const float heat_term = model->gain_c_s *
                    (model->heater_lag - THERMAL_IDLE_DUTY) * dt;
                model->raw_temperature_c = THERMAL_INLET_C +
                    (model->raw_temperature_c - THERMAL_INLET_C) *
                        cooling_a + heat_term;
                cursor_us = next_us;
            }
            model->last_update_us = input->now_us;
            thermal_history_sample(model, input->now_us, heater_duty,
                water_g_s, heater_valid, water_valid);
        }
    }
    if (input->sensor_rx_us > model->last_sensor_rx_us) {
        model->raw_temperature_c = input->sensor_temperature_c;
        model->last_sensor_rx_us = input->sensor_rx_us;
    }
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

static float thermal_planned_water(const thermal_model_state_t *model,
                                   uint64_t at_us, bool loading_assumption,
                                   uint64_t bloom_start_us,
                                   uint64_t bloom_end_us) {
    if (model == NULL || !model->request_active) return 0.0f;
    if (bloom_start_us != 0 && at_us >= bloom_start_us &&
        (bloom_end_us == 0 || at_us < bloom_end_us)) return 0.0f;
    const float planned = model->planned_water_g_s > 0.0f ?
        model->planned_water_g_s : 1.3f;
    if (loading_assumption && model->loading_active) return planned;
    if (model->normal_brew_start_us == 0)
        return model->loading_active || model->preinfusion_enabled ? planned : 0.0f;
    if (at_us < model->normal_brew_start_us ||
        (model->planned_end_us != 0 && at_us >= model->planned_end_us))
        return 0.0f;
    return planned;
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
    if (model == NULL || !model->initialized || now_us == 0) return NAN;
    if (model->projection_valid &&
        now_us < model->projection_valid_until_us)
        return model->projected_temperature_c +
            model->projection_sensitivity *
                (model->raw_temperature_c -
                 model->projection_base_temperature_c);
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    ++s_thermal_projection_calculations;
#endif
    const uint32_t horizon_us = model->heater_delay_us;
    const uint32_t step_limit = (horizon_us + 99999U) / 100000U;
    float temperature = model->raw_temperature_c;
    float sensitivity = 1.0f;
    float heater_lag = model->heater_lag;
    float water_lag = model->water_lag_g_s;
    for (uint32_t i = 1; i <= step_limit; ++i) {
        const uint64_t elapsed_us = i == step_limit ? horizon_us :
            (uint64_t)i * 100000ULL;
        const uint64_t at_us = now_us + elapsed_us;
        const uint64_t heater_at = at_us > model->heater_delay_us ?
            at_us - model->heater_delay_us : 0;
        const uint64_t water_at = at_us > model->water_delay_us ?
            at_us - model->water_delay_us : 0;
        float delayed_heater = model->initial_heater_duty;
        float delayed_water = 0.0f;
        (void)thermal_history_value(model, heater_at, true,
            model->initial_heater_duty, &delayed_heater);
        if (water_at <= now_us) {
            (void)thermal_history_value(model, water_at, false, 0.0f,
                &delayed_water);
        } else {
            delayed_water = thermal_planned_water(model, water_at, true,
                bloom_start_us, bloom_end_us);
        }
        const uint64_t previous_elapsed = (uint64_t)(i - 1U) * 100000ULL;
        const uint64_t dt_us = elapsed_us - previous_elapsed;
        const float dt = (float)dt_us / 1000000.0f;
        const float heater_a = expf(-dt * 1000000.0f /
            (float)model->heater_tau_us);
        const float water_a = expf(-dt * 1000000.0f /
            (float)model->water_tau_us);
        heater_lag = heater_a * heater_lag + (1.0f - heater_a) * delayed_heater;
        water_lag = water_a * water_lag + (1.0f - water_a) * delayed_water;
        const float cooling_a = expf(-4.18f / THERMAL_CAPACITY_J_K *
            water_lag * dt);
        sensitivity *= cooling_a;
        temperature = THERMAL_INLET_C +
            (temperature - THERMAL_INLET_C) * cooling_a +
            model->gain_c_s * (heater_lag - THERMAL_IDLE_DUTY) * dt;
    }
    model->projected_temperature_c = temperature;
    model->projection_base_temperature_c = model->raw_temperature_c;
    model->projection_sensitivity = sensitivity;
    model->projection_valid = 1U;
    model->projection_valid_until_us = now_us + THERMAL_HISTORY_STEP_US;
    return temperature;
}

static float thermal_feedforward_demand(const thermal_model_state_t *model,
                                        uint64_t now_us,
                                        uint64_t bloom_start_us,
                                        uint64_t bloom_end_us) {
    if (model == NULL || !model->request_active ||
        !isfinite(model->target_raw_c) || model->gain_c_s <= 0.0f)
        return 0.0f;
    const int64_t lead_us = (int64_t)model->heater_delay_us -
        (int64_t)model->water_delay_us;
    uint64_t planned_at = now_us;
    if (lead_us >= 0) {
        planned_at = now_us + (uint64_t)lead_us;
    } else {
        const uint64_t past_us = (uint64_t)(-lead_us);
        planned_at = past_us > now_us ? 0U : now_us - past_us;
    }
    float water_g_s = 0.0f;
    if (lead_us < 0 && planned_at < now_us &&
        thermal_history_value(model, planned_at, false, NAN, &water_g_s)) {
        /* A negative heater lead is supported by known past water history. */
    } else {
        water_g_s = thermal_planned_water(model, planned_at, true,
            bloom_start_us, bloom_end_us);
    }
    const float target_rise = model->target_raw_c > THERMAL_INLET_C ?
        model->target_raw_c - THERMAL_INLET_C : 0.0f;
    const float demand = 4.18f * target_rise * water_g_s /
        (THERMAL_CAPACITY_J_K * model->gain_c_s);
    return isfinite(demand) && demand > 0.0f ? demand : 0.0f;
}
