static int write_fifo_some(void *context, const uint8_t *bytes,
                           size_t length) {
    coffee_tx_context_t *tx = context;
    int result = uart_tx_chars((uart_port_t)tx->tx_port,
                               (const char *)bytes, (uint32_t)length);
    if (result > 0) {
        add_tx_bytes(tx->direction, (uint32_t)result);
    }
    return result;
}

static bool abort_tx_on_fault(void *context) {
    coffee_tx_context_t *tx = context;
    state_lock();
    bool abort = coffee_uart.async_fault != 0;
    // Detach blocks admission under the TX lock. Let a frame already on the
    // wire finish while the old session drains.
    if (tx->origin == COFFEE_ORIGIN_GENERATED && coffee_uart.stop_requested) {
        abort = true;
    }
    state_unlock();
    return abort;
}

static bool generated_command_running(void) {
    state_lock();
    bool running = coffee_uart.published_lifecycle.state == COFFEE_STATE_RUNNING &&
        coffee_uart.start_committed && !coffee_uart.stop_requested &&
        coffee_uart.async_fault == 0 && coffee_uart.runtime_id[0] != '\0';
    state_unlock();
    return running;
}

static bool lock_target_port(void *context, uint32_t wait_steps) {
    coffee_tx_context_t *tx = context;
    uint64_t lock_started_us = (uint64_t)esp_timer_get_time();
    if (tx->lock == NULL) {
        return false;
    }
    BaseType_t locked = xSemaphoreTake(tx->lock, (TickType_t)wait_steps);
    uint64_t lock_finished_us = (uint64_t)esp_timer_get_time();
    tx->tx_lock_wait_us += lock_finished_us - lock_started_us;
    tx->tx_lock_wait_measured = true;
    if (tx->has_control_event) {
        tx->control_event->tx_lock_wait_us = tx->tx_lock_wait_us;
        tx->control_event->timing_flags |= COFFEE_TIMING_TX_LOCK_WAIT;
    }
    if (locked != pdTRUE) return false;
    if (tx->origin == COFFEE_ORIGIN_GENERATED && !generated_command_running()) {
        tx->stopped_before_write = true;
        xSemaphoreGive(tx->lock);
        return false;
    }
    if (tx->origin == COFFEE_ORIGIN_GENERATED && !tx->has_control_event) {
        state_lock();
        bool owned = (coffee_uart.control_owned_mask &
                      (1U << tx->direction)) != 0;
        state_unlock();
        if (owned) {
            tx->control_owned_rejection = true;
            xSemaphoreGive(tx->lock);
            return false;
        }
    }
    if (tx->has_control_event) {
        steam_water_prepare_event(tx->control_event);
        if (coffee_uart.control_lock == NULL ||
            xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
            tx->stopped_before_write = true;
            xSemaphoreGive(tx->lock);
            return false;
        }
        bool authorized = coffee_control_authorize_event(
            &COFFEE_CONTROL_CORE, tx->control_event,
            (uint64_t)esp_timer_get_time());
        xSemaphoreGive(coffee_uart.control_lock);
        if (!authorized && tx->control_event->injection) {
            tx->stopped_before_write = true;
            xSemaphoreGive(tx->lock);
            return false;
        }
        tx->bytes = tx->control_event->output;
        tx->length = tx->control_event->output_length;
    }
    return true;
}

static void unlock_target_port(void *context) {
    coffee_tx_context_t *tx = context;
    xSemaphoreGive(tx->lock);
}

static void pause_one_tick(void *context) {
    (void)context;
    vTaskDelay(1);
}

static uint32_t max_idle_steps(unsigned baudrate, size_t bytes) {
    uint64_t wire_ms = ((uint64_t)bytes * 10U * 1000U + baudrate - 1U) /
        baudrate;
    uint64_t budget_ms = wire_ms + 250U;
    TickType_t ticks = pdMS_TO_TICKS((uint32_t)budget_ms);
    if (ticks < 1) {
        ticks = 1;
    }
    if (ticks > pdMS_TO_TICKS(2500)) {
        ticks = pdMS_TO_TICKS(2500);
    }
    return (uint32_t)ticks;
}

static void report_rx_error(unsigned direction, uint8_t event_type) {
    coffee_error_t fault = COFFEE_ERR_TX_IO;
    state_lock();
    if (event_type == UART_FIFO_OVF || event_type == UART_BUFFER_FULL) {
        coffee_uart.rx_overruns++;
        fault = COFFEE_ERR_TX_IO;
    } else if (event_type == UART_FRAME_ERR) {
        coffee_uart.framing_errors++;
    } else if (event_type == UART_PARITY_ERR) {
        coffee_uart.parity_errors++;
    } else {
        coffee_uart.read_errors++;
    }
    state_unlock();
    (void)direction;
    mark_worker_fault((uint8_t)fault);
}

