static bool generated_command_running(void) {
    state_lock();
    bool running = coffee_client_running(
        coffee_uart.published_lifecycle.state, coffee_uart.start_committed,
        coffee_uart.stop_requested, coffee_uart.async_fault);
    state_unlock();
    return running;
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

int coffee_uart_tx_io(unsigned direction, uint8_t operation,
                      const coffee_uart_tx_t *tx, const coffee_control_event_t *event) {
    switch (operation) {
    case COFFEE_WORKER_IO_TX_BAUD:
        return coffee_uart.ports[tx->target].baudrate;
    case COFFEE_WORKER_IO_TX_TICKS:
        return (int)pdMS_TO_TICKS(tx->ticks);
    case COFFEE_WORKER_IO_TX_LOCK:
        if (!coffee_uart.tx_locks[tx->target]) return -1;
        return xSemaphoreTake(coffee_uart.tx_locks[tx->target], tx->ticks) == pdTRUE;
    case COFFEE_WORKER_IO_TX_UNLOCK:
        xSemaphoreGive(coffee_uart.tx_locks[tx->target]);
        return 1;
    case COFFEE_WORKER_IO_RUNNING:
        return generated_command_running();
    case COFFEE_WORKER_IO_STEAM:
        return coffee_data_plane_steam_water_ready();
    case COFFEE_WORKER_IO_TX_ENTER:
        state_lock(); return 1;
    case COFFEE_WORKER_IO_TX_LEAVE:
        state_unlock(); return 1;
    case COFFEE_WORKER_IO_TX_STATE: {
        state_lock();
        int flags = (coffee_uart.async_fault ? COFFEE_WORKER_IO_FAULTED : 0) |
                    (coffee_uart.stop_requested ? COFFEE_WORKER_IO_STOPPING : 0);
        state_unlock();
        return flags;
    }
    case COFFEE_WORKER_IO_TX_WRITE:
        return uart_tx_chars((uart_port_t)tx->target, (const char *)tx->bytes, (uint32_t)tx->length);
    case COFFEE_WORKER_IO_PAUSE:
        vTaskDelay(1);
        return 1;
    case COFFEE_WORKER_IO_TX_TIMEOUT:
        state_lock();
        coffee_uart.target_write_lock_timeouts++;
        state_unlock();
        return 1;
    case COFFEE_WORKER_IO_TX_BYTES:
        add_tx_bytes(direction, tx->count);
        return 1;
    case COFFEE_WORKER_IO_TX_RX:
        add_rx_bytes_with_latency(direction, tx->length, tx->rx_us, tx->end_us, tx->complete);
        return 1;
    case COFFEE_WORKER_IO_TX_GENERATED:
        add_generated_counters(direction, tx->length, tx->count);
        return 1;
    case COFFEE_WORKER_IO_TX_INCOMPLETE:
        add_rx_to_tx_incomplete(direction, tx->rx_us);
        return 1;
    case COFFEE_WORKER_IO_TX_LATENCY:
        state_lock();
        coffee_rx_to_tx_histogram_record(&coffee_uart.rx_to_tx_fifo[direction],
            tx->rx_us, tx->end_us, tx->complete);
        state_unlock();
        return 1;
    case COFFEE_WORKER_IO_TX_RAW:
        coffee_uart_record(direction, tx->origin, tx->bytes, tx->length, tx->count,
            tx->rx_us, tx->end_us, tx->wait_us, tx->measured, tx->enqueued, tx->flags);
        return 1;
    case COFFEE_WORKER_IO_TX_CONTROL:
        coffee_uart_record_control(event, tx->count, tx->end_us, tx->flags);
        return 1;
    default: return -1;
    }
}

void coffee_uart_lock_state(bool enter) {
    if (enter) state_lock();
    else state_unlock();
}

/* Caller holds control_lock. Publish the derived state-cache value before
 * releasing it so an older reader cannot overwrite a newer ownership change. */
static void control_sync_owned_mask_locked(void) {
#ifdef ESP_PLATFORM
    coffee_control_publish_routes(&COFFEE_CONTROL_CORE);
#else
    coffee_control_publish_routes(&COFFEE_CONTROL_CORE, coffee_uart_lock_state);
#endif
}

static void control_sync_owned_mask(void) {
    if (coffee_uart.control_lock == NULL ||
        xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
}

static void cancel_queued_generated_command(
    unsigned direction, const coffee_uart_transfer_t *command) {
    if (command == NULL || direction >= COFFEE_TRANSPORT_PORTS) return;
    state_lock();
    coffee_command_cancel(direction, command->id);
    state_unlock();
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

// A queue-set notification must be consumed from exactly that member.
static int receive_worker_member(unsigned direction, uint8_t operation,
                                  coffee_uart_transfer_t *transfer) {
    QueueSetHandle_t set = coffee_uart.worker_queue_sets[direction];
    QueueHandle_t commands = coffee_uart.command_queues[direction];
    if (set == NULL || commands == NULL) return COFFEE_WORKER_IO_BAD_MEMBER;
    QueueSetMemberHandle_t selected = xQueueSelectFromSet(
        set, operation == COFFEE_WORKER_IO_POLL ? 0 : pdMS_TO_TICKS(20));
    if (selected == NULL) return COFFEE_WORKER_IO_IDLE;
    if (selected == (QueueSetMemberHandle_t)commands)
        return xQueueReceive(commands, transfer, 0) == pdTRUE ?
            COFFEE_WORKER_IO_COMMAND : COFFEE_WORKER_IO_BAD_MEMBER;
    QueueHandle_t events = coffee_uart.events[direction];
    uart_event_t event;
    if (selected != (QueueSetMemberHandle_t)events ||
        xQueueReceive(events, &event, 0) != pdTRUE)
        return COFFEE_WORKER_IO_BAD_MEMBER;
    if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
        event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR) {
        transfer->fault = (uint8_t)event.type;
        return COFFEE_WORKER_IO_RX_ERROR;
    }
    return event.type == UART_DATA ? COFFEE_WORKER_IO_DATA : COFFEE_WORKER_IO_OTHER;
}

int coffee_uart_frame_io(unsigned direction, uint8_t operation,
                         coffee_uart_access_t *access, coffee_control_event_t *event) {
    switch (operation) {
    case COFFEE_WORKER_IO_BORROW:
        if (!coffee_uart.control_lock ||
            xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE)
            return 0;
        access->core = &COFFEE_CONTROL_CORE;
        access->ledger = &coffee_uart.control_ledger;
        return 1;
    case COFFEE_WORKER_IO_PUBLISH:
        control_sync_owned_mask_locked();
        return 1;
    case COFFEE_WORKER_IO_RETURN:
        xSemaphoreGive(coffee_uart.control_lock);
        return 1;
    case COFFEE_WORKER_IO_CLOCK:
        access->time_us = (uint64_t)esp_timer_get_time();
        return 1;
    case COFFEE_WORKER_IO_DROPPED:
        add_rx_bytes(direction, event->length);
        coffee_uart_record_control(event, 0,
            (uint64_t)esp_timer_get_time(), COFFEE_CAPTURE_COMPLETE);
        return 1;
    case COFFEE_WORKER_IO_STOP_FAILED:
        coffee_data_plane_preinfusion_stop_failed(event->preinfusion_shot_id,
            event->preinfusion_generation);
        return 1;
    case COFFEE_WORKER_IO_ABANDON:
        add_abandoned_bytes(access->count);
        return 1;
    default:
        return 0;
    }
}

static void worker_finish(unsigned direction) {
    SemaphoreHandle_t done = coffee_uart.worker_done[direction];
    if (done != NULL) {
        xSemaphoreGive(done);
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

static bool worker_take_lease(unsigned direction) {
    // The two semaphores and worker task are boot-lifetime objects. All
    // session queues are initialized before the supervisor grants a lease.
    while (xSemaphoreTake(coffee_uart.worker_start[direction], portMAX_DELAY)
           != pdTRUE) {}
    return true;
}

// The only entry from the receive task. Queue handles stay in their IDF
// adapter and may be used only between a start grant and completion.
int coffee_uart_worker_io(unsigned direction, uint8_t operation,
                          coffee_uart_transfer_t *transfer) {
    switch (operation) {
    case COFFEE_WORKER_IO_TAKE:
        return worker_take_lease(direction);
    case COFFEE_WORKER_IO_START: {
        state_lock();
        const int flags =
            (coffee_uart.start_committed ? COFFEE_WORKER_IO_COMMITTED : 0) |
            (coffee_uart.stop_requested ? COFFEE_WORKER_IO_STOPPING : 0) |
            (coffee_uart.async_fault ? COFFEE_WORKER_IO_FAULTED : 0);
        state_unlock();
        return flags;
    }
    case COFFEE_WORKER_IO_WAIT_START:
        return !(xEventGroupWaitBits(coffee_uart.control_events,
            COFFEE_EVENT_WORKERS_START | COFFEE_EVENT_WORKERS_STOP,
            pdFALSE, pdFALSE, portMAX_DELAY) & COFFEE_EVENT_WORKERS_STOP);
    case COFFEE_WORKER_IO_STOP:
        return stop_or_fault_requested();
    case COFFEE_WORKER_IO_SAMPLE:
        sample_worker_stack(direction);
        return 1;
    case COFFEE_WORKER_IO_WAIT:
    case COFFEE_WORKER_IO_POLL:
    case COFFEE_WORKER_IO_CANCEL:
        return receive_worker_member(direction, operation, transfer);
    case COFFEE_WORKER_IO_ENTER:
        state_lock();
        transfer->run_generation = coffee_uart.run_generation;
        return 1;
    case COFFEE_WORKER_IO_LEAVE:
        state_unlock();
        return 1;
    case COFFEE_WORKER_IO_CLEANUP:
        return coffee_uart_startup_prime_generated_command_allowed(
            (coffee_direction_t)direction);
    case COFFEE_WORKER_IO_RUNNING:
        return generated_command_running();
    case COFFEE_WORKER_IO_TX_FAULT:
        mark_worker_fault(transfer->fault);
        return 1;
    case COFFEE_WORKER_IO_RX_ERROR:
        report_rx_error(direction, transfer->fault);
        return 1;
    case COFFEE_WORKER_IO_REFRESH:
        control_sync_owned_mask();
        return 1;
    case COFFEE_WORKER_IO_PAUSE:
        vTaskDelay(1);
        return 1;
    case COFFEE_WORKER_IO_READ: {
        const int count = uart_read_bytes((uart_port_t)direction,
            transfer->bytes, sizeof(transfer->bytes), 0);
        if (count > 0) transfer->time_us = (uint64_t)esp_timer_get_time();
        return count;
    }
    case COFFEE_WORKER_IO_STEAM:
        return coffee_data_plane_steam_water_ready();
    case COFFEE_WORKER_IO_FINISH:
        worker_finish(direction);
        return 1;
    case COFFEE_WORKER_IO_READ_ERROR:
        report_rx_error(direction, 0xff);
        return 1;
    default:
        mark_worker_fault(COFFEE_ERR_TX_IO);
        return 0;
    }
}
