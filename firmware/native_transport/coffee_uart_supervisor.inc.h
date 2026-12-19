static uint8_t runtime_fault_code(void) {
    uint8_t code;
    state_lock();
    code = coffee_uart_run_fault_locked();
    state_unlock();
    return code;
}

int coffee_uart_supervisor_io(uint8_t operation, unsigned port,
                               uint32_t timeout_ms, const coffee_lifecycle_t *view) {
    if (port >= COFFEE_TRANSPORT_PORTS) return ESP_ERR_INVALID_ARG;
    switch (operation) {
    case COFFEE_PAIR_RESET:
        reset_run_counters();
        xEventGroupClearBits(coffee_uart.control_events,
            COFFEE_EVENT_WORKERS_START | COFFEE_EVENT_WORKERS_STOP |
            COFFEE_EVENT_OWNER_STOP | COFFEE_EVENT_OWNER_FAULT);
        break;
    case COFFEE_PAIR_RESERVE:
        return idf_reserve(NULL);
    case COFFEE_PAIR_STOP_WORKERS:
        coffee_uart_stop_workers(0);
        break;
    case COFFEE_PAIR_ALLOC_START:
    case COFFEE_PAIR_ALLOC_DONE:
    case COFFEE_PAIR_FREE_START:
    case COFFEE_PAIR_FREE_DONE:
    case COFFEE_PAIR_SPAWN_WORKER:
    case COFFEE_PAIR_GRANT_WORKER:
    case COFFEE_PAIR_JOIN_WORKER:
        return uart_lease_io(operation, port, timeout_ms);
    case COFFEE_PAIR_DRAIN_PORT:
        return idf_drain_tx(NULL, port, timeout_ms);
    case COFFEE_PAIR_RELEASE:
        idf_release(NULL);
        break;
    case COFFEE_PAIR_PUBLISH:
        state_lock();
        coffee_uart.published_lifecycle = *view;
        state_unlock();
        break;
    case COFFEE_PAIR_COMMIT:
        if (coffee_uart_commit_run())
            xEventGroupSetBits(coffee_uart.control_events, COFFEE_EVENT_WORKERS_START);
        break;
    case COFFEE_PAIR_WAIT_OWNER:
        return (xEventGroupWaitBits(coffee_uart.control_events,
            COFFEE_EVENT_OWNER_STOP | COFFEE_EVENT_OWNER_FAULT,
            pdTRUE, pdFALSE, portMAX_DELAY) & COFFEE_EVENT_OWNER_FAULT) != 0;
    case COFFEE_PAIR_FAULT_CODE:
        return runtime_fault_code();
    case COFFEE_PAIR_RETRY_CLEANUP:
        vTaskDelay(pdMS_TO_TICKS(timeout_ms));
        break;
    case COFFEE_PAIR_WAIT_RETRY:
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms));
        return 1;
    default:
        return uart_port_io(operation, port, timeout_ms);
    }
    return COFFEE_OK;
}