static coffee_capture_flags_t capture_flag_for_result(
    coffee_forward_result_t result) {
    switch (result) {
        case COFFEE_FORWARD_COMPLETE:
            return COFFEE_CAPTURE_COMPLETE;
        case COFFEE_FORWARD_STALLED:
        case COFFEE_FORWARD_LOCK_TIMEOUT:
            return COFFEE_CAPTURE_TX_STALLED;
        case COFFEE_FORWARD_CANCELLED:
            return COFFEE_CAPTURE_CANCELLED;
        case COFFEE_FORWARD_IO_ERROR:
        case COFFEE_FORWARD_INVALID_WRITE:
        default:
            return COFFEE_CAPTURE_TX_ERROR;
    }
}

static void finish_target_write(void *context,
                                coffee_forward_result_t result,
                                size_t enqueued) {
    coffee_tx_context_t *tx = context;
    uint64_t tx_enqueued_us = (uint64_t)esp_timer_get_time();
    if (tx->origin == COFFEE_ORIGIN_MIRRORED ||
        tx->origin == COFFEE_ORIGIN_CONTROL) {
        const bool complete = result == COFFEE_FORWARD_COMPLETE &&
                              enqueued == tx->length;
        add_rx_bytes_with_latency(tx->direction, (uint32_t)tx->length,
                                  tx->rx_read_us, tx_enqueued_us, complete);
        tx->rx_to_tx_accounted = tx->rx_read_us != 0;
    } else {
        add_generated_counters(tx->direction, (uint32_t)tx->length,
                               (uint32_t)enqueued);
        if (tx->rx_read_us != 0) {
            const bool complete = result == COFFEE_FORWARD_COMPLETE &&
                                  enqueued == tx->length;
            state_lock();
            coffee_rx_to_tx_histogram_record(
                &coffee_uart.rx_to_tx_fifo[tx->direction], tx->rx_read_us,
                tx_enqueued_us, complete);
            state_unlock();
            tx->rx_to_tx_accounted = true;
        }
    }
    if (tx->has_control_event) {
        tx->control_event->tx_fifo_enqueued_us = tx_enqueued_us;
        tx->control_event->timing_flags |= COFFEE_TIMING_TX_ENQUEUE;
        tx->record = record_control_capture(tx->control_event, enqueued,
            tx_enqueued_us, capture_flag_for_result(result));
    } else {
        tx->record = record_capture(tx->direction, tx->origin, tx->bytes,
                                    tx->length, enqueued, tx->rx_read_us,
                                    tx_enqueued_us,
                                    tx->tx_lock_wait_us,
                                    tx->tx_lock_wait_measured, true,
                                    capture_flag_for_result(result));
    }
    tx->record_created = true;
}

static coffee_forward_result_t forward_target_chunk(
    unsigned direction, const uint8_t *bytes, size_t length,
    coffee_capture_origin_t origin, uint64_t rx_read_us,
    size_t *enqueued_out, uint64_t *tx_fifo_enqueued_us_out) {
    unsigned target_port = direction == COFFEE_DIR_LCC_TO_GICAR ? 1 : 0;
    coffee_tx_context_t tx = {
        .direction = direction,
        .tx_port = target_port,
        .origin = origin,
        .lock = coffee_uart.tx_locks[target_port],
        .bytes = bytes,
        .rx_read_us = rx_read_us,
        .length = length,
    };
    size_t enqueued = 0;
    uint32_t wait_steps = max_idle_steps(
        coffee_uart.ports[target_port].baudrate, length);
    coffee_forward_result_t result = coffee_forward_serialized_chunk(
        (coffee_direction_t)direction, bytes, length, wait_steps, wait_steps,
        lock_target_port, unlock_target_port, write_fifo_some,
        abort_tx_on_fault, pause_one_tick, finish_target_write, &tx,
        &enqueued);

    if (result == COFFEE_FORWARD_LOCK_TIMEOUT) {
        if (tx.control_owned_rejection) {
            result = COFFEE_FORWARD_CONTROL_OWNED;
        } else if (tx.stopped_before_write) {
            result = COFFEE_FORWARD_CANCELLED;
        } else {
            state_lock();
            coffee_uart.target_write_lock_timeouts++;
            state_unlock();
            if (origin == COFFEE_ORIGIN_MIRRORED) {
                add_rx_bytes_with_latency(direction, (uint32_t)length,
                                          rx_read_us, 0, false);
                tx.rx_to_tx_accounted = rx_read_us != 0;
            } else {
                add_generated_counters(direction, (uint32_t)length, 0);
            }
            tx.record = record_capture(
                direction, origin, bytes, length, 0, rx_read_us,
                (uint64_t)esp_timer_get_time(), tx.tx_lock_wait_us,
                tx.tx_lock_wait_measured, false,
                COFFEE_CAPTURE_TX_STALLED);
            tx.record_created = true;
        }
    }
    if (!tx.rx_to_tx_accounted) {
        add_rx_to_tx_incomplete(direction, rx_read_us);
        tx.rx_to_tx_accounted = rx_read_us != 0;
    }
    if (tx_fifo_enqueued_us_out != NULL) {
        *tx_fifo_enqueued_us_out = tx.record_created ?
            tx.record.tx_fifo_enqueued_us : 0;
    }
    if (enqueued_out != NULL) {
        *enqueued_out = enqueued;
    }
    return result;
}

