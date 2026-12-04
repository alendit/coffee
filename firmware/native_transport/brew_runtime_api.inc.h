static void task_iteration(void) {
    uint64_t cycle_start_us = (uint64_t)esp_timer_get_time();
    s_iteration_bridge_us = 0;
    /* Dispatch before entering cycle: its control frame otherwise remains on
     * the 4 KiB worker stack throughout ELF loading and its library calls. */
    if (BREW_SLOT_READY()) service_command();
    /* Management work must not consume a control deadline: even one skipped
     * cycle can let the retained 500 ms claims expire between renewals. */
    cycle();
    uint64_t cycle_end_us = (uint64_t)esp_timer_get_time();
    uint64_t cycle_duration_us = cycle_end_us >= cycle_start_us ?
        cycle_end_us - cycle_start_us : 0;
    status_write_begin();
    s_status.last_cycle_us = cycle_duration_us;
    if (cycle_duration_us > s_status.max_cycle_us)
        s_status.max_cycle_us = cycle_duration_us;
    s_status.last_bridge_us = s_iteration_bridge_us;
    if (s_iteration_bridge_us > s_status.max_bridge_us)
        s_status.max_bridge_us = s_iteration_bridge_us;
    status_write_end();
}

static void task_main(void *argument) {
    (void)argument;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        task_iteration();
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(BREW_TASK_PERIOD_MS));
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
        return;
#endif
    }
}

bool coffee_brew_runtime_start(void) {
    if (s_started) return s_task != NULL;
    s_started = 1;
    memset(&s_status, 0, sizeof(s_status));
    memset(&s_thermal_model, 0, sizeof(s_thermal_model));
    s_preheat_warmup_stage = PREHEAT_WARMUP_UNDECIDED;
    s_preheat_power_epoch_us = 0;
    s_preheat_power_epoch_seen = 0;
    s_preheat_cold_sample_pending = 0;
    s_preheat_cold_epoch_eligible = 0;
    s_bloom_active = 0;
    s_status.steam_target_temperature_c = s_steam_config.target_c;
    s_status.sensor_age_ms = UINT32_MAX;
    memset(&s_command, 0, sizeof(s_command));
    memset(&s_arm_session, 0, sizeof(s_arm_session));
    s_last_plugin_pid_demand = 0.0f;
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    s_thermal_projection_calculations = 0;
#endif
    s_machine_event_lost_seen = 0;
    s_machine_event_lost_seen_valid = false;
    s_machine_event_batch = heap_caps_calloc(1, sizeof(*s_machine_event_batch),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_machine_event_batch == NULL) {
        coffee_text_copy(s_status.reason, sizeof(s_status.reason),
            "brew_event_batch_unavailable");
        s_status.phase = BREW_PHASE_ERROR;
        return false;
    }
    coffee_machine_subscription_reset_baseline(&s_machine_event_baseline);
    s_machine_event_cursor = 0;
    s_machine_event_cursor_valid = false;
    s_machine_event_lost_seen = 0;
    s_machine_event_lost_seen_valid = false;
    __atomic_store_n(&s_command_state, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&s_epoch, 1U, __ATOMIC_RELEASE);
    s_loader_ops.context = NULL;
    s_loader_ops.open = loader_open;
    s_loader_ops.symbol = loader_symbol;
    s_loader_ops.close = loader_close;
    s_loader_ops.preflight = loader_preflight;
    s_loader_ops.allocate = loader_allocate;
    s_loader_ops.deallocate = loader_deallocate;
    coffee_brew_module_init(&s_module, &s_loader_ops);
    s_management_mutex = xSemaphoreCreateMutex();
    if (s_management_mutex == NULL) {
        heap_caps_free(s_machine_event_batch);
        s_machine_event_batch = NULL;
        coffee_text_copy(s_status.reason, sizeof(s_status.reason),
            "brew_management_lock_unavailable");
        s_status.phase = BREW_PHASE_ERROR;
        return false;
    }
    coffee_text_copy(s_status.reason, sizeof(s_status.reason),
        "stock_module_not_loaded");
    s_status.phase = BREW_PHASE_STOCK;
    BaseType_t created = xTaskCreatePinnedToCore(task_main, "coffee_brew",
        BREW_TASK_STACK_BYTES, NULL, ESP_TASKD_EVENT_PRIO - 1, &s_task,
        tskNO_AFFINITY);
    if (created != pdPASS) {
        s_task = NULL;
        heap_caps_free(s_machine_event_batch);
        s_machine_event_batch = NULL;
        coffee_text_copy(s_status.reason, sizeof(s_status.reason),
            "brew_task_start_failed");
        s_status.phase = BREW_PHASE_ERROR;
        ESP_LOGE(TAG, "native brew task creation failed");
        return false;
    }
    return true;
}

