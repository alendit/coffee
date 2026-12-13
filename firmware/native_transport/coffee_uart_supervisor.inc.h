static uint8_t runtime_fault_code(void) {
    uint8_t code;
    state_lock();
    code = coffee_uart.async_fault;
    state_unlock();
    return code;
}

static coffee_error_t cleanup_error(int result) {
    if (result >= COFFEE_ERR_BUSY && result <= COFFEE_ERR_INVALID_WRITE) {
        return (coffee_error_t)result;
    }
    return COFFEE_ERR_DRIVER_DELETE;
}

static int supervisor_cleanup(void) {
    int result = COFFEE_OK;
    if (coffee_uart.lifecycle.fault_latched) {
        coffee_uart.lifecycle.state = COFFEE_STATE_FAULT;
    } else {
        coffee_uart.lifecycle.state = COFFEE_STATE_STOPPING;
    }
    publish_lifecycle();
    for (;;) {
        uint8_t async_fault = runtime_fault_code();
        if (async_fault != 0 && !coffee_uart.lifecycle.fault_latched) {
            coffee_lifecycle_fault(&coffee_uart.lifecycle,
                                   (coffee_error_t)async_fault);
        }
        result = coffee_lifecycle_stop(&coffee_uart.lifecycle,
                                      &coffee_idf_ops, NULL,
                                      COFFEE_WORKER_TIMEOUT_MS,
                                      COFFEE_TX_DRAIN_TIMEOUT_MS);
        async_fault = runtime_fault_code();
        if (async_fault != 0 && !coffee_uart.lifecycle.fault_latched) {
            coffee_lifecycle_fault(&coffee_uart.lifecycle,
                                   (coffee_error_t)async_fault);
        }
        if ((result == COFFEE_ERR_WORKER_STOP ||
             result == COFFEE_ERR_DRIVER_DELETE) &&
            !coffee_uart.lifecycle.fault_latched) {
            coffee_lifecycle_fault(&coffee_uart.lifecycle,
                                   cleanup_error(result));
        }
        publish_lifecycle();
        if (!lifecycle_resources_remain()) {
            state_lock();
            coffee_uart.start_committed = false;
            state_unlock();
            return result;
        }
        vTaskDelay(pdMS_TO_TICKS(COFFEE_OWNER_RETRY_DELAY_MS));
    }
}

static void start_stop_input_run(uint32_t generation) {
    const uint64_t admission_us = (uint64_t)esp_timer_get_time();
    capture_lock();
    const uint32_t cutoff = coffee_uart.capture_sequence;
    capture_unlock();
    coffee_data_plane_stop_input_run_begin(generation, admission_us, cutoff);
    state_lock();
    const bool current = coffee_uart.start_committed && coffee_uart.runtime_id[0] &&
        !coffee_uart.stop_requested && !coffee_uart.async_fault &&
        coffee_uart.run_generation == generation;
    state_unlock();
    if (!current) coffee_data_plane_stop_input_run_invalidate(generation);
}

static void run_uart_pair(void) {
    const void *configs[COFFEE_TRANSPORT_PORTS] = {
        &coffee_uart.ports[0], &coffee_uart.ports[1],
    };

    int start_result = coffee_lifecycle_start_with_snapshot(
        &coffee_uart.lifecycle, &coffee_idf_ops, NULL, configs,
        publish_lifecycle_view, NULL);

    if (start_result == COFFEE_OK) {
        state_lock();
        bool stop_before_release = coffee_uart.stop_requested;
        coffee_uart.start_committed = !stop_before_release;
        uint32_t run_generation = coffee_uart.run_generation;
        const bool attached = coffee_uart.runtime_id[0] != 0;
        state_unlock();
        if (!stop_before_release) {
            if (attached) start_stop_input_run(run_generation);
            xEventGroupSetBits(coffee_uart.control_events,
                               COFFEE_EVENT_WORKERS_START);
        }
        EventBits_t owner_event = xEventGroupWaitBits(
            coffee_uart.control_events,
            COFFEE_EVENT_OWNER_STOP | COFFEE_EVENT_OWNER_FAULT,
            pdTRUE, pdFALSE, portMAX_DELAY);
        uint8_t async_fault = runtime_fault_code();
        if (async_fault != 0 ||
            (owner_event & COFFEE_EVENT_OWNER_FAULT) != 0) {
            if (async_fault == 0) {
                async_fault = COFFEE_ERR_TX_IO;
            }
            coffee_lifecycle_fault(&coffee_uart.lifecycle,
                                   (coffee_error_t)async_fault);
            publish_lifecycle();
        }
        request_workers_stop();
        supervisor_cleanup();
    } else {
        if (lifecycle_resources_remain()) {
            coffee_lifecycle_fault(&coffee_uart.lifecycle,
                                   cleanup_error(start_result));
            publish_lifecycle();
        }
        if (lifecycle_resources_remain()) {
            supervisor_cleanup();
        }
    }

    publish_lifecycle();
}

static void native_supervisor(void *arg) {
    (void)arg;
    for (;;) {
        reset_run_counters();
        xEventGroupClearBits(coffee_uart.control_events,
            COFFEE_EVENT_WORKERS_START | COFFEE_EVENT_WORKERS_STOP |
            COFFEE_EVENT_OWNER_STOP | COFFEE_EVENT_OWNER_FAULT);
        run_uart_pair();
        // A fault has completed cleanup. A manual retry may wake us sooner.
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
    }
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