static bool steam_mode_interception_required(void) {
    const bool active = coffee_data_plane_steam_water_ready();
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const bool admitted = coffee_control_steam_water_mode_update(
        &COFFEE_CONTROL_CORE, active, (uint64_t)esp_timer_get_time());
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    return admitted;
}

/* Recheck the data-plane inputs before authorizing a queued frame. */
static void steam_water_prepare_event(const coffee_control_event_t *event) {
    if (event == NULL || event->steam_water_generation == 0) return;
    if (coffee_data_plane_steam_water_ready()) return;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        if (coffee_control_authority(&COFFEE_CONTROL_CORE).water_generation ==
                event->steam_water_generation) {
            (void)coffee_control_steam_water_mode_update(
                &COFFEE_CONTROL_CORE, false,
                (uint64_t)esp_timer_get_time());
            control_sync_owned_mask_locked();
        }
        xSemaphoreGive(coffee_uart.control_lock);
    }
}

static coffee_forward_result_t forward_control_frame(
    coffee_control_event_t *event, coffee_capture_record_t *record_out,
    size_t *enqueued_out) {
    unsigned direction = event->direction;
    unsigned target_port = direction == COFFEE_DIR_LCC_TO_GICAR ? 1 : 0;
    coffee_tx_context_t tx = {
        .direction = direction,
        .tx_port = target_port,
        .origin = event->injection ? COFFEE_ORIGIN_GENERATED :
            COFFEE_ORIGIN_CONTROL,
        .lock = coffee_uart.tx_locks[target_port],
        .bytes = event->output,
        .rx_read_us = event->rx_us,
        .length = event->output_length,
        .has_control_event = true,
        .control_event = event,
    };
    size_t enqueued = 0;
    uint32_t wait_steps = max_idle_steps(
        coffee_uart.ports[target_port].baudrate, event->output_length);
    coffee_forward_result_t result = coffee_forward_serialized_chunk(
        (coffee_direction_t)direction, event->output,
        event->output_length,
        wait_steps, wait_steps, lock_target_port, unlock_target_port,
        write_fifo_some, abort_tx_on_fault, pause_one_tick,
        finish_target_write, &tx, &enqueued);
    if (result == COFFEE_FORWARD_LOCK_TIMEOUT && tx.stopped_before_write) {
        result = COFFEE_FORWARD_CANCELLED;
    }
    if (result == COFFEE_FORWARD_LOCK_TIMEOUT && !tx.stopped_before_write) {
        state_lock();
        coffee_uart.target_write_lock_timeouts++;
        state_unlock();
        add_rx_bytes_with_latency(direction, event->length,
                                  tx.rx_read_us, 0, false);
        tx.rx_to_tx_accounted = tx.rx_read_us != 0;
        event->tx_lock_wait_us = tx.tx_lock_wait_us;
        event->timing_flags |= COFFEE_TIMING_TX_LOCK_WAIT;
        tx.record = record_control_capture(event, 0,
            (uint64_t)esp_timer_get_time(), COFFEE_CAPTURE_TX_STALLED);
        tx.record_created = true;
    }
    if (!tx.rx_to_tx_accounted) {
        add_rx_to_tx_incomplete(direction, tx.rx_read_us);
        tx.rx_to_tx_accounted = tx.rx_read_us != 0;
    }
    if (record_out != NULL && tx.record_created) *record_out = tx.record;
    if (enqueued_out != NULL) *enqueued_out = enqueued;
    return result;
}

static bool forward_read_chunk(unsigned direction, const uint8_t *bytes,
                              size_t length, uint64_t rx_read_us);
