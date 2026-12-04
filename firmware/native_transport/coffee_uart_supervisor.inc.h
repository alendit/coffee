static bool profile_revision_is_hex(const char *value, size_t length) {
    if (length != 64) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        char c = value[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

static void copy_text_arg(char *destination, size_t destination_size,
                          mp_obj_t object, bool is_revision) {
    size_t length;
    const char *value = mp_obj_str_get_data(object, &length);
    if (length == 0 || length >= destination_size ||
        (is_revision && !profile_revision_is_hex(value, length))) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid transport identity"));
    }
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)value[i] < 0x21 || (unsigned char)value[i] > 0x7e) {
            mp_raise_ValueError(MP_ERROR_TEXT("invalid transport identity"));
        }
    }
    memcpy(destination, value, length);
    destination[length] = '\0';
}

static int tuple_integer(mp_obj_tuple_t *tuple, size_t index,
                         int minimum, int maximum) {
    if (index >= tuple->len) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART config tuple is incomplete"));
    }
    mp_obj_t object = tuple->items[index];
    if (object == mp_const_true || object == mp_const_false) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART config values must be integers"));
    }
    mp_int_t value = mp_obj_get_int(object);
    if (value < minimum || value > maximum) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART config value is out of range"));
    }
    return (int)value;
}

static bool tuple_bool(mp_obj_tuple_t *tuple, size_t index) {
    if (index >= tuple->len ||
        (tuple->items[index] != mp_const_true &&
         tuple->items[index] != mp_const_false)) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART inversion values must be booleans"));
    }
    return tuple->items[index] == mp_const_true;
}

static coffee_uart_config_t parse_port_config(mp_obj_t object,
                                               unsigned expected_id) {
    if (!mp_obj_is_type(object, &mp_type_tuple)) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART config must be a tuple"));
    }
    mp_obj_tuple_t *tuple = MP_OBJ_TO_PTR(object);
    if (tuple->len != 9) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART config tuple must have nine fields"));
    }
    coffee_uart_config_t config = {0};
    config.id = tuple_integer(tuple, 0, 0, 1);
    config.rx = tuple_integer(tuple, 1, 0, 48);
    config.tx = tuple_integer(tuple, 2, 0, 48);
    config.baudrate = tuple_integer(tuple, 3, COFFEE_MIN_BAUDRATE,
                                    COFFEE_MAX_BAUDRATE);
    config.bits = tuple_integer(tuple, 4, 5, 8);
    if (tuple->items[5] == mp_const_none) {
        config.parity = -1;
    } else {
        config.parity = tuple_integer(tuple, 5, 0, 1);
    }
    config.stop = tuple_integer(tuple, 6, 1, 2);
    config.invert_rx = tuple_bool(tuple, 7);
    config.invert_tx = tuple_bool(tuple, 8);
    if ((unsigned)config.id != expected_id) {
        mp_raise_ValueError(MP_ERROR_TEXT("UART identity or GPIO is unavailable"));
    }
    return config;
}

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

static void signal_supervisor_start(int result) {
    state_lock();
    coffee_uart.supervisor_start_result = result;
    state_unlock();
    xSemaphoreGive(coffee_uart.supervisor_start_done);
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

static void finish_supervisor(void) {
    publish_lifecycle();
    state_lock();
    coffee_uart.supervisor_active = false;
    coffee_uart.supervisor_completion_pending = true;
    state_unlock();
    xSemaphoreGive(coffee_uart.supervisor_done);
    vTaskSuspend(NULL);
}

static void native_supervisor(void *arg) {
    (void)arg;
    const void *configs[COFFEE_TRANSPORT_PORTS] = {
        &coffee_uart.ports[0], &coffee_uart.ports[1],
    };

    state_lock();
    bool stop_before_start = coffee_uart.stop_requested;
    state_unlock();
    if (stop_before_start) {
        coffee_reservation_release(&coffee_uart.reservation,
                                   idf_release_reservation, NULL);
        signal_supervisor_start(COFFEE_ERR_CANCELLED);
        finish_supervisor();
        return;
    }

    int start_result = coffee_lifecycle_start_with_snapshot(
        &coffee_uart.lifecycle, &coffee_idf_ops, NULL, configs,
        publish_lifecycle_view, NULL);

    if (start_result == COFFEE_OK) {
        state_lock();
        bool stop_before_release = coffee_uart.stop_requested;
        coffee_uart.start_committed = !stop_before_release;
        uint32_t run_generation = coffee_uart.run_generation;
        state_unlock();
        if (!stop_before_release) {
            const uint64_t admission_us =
                (uint64_t)esp_timer_get_time();
            capture_lock();
            const uint32_t capture_sequence_cutoff =
                coffee_uart.capture_sequence;
            capture_unlock();
            coffee_data_plane_stop_input_run_begin(
                run_generation, admission_us, capture_sequence_cutoff);
            state_lock();
            const bool still_committed = coffee_uart.start_committed &&
                !coffee_uart.stop_requested &&
                coffee_uart.async_fault == 0 &&
                coffee_uart.run_generation == run_generation;
            state_unlock();
            if (!still_committed)
                coffee_data_plane_stop_input_run_invalidate(run_generation);
        }
        if (!stop_before_release) {
            xEventGroupSetBits(coffee_uart.control_events,
                               COFFEE_EVENT_WORKERS_START);
        }
        signal_supervisor_start(start_result);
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
        } else if (coffee_uart.reservation.state ==
                   COFFEE_RESERVATION_PRECLAIMED) {
            coffee_reservation_release(&coffee_uart.reservation,
                                       idf_release_reservation, NULL);
        }
        signal_supervisor_start(start_result);
        if (lifecycle_resources_remain()) {
            supervisor_cleanup();
        }
    }

    finish_supervisor();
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
