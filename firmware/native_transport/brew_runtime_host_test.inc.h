// Only the serialized host fixture can inspect the model between turns.
extern void coffee_brew_host_reset(void);
extern thermal_model_state_t *coffee_brew_host_model(void);
extern uint32_t coffee_brew_host_projections(void);

void coffee_brew_runtime_host_test_init(void) {
    coffee_brew_host_reset();
    memset(&s_command, 0, sizeof(s_command));
    memset(&s_arm_session, 0, sizeof(s_arm_session));
    memset(&s_last_revocation, 0, sizeof(s_last_revocation));
    s_task = (TaskHandle_t)(uintptr_t)1U;
    s_management_mutex = (SemaphoreHandle_t)(uintptr_t)1U;
    s_next_command_id = 0;
    s_command_state = 0;
    s_arm_epoch = 0;
    s_epoch = 1;
    if (s_machine_event_batch == NULL) {
        s_machine_event_batch = heap_caps_calloc(1,
            sizeof(*s_machine_event_batch), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    } else {
        memset(s_machine_event_batch, 0, sizeof(*s_machine_event_batch));
    }
    coffee_machine_subscription_reset_baseline(&s_machine_event_baseline);
    s_started = 1;
    s_host_slot_ready_checks = 0;
    s_host_slot_take_checks = 0;
}

void coffee_brew_runtime_host_test_task_once(void) {
    coffee_brew_task(NULL);
}

void coffee_brew_runtime_host_test_reset_slot_checks(void) {
    s_host_slot_ready_checks = 0;
    s_host_slot_take_checks = 0;
}

void coffee_brew_runtime_host_test_slot_checks(uint32_t *ready_checks,
                                                uint32_t *take_checks) {
    if (ready_checks != NULL) *ready_checks = s_host_slot_ready_checks;
    if (take_checks != NULL) *take_checks = s_host_slot_take_checks;
}

void coffee_brew_runtime_host_test_thermal_history(
    uint16_t *count, uint64_t *oldest_us, uint64_t *newest_us,
    uint64_t delayed_at_us, float *heater_duty, float *water_g_s,
    float *raw_temperature_c, uint64_t *planned_end_us,
    uint8_t *horizon_latched, uint8_t *loading_active) {
    const thermal_model_state_t *model = coffee_brew_host_model();
    if (count != NULL) *count = model->history_count;
    if (oldest_us != NULL) *oldest_us = model->history_count != 0 ?
        model->history[model->history_head].at_us : 0U;
    if (newest_us != NULL) *newest_us = model->history_count != 0 ?
        model->history[(model->history_head + model->history_count - 1U) %
            THERMAL_HISTORY_CAPACITY].at_us : 0U;
    if (heater_duty != NULL)
        (void)coffee_thermal_history_value(model, delayed_at_us, true, NAN,
                                    heater_duty);
    if (water_g_s != NULL)
        (void)coffee_thermal_history_value(model, delayed_at_us, false, NAN,
                                    water_g_s);
    if (raw_temperature_c != NULL)
        *raw_temperature_c = model->raw_temperature_c;
    if (planned_end_us != NULL) *planned_end_us = model->planned_end_us;
    if (horizon_latched != NULL) *horizon_latched = model->horizon_latched;
    if (loading_active != NULL) *loading_active = model->loading_active;
}

void coffee_brew_runtime_host_test_thermal_projection_count(uint32_t *count) {
    if (count != NULL) *count = coffee_brew_host_projections();
}

void coffee_brew_runtime_host_test_thermal_resources(
    size_t *state_bytes, size_t *history_bytes,
    uint16_t *history_capacity) {
    if (state_bytes != NULL) *state_bytes = sizeof(*coffee_brew_host_model());
    if (history_bytes != NULL)
        *history_bytes = sizeof(coffee_brew_host_model()->history);
    if (history_capacity != NULL)
        *history_capacity = THERMAL_HISTORY_CAPACITY;
}

void coffee_brew_runtime_host_test_thermal_parameters(
    float *heater_gain_c_s, uint32_t *heater_delay_us) {
    if (heater_gain_c_s != NULL)
        *heater_gain_c_s = coffee_brew_host_model()->gain_c_s;
    if (heater_delay_us != NULL)
        *heater_delay_us = coffee_brew_host_model()->heater_delay_us;
}

bool coffee_brew_runtime_host_test_coast_peak(float queue_duty,
        float heater_lag, float *delay_end_c, float *peak_c) {
    thermal_model_state_t model = {0};
    const uint64_t now_us = 50000000ULL;
    model.initialized = 1U;
    model.params_initialized = 1U;
    model.raw_temperature_c = 100.0f;
    model.heater_lag = heater_lag;
    model.heater_delay_us = 1000000U;
    model.heater_tau_us = 1000000U;
    model.gain_c_s = 1.0f;
    model.history_count = 11U;
    for (uint16_t i = 0; i < model.history_count; ++i) {
        thermal_history_slot_t *slot = &model.history[i];
        slot->at_us = now_us - model.heater_delay_us +
            (uint64_t)i * THERMAL_HISTORY_STEP_US;
        slot->heater_permille = (uint16_t)lrintf(queue_duty * 1000.0f);
        slot->heater_valid = 1U;
        slot->water_valid = 1U;
    }
    return coffee_thermal_coast(&model, now_us, peak_c, delay_end_c);
}

bool coffee_brew_runtime_host_test_current_coast_peak(float *peak_c) {
    return coffee_thermal_coast(coffee_brew_host_model(),
        (uint64_t)esp_timer_get_time(), peak_c, NULL);
}

void coffee_brew_runtime_host_test_seed_preheat_history(
        float temperature_c, float heater_lag, float queue_duty) {
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    thermal_model_state_t *model = coffee_brew_host_model();
    model->initialized = 1U;
    model->params_initialized = 1U;
    model->params_learned = 1U;
    model->raw_temperature_c = temperature_c;
    model->heater_lag = heater_lag;
    model->heater_delay_us = 22000000U;
    model->heater_tau_us = THERMAL_HEATER_TAU_SEED_US;
    model->gain_c_s = 0.617397f;
    model->last_update_us = now_us;
    model->history_head = 0U;
    model->history_count = 221U;
    model->history_next_us = now_us + THERMAL_HISTORY_STEP_US;
    for (uint16_t i = 0; i < model->history_count; ++i) {
        thermal_history_slot_t *slot = &model->history[i];
        slot->at_us = now_us - model->heater_delay_us +
            (uint64_t)i * THERMAL_HISTORY_STEP_US;
        slot->heater_permille = (uint16_t)lrintf(queue_duty * 1000.0f);
        slot->heater_valid = 1U;
        slot->water_valid = 1U;
    }
}