static bool service_control_direction(unsigned direction);

/* Caller holds control_lock. Publish the derived state-cache value before
 * releasing it so an older reader cannot overwrite a newer ownership change. */
static void control_sync_owned_mask_locked(void) {
    uint8_t mask = 0;
    uint8_t startup_prime_monitor_mask = 0;
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        if (coffee_control_direction_enabled(
                &COFFEE_CONTROL_CORE, (coffee_direction_t)direction)) {
            mask |= (uint8_t)(1U << direction);
        }
        if (coffee_control_startup_prime_observes_direction(
                &COFFEE_CONTROL_CORE, (coffee_direction_t)direction)) {
            startup_prime_monitor_mask |= (uint8_t)(1U << direction);
        }
    }
    state_lock();
    coffee_uart.control_owned_mask = mask;
    coffee_uart.startup_prime_monitor_mask = startup_prime_monitor_mask;
    state_unlock();
}

static void control_sync_owned_mask(void) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
}

static bool flush_control_raw(unsigned direction, uint8_t *raw,
                              size_t *raw_length, uint64_t rx_read_us) {
    if (*raw_length == 0) return true;
    bool complete = forward_read_chunk(direction, raw, *raw_length, rx_read_us);
    *raw_length = 0;
    return complete;
}

static void complete_control_event(const coffee_control_event_t *event) {
    if (event == NULL || event->frame_id == 0 ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    coffee_control_complete_event(&COFFEE_CONTROL_CORE, event);
    xSemaphoreGive(coffee_uart.control_lock);
}

static bool forward_control_service_event(coffee_control_event_t *event) {
    if (event == NULL || !event->ready) return true;
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const bool authorized = coffee_control_authorize_event(
        &COFFEE_CONTROL_CORE, event, (uint64_t)esp_timer_get_time());
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
    if (!authorized || event->dropped || event->output_length == 0) {
        complete_control_event(event);
        control_sync_owned_mask();
        return true;
    }
    size_t enqueued = 0;
    const coffee_forward_result_t result = forward_control_frame(
        event, NULL, &enqueued);
    event->tx_succeeded = result == COFFEE_FORWARD_COMPLETE;
    complete_control_event(event);
    control_sync_owned_mask();
    if (result == COFFEE_FORWARD_COMPLETE ||
        result == COFFEE_FORWARD_CANCELLED) return true;
    add_abandoned_bytes(event->output_length - enqueued);
    mark_worker_fault(result == COFFEE_FORWARD_STALLED ||
                      result == COFFEE_FORWARD_LOCK_TIMEOUT ?
                      COFFEE_ERR_TX_STALLED : COFFEE_ERR_TX_IO);
    return false;
}

static bool send_boundary_injection(unsigned direction,
                                    uint32_t boundary_frame_id) {
    coffee_control_event_t injection = {0};
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    bool queued = coffee_control_take_injection(&COFFEE_CONTROL_CORE,
        (coffee_direction_t)direction, boundary_frame_id,
        (uint64_t)esp_timer_get_time(), &injection);
    if (queued) control_sync_injection_receipt(direction);
    bool authorized = queued && coffee_control_authorize_event(
        &COFFEE_CONTROL_CORE, &injection, (uint64_t)esp_timer_get_time());
    xSemaphoreGive(coffee_uart.control_lock);
    if (!queued) return true;
    if (!authorized) {
        if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
            coffee_control_finish_injection(&COFFEE_CONTROL_CORE,
                (coffee_direction_t)direction, injection.request_id, 0,
                false, true);
            control_sync_injection_receipt(direction);
            xSemaphoreGive(coffee_uart.control_lock);
        }
        return true;
    }
    size_t enqueued = 0;
    coffee_forward_result_t result = forward_control_frame(
        &injection, NULL, &enqueued);
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) == pdTRUE) {
        coffee_control_finish_injection(&COFFEE_CONTROL_CORE,
            (coffee_direction_t)direction, injection.request_id, enqueued,
            result == COFFEE_FORWARD_COMPLETE,
            result == COFFEE_FORWARD_CANCELLED);
        control_sync_injection_receipt(direction);
        xSemaphoreGive(coffee_uart.control_lock);
    }
    if (result == COFFEE_FORWARD_COMPLETE ||
        result == COFFEE_FORWARD_CANCELLED) return true;
    add_abandoned_bytes(injection.output_length - enqueued);
    mark_worker_fault(result == COFFEE_FORWARD_STALLED ||
                      result == COFFEE_FORWARD_LOCK_TIMEOUT ?
                      COFFEE_ERR_TX_STALLED : COFFEE_ERR_TX_IO);
    return false;
}

