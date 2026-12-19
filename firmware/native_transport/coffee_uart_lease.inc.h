// The supervisor owns the task lifetime. The RTOS keeps each task parked
// on its start semaphore between sessions. No other task uses its handle.
#ifdef ESP_PLATFORM
__attribute__((noinline, noclone))
#endif
static int idf_create_worker(unsigned direction) {
    TaskHandle_t task = NULL;
    BaseType_t result = xTaskCreatePinnedToCoreWithCaps(
        coffee_uart_worker_task, "coffee_uart", COFFEE_WORKER_STACK_BYTES,
        (void *)(uintptr_t)direction, ESP_TASKD_EVENT_PRIO,
        &task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return result == pdPASS ? 0 : ESP_ERR_NO_MEM;
}

// As for uart_port_io, keep each driver branch directly traceable.
#ifdef ESP_PLATFORM
__attribute__((optimize("no-jump-tables"), noinline, noclone))
#endif
static int uart_lease_io(uint8_t op, unsigned port, uint32_t timeout_ms) {
    if (port >= COFFEE_TRANSPORT_PORTS) return ESP_ERR_INVALID_ARG;
    SemaphoreHandle_t *start = &coffee_uart.worker_start[port];
    SemaphoreHandle_t *done = &coffee_uart.worker_done[port];
    switch (op) {
    case COFFEE_PAIR_ALLOC_START:
        *start = xSemaphoreCreateBinary();
        return *start ? 0 : ESP_ERR_NO_MEM;
    case COFFEE_PAIR_ALLOC_DONE:
        *done = xSemaphoreCreateBinary();
        return *done ? 0 : ESP_ERR_NO_MEM;
    case COFFEE_PAIR_FREE_START:
        vSemaphoreDelete(*start);
        *start = NULL;
        return 0;
    case COFFEE_PAIR_FREE_DONE:
        vSemaphoreDelete(*done);
        *done = NULL;
        return 0;
    case COFFEE_PAIR_SPAWN_WORKER:
        return idf_create_worker(port);
    case COFFEE_PAIR_GRANT_WORKER:
        return xSemaphoreGive(*start) == pdTRUE ? 0 : ESP_ERR_INVALID_STATE;
    case COFFEE_PAIR_JOIN_WORKER:
        return xSemaphoreTake(*done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ?
            0 : ESP_ERR_TIMEOUT;
    default:
        return ESP_ERR_INVALID_ARG;
    }
}
