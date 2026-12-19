// The Rust mailbox selects the operation and owns startup and unwind.
// Only platform handles and synchronous driver calls remain here.
_Static_assert(COFFEE_BREW_RESULT_OK == 0 && COFFEE_BREW_RESULT_BUSY == 1 &&
               COFFEE_BREW_RESULT_TIMEOUT == 2 && COFFEE_BREW_RESULT_UNAVAILABLE == 3 &&
               COFFEE_BREW_RESULT_FAILED == 4 && sizeof(coffee_brew_command_result_t) == 4,
               "brew command result ABI");

#ifdef ESP_PLATFORM
__attribute__((optimize("no-jump-tables")))
#endif
bool coffee_brew_launch_io(uint8_t op) {
    switch (op) {
    case COFFEE_LAUNCH_BATCH:
        s_machine_event_batch = heap_caps_calloc(1, sizeof(*s_machine_event_batch),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        return s_machine_event_batch != NULL;
    case COFFEE_LAUNCH_MUTEX:
        s_management_mutex = xSemaphoreCreateMutex();
        return s_management_mutex != NULL;
    case COFFEE_LAUNCH_CREATE: {
        TaskHandle_t task = NULL;
        if (xTaskCreatePinnedToCore(coffee_brew_task, "coffee_brew",
                BREW_TASK_STACK_BYTES, NULL, ESP_TASKD_EVENT_PRIO - 1, &task,
                tskNO_AFFINITY) != pdPASS) return false;
        __atomic_store_n(&s_task, task, __ATOMIC_RELEASE);
        return true;
    }
    case COFFEE_LAUNCH_DELETE_MUTEX:
        vSemaphoreDelete(s_management_mutex);
        s_management_mutex = NULL;
        return true;
    case COFFEE_LAUNCH_FREE_BATCH:
        heap_caps_free(s_machine_event_batch);
        s_machine_event_batch = NULL;
        return true;
    default:
        return false;
    }
}

bool coffee_brew_has_task(void) {
    return __atomic_load_n(&s_task, __ATOMIC_ACQUIRE) != NULL;
}
bool coffee_brew_try_lock(uint32_t timeout_ms) {
    return xSemaphoreTake(s_management_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
void coffee_brew_unlock(void) { xSemaphoreGive(s_management_mutex); }
void coffee_brew_pause(void) { vTaskDelay(pdMS_TO_TICKS(1)); }

uint32_t coffee_brew_runtime_stack_min_free_bytes(void) {
#ifdef COFFEE_BREW_RUNTIME_HOST_TEST
    return 0;
#else
    TaskHandle_t task = __atomic_load_n(&s_task, __ATOMIC_ACQUIRE);
    return task == NULL ? 0 : (uint32_t)uxTaskGetStackHighWaterMark(task);
#endif
}