static bool forward_control_input(unsigned direction, const uint8_t *bytes,
                                  size_t length, uint64_t rx_read_us) {
    uint8_t raw[COFFEE_TRANSPORT_CHUNK_BYTES];
    size_t raw_length = 0;
    for (size_t offset = 0; offset < length; offset++) {
        bool consumed = false;
        do {
            coffee_control_event_t event = {0};
            bool ready = false;
            if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
                return false;
            }
            ready = coffee_control_feed_byte(&COFFEE_CONTROL_CORE,
                (coffee_direction_t)direction, bytes[offset], rx_read_us,
                &event, &consumed);
            if (ready && event.control_action) {
                event.rule_processed_us = (uint64_t)esp_timer_get_time();
                event.timing_flags |= COFFEE_TIMING_RULE_PROCESSED;
            }
            control_sync_injection_receipt(direction);
            xSemaphoreGive(coffee_uart.control_lock);
            if (ready) {
                if (!event.control_action) {
                    for (unsigned i = 0; i < event.output_length; i++) {
                        raw[raw_length++] = event.output[i];
                        if (raw_length == sizeof(raw) &&
                            !flush_control_raw(direction, raw, &raw_length,
                                               rx_read_us)) {
                            return false;
                        }
                    }
                } else {
                    if (!flush_control_raw(direction, raw, &raw_length,
                                           rx_read_us)) return false;
                    steam_water_prepare_event(&event);
                    if (xSemaphoreTake(coffee_uart.control_lock,
                                       portMAX_DELAY) != pdTRUE) return false;
                    bool authorized = coffee_control_authorize_event(
                        &COFFEE_CONTROL_CORE, &event,
                        (uint64_t)esp_timer_get_time());
                    xSemaphoreGive(coffee_uart.control_lock);
                    if (!authorized && event.dropped) {
                        return false;
                    }
                    if (event.dropped) {
                        add_rx_bytes(direction, event.length);
                        record_control_capture(&event, 0,
                            (uint64_t)esp_timer_get_time(), COFFEE_CAPTURE_COMPLETE);
                        complete_control_event(&event);
                    } else {
                        size_t enqueued = 0;
                        coffee_forward_result_t result = forward_control_frame(
                            &event, NULL, &enqueued);
                        event.tx_succeeded =
                            result == COFFEE_FORWARD_COMPLETE;
                        if (result != COFFEE_FORWARD_COMPLETE) {
                            if (event.preinfusion_stop &&
                                result != COFFEE_FORWARD_CANCELLED) {
                                coffee_data_plane_preinfusion_stop_failed(
                                    event.preinfusion_shot_id,
                                    event.preinfusion_generation);
                            }
                            complete_control_event(&event);
                            add_abandoned_bytes(event.output_length - enqueued);
                            mark_worker_fault(result == COFFEE_FORWARD_STALLED ||
                                result == COFFEE_FORWARD_LOCK_TIMEOUT ?
                                COFFEE_ERR_TX_STALLED : COFFEE_ERR_TX_IO);
                            return false;
                        }
                        complete_control_event(&event);
                    }
                    if (event.frame_id != 0 &&
                        !send_boundary_injection(direction, event.frame_id)) {
                        return false;
                    }
                }
            }
            control_sync_owned_mask();
        } while (!consumed);
    }
    return flush_control_raw(direction, raw, &raw_length, rx_read_us);
}

static bool forward_read_chunk(unsigned direction, const uint8_t *bytes,
                               size_t length, uint64_t rx_read_us) {
    size_t enqueued = 0;
    coffee_forward_result_t result = forward_target_chunk(
        direction, bytes, length, COFFEE_ORIGIN_MIRRORED, rx_read_us,
        &enqueued, NULL);

    if (result == COFFEE_FORWARD_COMPLETE) {
        return true;
    }
    add_abandoned_bytes(length - enqueued);
    mark_worker_fault(result == COFFEE_FORWARD_STALLED ||
                      result == COFFEE_FORWARD_LOCK_TIMEOUT ?
                      COFFEE_ERR_TX_STALLED : COFFEE_ERR_TX_IO);
    return false;
}