coffee_brew_command_result_t coffee_brew_runtime_command(
    const coffee_brew_command_t *command, uint32_t timeout_ms,
    coffee_brew_status_t *status) {
    if (command == NULL || s_task == NULL || s_management_mutex == NULL)
        return COFFEE_BREW_RESULT_UNAVAILABLE;
    if (xSemaphoreTake(s_management_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE)
        return COFFEE_BREW_RESULT_BUSY;
    if (!coffee_brew_command_slot_begin(&s_command_state)) {
        xSemaphoreGive(s_management_mutex);
        return COFFEE_BREW_RESULT_BUSY;
    }
    portENTER_CRITICAL(&s_identity_mux);
    s_command = *command;
    s_next_command_id++;
    if (s_next_command_id == 0) s_next_command_id++;
    s_command.request_id = s_next_command_id;
    if (command->kind == COFFEE_BREW_CMD_ARM ||
        command->kind == COFFEE_BREW_CMD_WEIGHT_STOP)
        s_command.epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
    uint32_t request_id = s_command.request_id;
    portEXIT_CRITICAL(&s_identity_mux);
    coffee_brew_command_slot_publish(&s_command_state);
    uint32_t waited = 0;
    while (waited <= timeout_ms) {
        uint32_t state = coffee_brew_command_slot_state(&s_command_state);
        if (state == 4U && s_status.command_id == request_id) {
            if (status != NULL) coffee_brew_runtime_status(status);
            coffee_brew_command_result_t result = s_status.command_result == 0 ?
                COFFEE_BREW_RESULT_OK : COFFEE_BREW_RESULT_FAILED;
            xSemaphoreGive(s_management_mutex);
            return result;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
        waited++;
    }
    if (status != NULL) coffee_brew_runtime_status(status);
    xSemaphoreGive(s_management_mutex);
    return COFFEE_BREW_RESULT_TIMEOUT;
}

void coffee_brew_runtime_status(coffee_brew_status_t *status) {
    if (status == NULL) return;
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        uint32_t before = __atomic_load_n(&s_status_sequence, __ATOMIC_ACQUIRE);
        if ((before & 1U) != 0) continue;
        memcpy(status, &s_status, sizeof(*status));
        uint32_t after = __atomic_load_n(&s_status_sequence, __ATOMIC_ACQUIRE);
        if (before == after) {
            uint32_t command_state = __atomic_load_n(&s_command_state,
                                                       __ATOMIC_ACQUIRE);
            status->management_busy = command_state == 1U ||
                command_state == 2U || command_state == 3U;
            portENTER_CRITICAL(&s_identity_mux);
            status->last_stop = s_last_stop;
            portEXIT_CRITICAL(&s_identity_mux);
            /* The caller owns this detached snapshot. Keep it in place until
             * the merge finishes instead of duplicating it on worker stacks. */
            return;
        }
    }
    memset(status, 0, sizeof(*status));
    portENTER_CRITICAL(&s_identity_mux);
    status->last_stop = s_last_stop;
    portEXIT_CRITICAL(&s_identity_mux);
    coffee_text_copy(status->reason, sizeof(status->reason), "status_snapshot_busy");
}

void coffee_brew_runtime_revocation(coffee_brew_revocation_t *revocation) {
    if (revocation == NULL) return;
    portENTER_CRITICAL(&s_identity_mux);
    *revocation = s_last_revocation;
    portEXIT_CRITICAL(&s_identity_mux);
}

void coffee_brew_runtime_revoke(const char *session_id, const char *reason,
                                const char *source) {
    if (session_id == NULL || session_id[0] == '\0') return;
    coffee_brew_revocation_t record = {0};
    record.monotonic_us = (uint64_t)esp_timer_get_time();
    coffee_text_copy(record.session_id, sizeof(record.session_id), session_id);
    coffee_text_copy(record.reason, sizeof(record.reason),
        reason != NULL ? reason : "unspecified");
    coffee_text_copy(record.source, sizeof(record.source),
        source != NULL ? source : "unspecified");
    bool matches = false;
    portENTER_CRITICAL(&s_identity_mux);
    uint32_t epoch = __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
    matches = s_armed && s_arm_epoch == epoch && s_arm_session[0] != '\0' &&
        strcmp(s_arm_session, session_id) == 0;
    uint32_t state = coffee_brew_command_slot_state(&s_command_state);
    if (!matches && (state == 1U || state == 2U || state == 3U) &&
        s_command.kind == COFFEE_BREW_CMD_ARM &&
        s_command.epoch == epoch &&
        strcmp(s_command.session_id, session_id) == 0) matches = true;
    if (matches) {
        /* Preserve the first cause. Follow-up close/cleanup of this same
         * invalidated authority must not replace it or advance the epoch. */
        record.count = s_last_revocation.count == UINT32_MAX ? UINT32_MAX :
            s_last_revocation.count + 1U;
        record.epoch = epoch;
        s_last_revocation = record;
        __atomic_add_fetch(&s_epoch, 1U, __ATOMIC_ACQ_REL);
    }
    portEXIT_CRITICAL(&s_identity_mux);
    if (!matches) return;
    coffee_uart_brew_output_release(session_id);
    coffee_uart_brew_button_release(session_id);
    coffee_uart_brew_release(session_id, COFFEE_BREW_OWNER_ID);
}

uint32_t coffee_brew_runtime_epoch(void) {
    return __atomic_load_n(&s_epoch, __ATOMIC_ACQUIRE);
}

uint32_t coffee_brew_runtime_stack_min_free_bytes(void) {
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    return 0;
#else
    return s_task == NULL ? 0 : (uint32_t)uxTaskGetStackHighWaterMark(s_task);
#endif
}
