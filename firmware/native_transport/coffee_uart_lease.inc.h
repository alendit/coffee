#ifdef ESP_PLATFORM
__attribute__((noinline, noclone))
#endif
static int idf_create_worker(void *context, unsigned direction) {
    (void)context;
    if (direction >= COFFEE_TRANSPORT_PORTS ||
        coffee_uart.events[direction] == NULL ||
        coffee_uart.command_queues[direction] == NULL ||
        coffee_uart.worker_queue_sets[direction] == NULL ||
        !coffee_uart.event_queue_in_set[direction] ||
        !coffee_uart.command_queue_in_set[direction]) {
        return ESP_ERR_INVALID_ARG;
    }
    // Only the supervisor grants and joins leases. A timeout keeps the
    // active handle and blocks both queue teardown and another grant.
    if (coffee_uart.workers[direction] != NULL) return ESP_ERR_INVALID_STATE;
    if (coffee_uart.parked_workers[direction] == NULL) {
        SemaphoreHandle_t start = xSemaphoreCreateBinary();
        if (start == NULL) return ESP_ERR_NO_MEM;
        SemaphoreHandle_t done = xSemaphoreCreateBinary();
        if (done == NULL) {
            vSemaphoreDelete(start);
            return ESP_ERR_NO_MEM;
        }
        coffee_uart.worker_start[direction] = start;
        coffee_uart.worker_done[direction] = done;
        BaseType_t result = xTaskCreatePinnedToCoreWithCaps(
            coffee_uart_worker_task, "coffee_uart", COFFEE_WORKER_STACK_BYTES,
            (void *)(uintptr_t)direction, ESP_TASKD_EVENT_PRIO,
            &coffee_uart.parked_workers[direction], tskNO_AFFINITY,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (result != pdPASS) {
            vSemaphoreDelete(start);
            vSemaphoreDelete(done);
            coffee_uart.worker_start[direction] = NULL;
            coffee_uart.worker_done[direction] = NULL;
            coffee_uart.parked_workers[direction] = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    state_lock();
    coffee_uart.workers[direction] = coffee_uart.parked_workers[direction];
    state_unlock();
    if (xSemaphoreGive(coffee_uart.worker_start[direction]) != pdTRUE) {
        state_lock();
        coffee_uart.workers[direction] = NULL;
        state_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    return 0;
}

static int idf_join_worker(void *context, unsigned direction,
                           uint32_t timeout_ms) {
    (void)context;
    if (direction >= COFFEE_TRANSPORT_PORTS) {
        return ESP_ERR_INVALID_ARG;
    }
    if (coffee_uart.workers[direction] == NULL) return 0;
    SemaphoreHandle_t done = coffee_uart.worker_done[direction];
    if (done == NULL) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    state_lock();
    coffee_uart.workers[direction] = NULL;
    state_unlock();
    return 0;
}