static void command_receipt_update(uint32_t id, uint8_t state,
                                   size_t enqueued, uint8_t error,
                                   uint64_t tx_fifo_enqueued_us) {
    state_lock();
    for (unsigned i = 0; i < COFFEE_COMMAND_RECEIPTS; i++) {
        coffee_command_receipt_t *receipt = &coffee_uart.command_receipts[i];
        if (receipt->id == id) {
            receipt->state = state;
            receipt->enqueued = (uint16_t)enqueued;
            receipt->error = error;
            receipt->queue_to_tx_fifo_valid = false;
            if (enqueued != 0 && tx_fifo_enqueued_us != 0 &&
                tx_fifo_enqueued_us >= receipt->queued_at_us) {
                uint64_t elapsed = tx_fifo_enqueued_us - receipt->queued_at_us;
                receipt->queue_to_tx_fifo_us = elapsed > UINT32_MAX ?
                    UINT32_MAX : (uint32_t)elapsed;
                receipt->queue_to_tx_fifo_valid = true;
            }
            break;
        }
    }
    state_unlock();
}

static void generated_command_remove_pending_locked(unsigned direction) {
    coffee_generated_admission_dequeued(
        &coffee_uart.generated_admission, (coffee_direction_t)direction);
}

static void cancel_queued_generated_command(
    unsigned direction, const coffee_generated_command_t *command) {
    if (command == NULL || direction >= COFFEE_TRANSPORT_PORTS) return;
    state_lock();
    generated_command_remove_pending_locked(direction);
    state_unlock();
    command_receipt_update(command->id, 4, 0, COFFEE_ERR_CANCELLED, 0);
}

static bool coffee_uart_startup_prime_generated_command_allowed(
    coffee_direction_t direction) {
    if (direction != COFFEE_DIR_LCC_TO_GICAR ||
        coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
        return false;
    const bool allowed =
        coffee_control_startup_prime_generated_command_allowed(
            &COFFEE_CONTROL_CORE, direction,
            (uint64_t)esp_timer_get_time());
    xSemaphoreGive(coffee_uart.control_lock);
    return allowed;
}

static void complete_generated_command(unsigned direction,
                                       const coffee_generated_command_t *command) {
    if (command == NULL || direction >= COFFEE_TRANSPORT_PORTS) return;
    uint8_t direction_bit = (uint8_t)(1U << direction);
    state_lock();
    generated_command_remove_pending_locked(direction);
    coffee_uart.control_inflight_mask |= direction_bit;
    uint32_t run_generation = coffee_uart.run_generation;
    bool control_owned = (coffee_uart.control_owned_mask & direction_bit) != 0;
    state_unlock();

    if (control_owned &&
        coffee_uart_startup_prime_generated_command_allowed(
            (coffee_direction_t)direction)) {
        if (!service_control_direction(direction)) {
            state_lock();
            coffee_uart.control_inflight_mask &= (uint8_t)~direction_bit;
            state_unlock();
            return;
        }
        state_lock();
        control_owned = (coffee_uart.control_owned_mask & direction_bit) != 0;
        state_unlock();
    }

    if (command->direction != direction) {
        command_receipt_update(command->id, 4, 0, COFFEE_ERR_TX_IO, 0);
        state_lock();
        coffee_uart.control_inflight_mask &= (uint8_t)~direction_bit;
        state_unlock();
        mark_worker_fault(COFFEE_ERR_TX_IO);
        return;
    }
    if (control_owned) {
        command_receipt_update(command->id, 4, 0,
                               COFFEE_ERR_CONTROL_OWNS_TARGET, 0);
        state_lock();
        coffee_uart.control_inflight_mask &= (uint8_t)~direction_bit;
        state_unlock();
        return;
    }
    if (command->run_generation != run_generation ||
        !generated_command_running()) {
        command_receipt_update(command->id, 4, 0, COFFEE_ERR_CANCELLED, 0);
        state_lock();
        coffee_uart.control_inflight_mask &= (uint8_t)~direction_bit;
        state_unlock();
        return;
    }

    size_t enqueued = 0;
    uint64_t tx_fifo_enqueued_us = 0;
    coffee_forward_result_t result = forward_target_chunk(
        direction, command->bytes, command->length,
        COFFEE_ORIGIN_GENERATED, 0, &enqueued,
        &tx_fifo_enqueued_us);
    uint8_t receipt_state = result == COFFEE_FORWARD_COMPLETE ? 2 :
        enqueued != 0 ? 3 : 4;
    uint8_t error = result == COFFEE_FORWARD_COMPLETE ? COFFEE_OK :
        result == COFFEE_FORWARD_CONTROL_OWNED ?
            COFFEE_ERR_CONTROL_OWNS_TARGET :
        result == COFFEE_FORWARD_LOCK_TIMEOUT ? COFFEE_ERR_BUSY :
        result == COFFEE_FORWARD_CANCELLED ? COFFEE_ERR_CANCELLED :
        result == COFFEE_FORWARD_STALLED ? COFFEE_ERR_TX_STALLED :
        COFFEE_ERR_TX_IO;
    command_receipt_update(command->id, receipt_state, enqueued, error,
                           tx_fifo_enqueued_us);
    state_lock();
    coffee_uart.control_inflight_mask &= (uint8_t)~direction_bit;
    state_unlock();
    if (result == COFFEE_FORWARD_STALLED ||
        result == COFFEE_FORWARD_IO_ERROR ||
        result == COFFEE_FORWARD_INVALID_WRITE) {
        mark_worker_fault(result == COFFEE_FORWARD_STALLED ?
                          COFFEE_ERR_TX_STALLED : COFFEE_ERR_TX_IO);
    }
}

static void cancel_worker_commands_before_exit(unsigned direction) {
    if (direction >= COFFEE_TRANSPORT_PORTS) return;
    QueueSetHandle_t queue_set = coffee_uart.worker_queue_sets[direction];
    QueueHandle_t commands = coffee_uart.command_queues[direction];
    QueueHandle_t events = coffee_uart.events[direction];
    for (;;) {
        state_lock();
        uint8_t submitters =
            coffee_uart.generated_admission.submitters[direction];
        uint8_t pending =
            coffee_uart.generated_admission.pending_by_direction[direction];
        state_unlock();
        if (submitters != 0) {
            vTaskDelay(1);
            continue;
        }
        if (pending == 0) return;
        if (queue_set == NULL || commands == NULL) return;
        QueueSetMemberHandle_t selected = xQueueSelectFromSet(
            queue_set, pdMS_TO_TICKS(20));
        if (selected == (QueueSetMemberHandle_t)commands) {
            coffee_generated_command_t command;
            if (xQueueReceive(commands, &command, 0) == pdTRUE) {
                cancel_queued_generated_command(direction, &command);
            }
            continue;
        }
        if (selected == (QueueSetMemberHandle_t)events && events != NULL) {
            uart_event_t event;
            (void)xQueueReceive(events, &event, 0);
        }
    }
}

static bool process_selected_worker_member(
    unsigned direction, QueueSetMemberHandle_t selected) {
    if (direction >= COFFEE_TRANSPORT_PORTS || selected == NULL) return false;
    QueueHandle_t commands = coffee_uart.command_queues[direction];
    QueueHandle_t events = coffee_uart.events[direction];
    if (selected == (QueueSetMemberHandle_t)commands && commands != NULL) {
        coffee_generated_command_t command;
        if (xQueueReceive(commands, &command, 0) != pdTRUE) return false;
        complete_generated_command(direction, &command);
        return true;
    }
    if (selected == (QueueSetMemberHandle_t)events && events != NULL) {
        uart_event_t event;
        if (xQueueReceive(events, &event, 0) != pdTRUE) return false;
        if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
            event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR) {
            report_rx_error(direction, (uint8_t)event.type);
            return false;
        }
        return true;
    }
    return false;
}

