static uint8_t runtime_fault_code(void) {
    uint8_t code;
    state_lock();
    code = coffee_uart.async_fault;
    state_unlock();
    return code;
}

static void start_stop_input_run(uint32_t generation) {
    const uint64_t admission_us = (uint64_t)esp_timer_get_time();
    capture_lock();
    const uint32_t cutoff = coffee_uart.capture_sequence;
    capture_unlock();
    coffee_data_plane_stop_input_run_begin(generation, admission_us, cutoff);
    state_lock();
    const bool current = coffee_uart.start_committed && coffee_client_present(&coffee_uart.client) &&
        !coffee_uart.stop_requested && !coffee_uart.async_fault &&
        coffee_uart.run_generation == generation;
    state_unlock();
    if (!current) coffee_data_plane_stop_input_run_invalidate(generation);
}

static void commit_worker_start(void) {
    state_lock();
    bool stop_before_release = coffee_uart.stop_requested;
    coffee_uart.start_committed = !stop_before_release;
    uint32_t generation = coffee_uart.run_generation;
    const bool attached = coffee_client_present(&coffee_uart.client);
    state_unlock();
    if (!stop_before_release) {
        if (attached) start_stop_input_run(generation);
        xEventGroupSetBits(coffee_uart.control_events, COFFEE_EVENT_WORKERS_START);
    }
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
    case COFFEE_PAIR_INSTALL_PORT:
        return idf_install(NULL, port, &coffee_uart.ports[port]);
    case COFFEE_PAIR_CREATE_WORKER:
        return idf_create_worker(NULL, port);
    case COFFEE_PAIR_STOP_WORKERS:
        request_workers_stop();
        break;
    case COFFEE_PAIR_JOIN_WORKER:
        return idf_join_worker(NULL, port, timeout_ms);
    case COFFEE_PAIR_DRAIN_PORT:
        return idf_drain_tx(NULL, port, timeout_ms);
    case COFFEE_PAIR_DELETE_PORT:
        return idf_delete_driver(NULL, port);
    case COFFEE_PAIR_RELEASE:
        idf_release(NULL);
        break;
    case COFFEE_PAIR_PUBLISH:
        state_lock();
        coffee_uart.published_lifecycle = *view;
        state_unlock();
        break;
    case COFFEE_PAIR_COMMIT:
        commit_worker_start();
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
    case COFFEE_PAIR_ENDED:
        state_lock();
        coffee_uart.start_committed = false;
        state_unlock();
        break;
    case COFFEE_PAIR_WAIT_RETRY:
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms));
        return 1;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    return COFFEE_OK;
}

static void add_rx_bytes(unsigned direction, uint32_t count) {
    state_lock();
    coffee_uart.rx_bytes[direction] += count;
    state_unlock();
}

static void add_rx_bytes_with_latency(unsigned direction, uint32_t count,
                                      uint64_t rx_read_us,
                                      uint64_t tx_enqueued_us,
                                      bool complete) {
    state_lock();
    coffee_uart.rx_bytes[direction] += count;
    coffee_rx_to_tx_histogram_record(
        &coffee_uart.rx_to_tx_fifo[direction], rx_read_us, tx_enqueued_us,
        complete);
    state_unlock();
}

static void add_rx_to_tx_incomplete(unsigned direction, uint64_t rx_read_us) {
    if (rx_read_us == 0) return;
    state_lock();
    coffee_rx_to_tx_histogram_record(
        &coffee_uart.rx_to_tx_fifo[direction], rx_read_us, 0, false);
    state_unlock();
}

static void add_tx_bytes(unsigned direction, uint32_t count) {
    state_lock();
    coffee_uart.tx_fifo_bytes[direction] += count;
    state_unlock();
}

static void add_generated_counters(unsigned direction, uint32_t requested,
                                   uint32_t enqueued) {
    state_lock();
    coffee_uart.generated_command_count++;
    coffee_uart.generated_bytes_requested[direction] += requested;
    coffee_uart.generated_bytes_enqueued[direction] += enqueued;
    state_unlock();
}

static void add_abandoned_bytes(size_t count) {
    if (count > UINT32_MAX) {
        count = UINT32_MAX;
    }
    state_lock();
    if (UINT32_MAX - coffee_uart.abandoned_bytes < count) {
        coffee_uart.abandoned_bytes = UINT32_MAX;
    } else {
        coffee_uart.abandoned_bytes += (uint32_t)count;
    }
    state_unlock();
}
