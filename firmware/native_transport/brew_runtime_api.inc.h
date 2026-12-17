extern uint8_t coffee_brew_launch(bool ok);
extern uint32_t coffee_brew_submit(const coffee_brew_command_t *command);
extern int32_t coffee_brew_receipt(uint32_t request_id);
extern bool coffee_brew_cancel(const coffee_brew_revocation_t *record);

bool coffee_brew_runtime_start(void) {
    static bool busy;
    if (__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) return false;
    bool ok = true;
    for (;;) {
        const uint8_t op = coffee_brew_launch(ok);
        switch (op) {
        case COFFEE_LAUNCH_BATCH:
            s_machine_event_batch = heap_caps_calloc(1, sizeof(*s_machine_event_batch),
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            ok = s_machine_event_batch != NULL;
            break;
        case COFFEE_LAUNCH_MUTEX:
            coffee_machine_subscription_reset_baseline(&s_machine_event_baseline);
            s_management_mutex = xSemaphoreCreateMutex();
            ok = s_management_mutex != NULL;
            break;
        case COFFEE_LAUNCH_CREATE: {
            TaskHandle_t task = NULL;
            ok = xTaskCreatePinnedToCore(coffee_brew_task, "coffee_brew",
                BREW_TASK_STACK_BYTES, NULL, ESP_TASKD_EVENT_PRIO - 1, &task,
                tskNO_AFFINITY) == pdPASS;
            if (ok) __atomic_store_n(&s_task, task, __ATOMIC_RELEASE);
            else ESP_LOGE(TAG, "native brew task creation failed");
            break;
        }
        case COFFEE_LAUNCH_DELETE_MUTEX:
            vSemaphoreDelete(s_management_mutex);
            s_management_mutex = NULL;
            break;
        case COFFEE_LAUNCH_FREE_BATCH:
            heap_caps_free(s_machine_event_batch);
            s_machine_event_batch = NULL;
            break;
        default:
            __atomic_clear(&busy, __ATOMIC_RELEASE);
            return op == COFFEE_LAUNCH_READY;
        }
    }
}

coffee_brew_command_result_t coffee_brew_runtime_command(
    const coffee_brew_command_t *command, uint32_t timeout_ms,
    coffee_brew_status_t *status) {
    if (command == NULL || !__atomic_load_n(&s_task, __ATOMIC_ACQUIRE))
        return COFFEE_BREW_RESULT_UNAVAILABLE;
    if (xSemaphoreTake(s_management_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE)
        return COFFEE_BREW_RESULT_BUSY;
    const uint32_t id = coffee_brew_submit(command);
    coffee_brew_command_result_t result = COFFEE_BREW_RESULT_BUSY;
    if (id) {
        for (uint32_t waited = 0;; ++waited) {
            const int32_t receipt = coffee_brew_receipt(id);
            if (receipt) {
                result = receipt > 0 ? COFFEE_BREW_RESULT_OK : COFFEE_BREW_RESULT_FAILED;
                break;
            }
            if (waited == timeout_ms) {
                result = COFFEE_BREW_RESULT_TIMEOUT;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        if (status) coffee_brew_runtime_status(status);
    }
    xSemaphoreGive(s_management_mutex);
    return result;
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
    // A truncated session must never acquire authority over its prefix.
    if (strlen(session_id) >= sizeof(record.session_id)) return;
    if (!coffee_brew_cancel(&record)) return;
    coffee_uart_brew_output_release(session_id);
    coffee_uart_brew_button_release(session_id);
    coffee_uart_brew_release(session_id, COFFEE_BREW_OWNER_ID);
}

uint32_t coffee_brew_runtime_stack_min_free_bytes(void) {
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    return 0;
#else
    TaskHandle_t task = __atomic_load_n(&s_task, __ATOMIC_ACQUIRE);
    return task == NULL ? 0 : (uint32_t)uxTaskGetStackHighWaterMark(task);
#endif
}