static bool service_control_direction(unsigned direction) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        return true;
    }
    coffee_control_event_t expired = {0};
    bool ready = coffee_control_service_direction(
        &COFFEE_CONTROL_CORE, (coffee_direction_t)direction,
        (uint64_t)esp_timer_get_time(), &expired);
    control_sync_injection_receipt(direction);
    xSemaphoreGive(coffee_uart.control_lock);
    control_sync_owned_mask();
    if (ready && expired.startup_prime_off)
        return forward_control_service_event(&expired);
    return !ready || forward_read_chunk(direction, expired.output,
                                         expired.output_length,
                                         expired.rx_us);
}

static void worker_finish(unsigned direction) {
    if (coffee_uart.control_lock != NULL) {
        for (unsigned i = 0; i < 2; i++) {
            coffee_control_event_t pending = {0};
            if (xSemaphoreTake(coffee_uart.control_lock,
                               portMAX_DELAY) != pdTRUE) break;
            bool ready = coffee_control_service_direction(
                &COFFEE_CONTROL_CORE, (coffee_direction_t)direction,
                (uint64_t)esp_timer_get_time(), &pending);
            control_sync_injection_receipt(direction);
            xSemaphoreGive(coffee_uart.control_lock);
            if (!ready) break;
            if (pending.startup_prime_off) {
                if (!forward_control_service_event(&pending)) break;
            } else if (pending.output_length != 0 &&
                !forward_read_chunk(direction, pending.output,
                                    pending.output_length, pending.rx_us)) {
                break;
            }
        }
        control_sync_owned_mask();
    }
    cancel_worker_commands_before_exit(direction);
    SemaphoreHandle_t done = coffee_uart.worker_done[direction];
    if (done != NULL) {
        xSemaphoreGive(done);
    }
    // The supervisor releases the PSRAM stack after consuming the completion.
    vTaskSuspend(NULL);
}

static bool wait_for_start(unsigned direction) {
    (void)direction;
    for (;;) {
        state_lock();
        bool committed = coffee_uart.start_committed;
        bool stop = coffee_uart.stop_requested || coffee_uart.async_fault != 0;
        state_unlock();
        if (committed) {
            return true;
        }
        if (stop) {
            return false;
        }
        EventBits_t events = xEventGroupWaitBits(
            coffee_uart.control_events,
            COFFEE_EVENT_WORKERS_START | COFFEE_EVENT_WORKERS_STOP,
            pdFALSE, pdFALSE, portMAX_DELAY);
        if ((events & COFFEE_EVENT_WORKERS_STOP) != 0) {
            return false;
        }
    }
}

static void sample_worker_stack(unsigned direction) {
    if (direction >= COFFEE_TRANSPORT_PORTS) return;
    // ESP-IDF reports its stack high-water mark in bytes. This metric is
    // observational only and never changes forwarding or lifecycle behavior.
    uint32_t free_bytes =
        (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    state_lock();
    if (free_bytes < coffee_uart.worker_stack_min_free_bytes[direction]) {
        coffee_uart.worker_stack_min_free_bytes[direction] = free_bytes;
    }
    state_unlock();
}

static void native_worker(void *arg) {
    coffee_worker_arg_t *worker = arg;
    unsigned direction = worker->direction;
    unsigned source_port = direction;
    QueueHandle_t events = coffee_uart.events[source_port];
    QueueHandle_t commands = coffee_uart.command_queues[direction];
    QueueSetHandle_t queue_set = coffee_uart.worker_queue_sets[direction];
    if (!wait_for_start(direction)) {
        worker_finish(direction);
        return;
    }
    sample_worker_stack(direction);

    uint8_t buffer[COFFEE_TRANSPORT_CHUNK_BYTES];
    while (!stop_or_fault_requested()) {
        QueueSetMemberHandle_t selected = xQueueSelectFromSet(
            queue_set, pdMS_TO_TICKS(20));
        if (selected == NULL) {
            if (!service_control_direction(direction)) break;
            sample_worker_stack(direction);
            continue;
        }
        if (selected == (QueueSetMemberHandle_t)commands) {
            if (!process_selected_worker_member(direction, selected)) {
                mark_worker_fault(COFFEE_ERR_TX_IO);
                break;
            }
            if (!service_control_direction(direction)) break;
            sample_worker_stack(direction);
            continue;
        }
        if (selected != (QueueSetMemberHandle_t)events) {
            mark_worker_fault(COFFEE_ERR_TX_IO);
            break;
        }
        uart_event_t event;
        if (xQueueReceive(events, &event, 0) != pdTRUE) {
            mark_worker_fault(COFFEE_ERR_TX_IO);
            break;
        }
        if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
            event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR) {
            report_rx_error(direction, (uint8_t)event.type);
            break;
        }
        if (event.type != UART_DATA) {
            sample_worker_stack(direction);
            continue;
        }

        for (;;) {
            if (stop_or_fault_requested()) {
                break;
            }
            int count = uart_read_bytes((uart_port_t)source_port, buffer,
                                        sizeof(buffer), 0);
            if (count < 0) {
                report_rx_error(direction, 0xff);
                break;
            }
            if (count == 0) {
                break;
            }
            uint64_t rx_read_us = (uint64_t)esp_timer_get_time();
            state_lock();
            bool controlled =
                ((coffee_uart.control_owned_mask |
                  coffee_uart.startup_prime_monitor_mask) &
                 (1U << direction)) != 0;
            state_unlock();
            controlled = steam_mode_interception_required() || controlled;
            bool forwarded = controlled ?
                forward_control_input(direction, buffer, (size_t)count,
                                      rx_read_us) :
                forward_read_chunk(direction, buffer, (size_t)count,
                                   rx_read_us);
            if (!forwarded) {
                break;
            }
            QueueSetMemberHandle_t ready = xQueueSelectFromSet(queue_set, 0);
            if (ready != NULL &&
                !process_selected_worker_member(direction, ready)) {
                mark_worker_fault(COFFEE_ERR_TX_IO);
                break;
            }
        }
        if (!service_control_direction(direction)) break;
        sample_worker_stack(direction);
    }
    sample_worker_stack(direction);
    worker_finish(direction);
}
