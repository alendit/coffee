static void state_lock(void) {
    portENTER_CRITICAL(&coffee_uart.state_mux);
}

static void state_unlock(void) {
    portEXIT_CRITICAL(&coffee_uart.state_mux);
}

static void cancel_queued_generated_command(
    unsigned direction, const coffee_generated_command_t *command);
static bool drain_worker_queue_set(unsigned direction);
static bool detach_worker_queue_members(unsigned direction);

static bool ensure_worker_queue_resources(unsigned direction) {
    if (direction >= COFFEE_TRANSPORT_PORTS) return false;
    if (coffee_uart.command_queues[direction] != NULL &&
        coffee_uart.worker_queue_sets[direction] != NULL &&
        coffee_uart.command_queue_in_set[direction]) {
        return true;
    }
    if (coffee_uart.command_queues[direction] != NULL ||
        coffee_uart.worker_queue_sets[direction] != NULL ||
        coffee_uart.command_queue_in_set[direction]) {
        return false;
    }

    QueueHandle_t commands = xQueueCreate(COFFEE_COMMAND_QUEUE_DEPTH,
                                          sizeof(coffee_generated_command_t));
    if (commands == NULL) return false;
    QueueSetHandle_t queue_set = xQueueCreateSet(
        COFFEE_WORKER_QUEUE_SET_DEPTH);
    if (queue_set == NULL) {
        vQueueDelete(commands);
        return false;
    }
    if (xQueueAddToSet((QueueSetMemberHandle_t)commands, queue_set) != pdPASS) {
        vQueueDelete((QueueHandle_t)queue_set);
        vQueueDelete(commands);
        return false;
    }
    coffee_uart.command_queues[direction] = commands;
    coffee_uart.worker_queue_sets[direction] = queue_set;
    coffee_uart.command_queue_in_set[direction] = true;
    return true;
}

static bool attach_uart_event_queue(
    unsigned direction, uart_event_t *startup_events, size_t capacity,
    size_t *startup_event_count) {
    if (direction >= COFFEE_TRANSPORT_PORTS || startup_events == NULL ||
        startup_event_count == NULL || coffee_uart.events[direction] == NULL ||
        coffee_uart.worker_queue_sets[direction] == NULL) {
        return false;
    }
    *startup_event_count = 0;
    if (uart_disable_intr_mask((uart_port_t)direction,
                               COFFEE_UART_EVENT_INTR_MASK) != ESP_OK) {
        return false;
    }
    QueueHandle_t events = coffee_uart.events[direction];
    QueueSetHandle_t queue_set = coffee_uart.worker_queue_sets[direction];
    // IDF rejects nonempty set members. An ISR already in flight may enqueue
    // after masking, so retry a bounded number of times and fail start closed.
    for (unsigned attempt = 0; attempt < COFFEE_UART_EVENT_ATTACH_ATTEMPTS;
         attempt++) {
        uart_event_t event;
        while (xQueueReceive(events, &event, 0) == pdTRUE) {
            if (*startup_event_count >= capacity) return false;
            startup_events[(*startup_event_count)++] = event;
        }
        if (uxQueueMessagesWaiting(events) != 0) continue;
        if (xQueueAddToSet((QueueSetMemberHandle_t)events, queue_set) == pdPASS) {
            coffee_uart.event_queue_in_set[direction] = true;
            return true;
        }
    }
    return false;
}

static void capture_lock(void) {
    portENTER_CRITICAL(&coffee_uart.capture_mux);
}

static void capture_unlock(void) {
    portEXIT_CRITICAL(&coffee_uart.capture_mux);
}

static void control_sync_injection_receipt(unsigned direction);

static void control_revoke_all(const char *reason, const char *source) {
    if (coffee_uart.control_lock == NULL) return;
    char session_id[COFFEE_CONTROL_SESSION_ID_BYTES] = {0};
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) return;
    if (COFFEE_CONTROL_CORE.session.active)
        memcpy(session_id, COFFEE_CONTROL_CORE.session.session_id,
               sizeof(session_id));
    xSemaphoreGive(coffee_uart.control_lock);
    if (session_id[0] != '\0')
        coffee_brew_runtime_revoke(session_id, reason, source);
    if (xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY) != pdTRUE) return;
    if (COFFEE_CONTROL_CORE.startup_prime.active &&
        !COFFEE_CONTROL_CORE.session.active) {
        (void)coffee_control_startup_prime_release(&COFFEE_CONTROL_CORE,
            COFFEE_CONTROL_CORE.startup_prime.generation,
            (uint64_t)esp_timer_get_time(), true);
    } else if (COFFEE_CONTROL_CORE.session.active) {
        coffee_control_startup_prime_preempt(&COFFEE_CONTROL_CORE);
    }
    if (session_id[0] != '\0' &&
        control_session_matches_locked(session_id)) {
        coffee_control_close(&COFFEE_CONTROL_CORE, session_id);
    }
    // Preinfusion can pin either direction even after its session closes.
    // Discard its edits and pending stop, preserving the in-progress framers.
    memset(&COFFEE_CONTROL_CORE.preinfusion, 0, sizeof(COFFEE_CONTROL_CORE.preinfusion));
    control_sync_owned_mask_locked();
    for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
         direction++) {
        control_sync_injection_receipt(direction);
    }
    xSemaphoreGive(coffee_uart.control_lock);
}

static void publish_lifecycle(void) {
    state_lock();
    coffee_uart.published_lifecycle = coffee_uart.lifecycle;
    state_unlock();
}

static void publish_lifecycle_view(void *context,
                                  const coffee_lifecycle_t *snapshot) {
    (void)context;
    state_lock();
    coffee_uart.published_lifecycle = *snapshot;
    state_unlock();
}

static coffee_lifecycle_t lifecycle_snapshot(void) {
    coffee_lifecycle_t snapshot;
    state_lock();
    snapshot = coffee_uart.published_lifecycle;
    state_unlock();
    return snapshot;
}

static bool lifecycle_resources_remain(void) {
    const coffee_lifecycle_t *lifecycle = &coffee_uart.lifecycle;
    return lifecycle->reserved || lifecycle->installed_mask != 0 ||
        lifecycle->worker_mask != 0;
}

static bool stop_or_fault_requested(void) {
    bool requested;
    state_lock();
    requested = coffee_uart.stop_requested || coffee_uart.async_fault != 0;
    state_unlock();
    return requested;
}

static void request_workers_stop(void) {
    state_lock();
    coffee_uart.stop_requested = true;
    coffee_uart.start_committed = false;
    uint32_t run_generation = coffee_uart.run_generation;
    state_unlock();
    coffee_data_plane_stop_input_run_invalidate(run_generation);
    control_revoke_all("uart_stopped", "coffee_uart.request_workers_stop");
    if (coffee_uart.control_events != NULL) {
        xEventGroupSetBits(coffee_uart.control_events,
                           COFFEE_EVENT_WORKERS_STOP);
    }
}

static void mark_worker_fault(uint8_t code) {
    state_lock();
    if (coffee_uart.async_fault == 0) {
        coffee_uart.async_fault = code;
        coffee_uart.worker_errors++;
    }
    coffee_uart.stop_requested = true;
    coffee_uart.start_committed = false;
    uint32_t run_generation = coffee_uart.run_generation;
    state_unlock();
    coffee_data_plane_stop_input_run_invalidate(run_generation);
    char reason[32];
    {
        coffee_text_t output_text = coffee_text_begin(reason, sizeof(reason));
        coffee_text_append(&output_text, "uart_worker_fault_");
        coffee_text_unsigned(&output_text, (unsigned)code, 10, 0, 0);
    }
    control_revoke_all(reason, "coffee_uart.mark_worker_fault");
    if (coffee_uart.control_events != NULL) {
        xEventGroupSetBits(coffee_uart.control_events,
                           COFFEE_EVENT_WORKERS_STOP |
                           COFFEE_EVENT_OWNER_FAULT);
    }
}

static void request_owner_stop(void) {
    request_workers_stop();
    if (coffee_uart.control_events != NULL) {
        xEventGroupSetBits(coffee_uart.control_events, COFFEE_EVENT_OWNER_STOP);
    }
}

static void coffee_uart_soft_reset_revoke_stop_input(void) {
    state_lock();
    uint32_t run_generation = coffee_uart.run_generation;
    state_unlock();
    coffee_data_plane_stop_input_run_invalidate(run_generation);
}

static int idf_install(void *context, unsigned port,
                       const void *config_ptr) {
    (void)context;
    const coffee_uart_config_t *config = config_ptr;
    if (config == NULL || config->id != port) {
        return -1;
    }

    uart_config_t uart_config = {
        .baud_rate = config->baudrate,
        .data_bits = config->bits == 5 ? UART_DATA_5_BITS :
            config->bits == 6 ? UART_DATA_6_BITS :
            config->bits == 7 ? UART_DATA_7_BITS : UART_DATA_8_BITS,
        .parity = config->parity < 0 ? UART_PARITY_DISABLE :
            config->parity == 0 ? UART_PARITY_EVEN : UART_PARITY_ODD,
        .stop_bits = config->stop == 1 ? UART_STOP_BITS_1 : UART_STOP_BITS_2,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
#if SOC_UART_SUPPORT_XTAL_CLK
        .source_clk = UART_SCLK_XTAL,
#else
        .source_clk = UART_SCLK_DEFAULT,
#endif
    };

    esp_err_t result = uart_param_config((uart_port_t)config->id,
                                         &uart_config);
    if (result != ESP_OK) {
        return -1;
    }
    if (!ensure_worker_queue_resources(port)) {
        return -1;
    }
    result = uart_driver_install((uart_port_t)config->id,
                                 COFFEE_RX_RING_BYTES, 0,
                                 COFFEE_UART_EVENT_QUEUE,
                                 &coffee_uart.events[port], 0);
    if (result != ESP_OK) {
        return COFFEE_INSTALL_PARTIAL;
    }
    coffee_uart.driver_installed[port] = true;
    uart_event_t startup_events[COFFEE_UART_EVENT_QUEUE];
    size_t startup_event_count = 0;
    if (!attach_uart_event_queue(port, startup_events,
                                 COFFEE_UART_EVENT_QUEUE,
                                 &startup_event_count)) {
        return COFFEE_INSTALL_PARTIAL;
    }
    result = uart_set_pin((uart_port_t)config->id, config->tx, config->rx,
                          UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (result != ESP_OK) {
        return COFFEE_INSTALL_PARTIAL;
    }

    uint32_t inversion = 0;
    if (config->invert_rx) {
        inversion |= UART_SIGNAL_RXD_INV;
    }
    if (config->invert_tx) {
        inversion |= UART_SIGNAL_TXD_INV;
    }
    result = uart_set_line_inverse((uart_port_t)config->id, inversion);
    if (result != ESP_OK) {
        return COFFEE_INSTALL_PARTIAL;
    }
    for (size_t i = 0; i < startup_event_count; i++) {
        if (xQueueSend(coffee_uart.events[port], &startup_events[i], 0) !=
            pdTRUE) {
            return COFFEE_INSTALL_PARTIAL;
        }
    }
    // Queue attachment leaves RX interrupts masked. IDF's individual RX
    // threshold setter only writes CONF1 while RXFIFO_FULL is enabled, so
    // apply both thresholds and enable the default mask in one final call.
    const uart_intr_config_t intr_config = {
        .intr_enable_mask = COFFEE_UART_DEFAULT_INTR_MASK,
        .rx_timeout_thresh = COFFEE_RX_TIMEOUT_SYMBOLS,
        .txfifo_empty_intr_thresh = 0,
        .rxfifo_full_thresh = COFFEE_RX_FULL_THRESHOLD,
    };
    result = uart_intr_config((uart_port_t)port, &intr_config);
    return result == ESP_OK ? 0 : COFFEE_INSTALL_PARTIAL;
}

static bool idf_claim_reservation(void *context) {
    (void)context;
    return coffee_machine_uart_reserve_native(COFFEE_PORT_MASK);
}

static void idf_release_reservation(void *context) {
    (void)context;
    coffee_machine_uart_release_native(COFFEE_PORT_MASK);
}

static int idf_reserve(void *context) {
    (void)context;
    return coffee_reservation_transfer_to_lifecycle(
        &coffee_uart.reservation) ? 0 : -1;
}

static void native_worker(void *arg);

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
    coffee_uart.worker_args[direction].direction = (uint8_t)direction;
    coffee_uart.worker_done[direction] = xSemaphoreCreateBinary();
    if (coffee_uart.worker_done[direction] == NULL) {
        return ESP_ERR_NO_MEM;
    }
    BaseType_t result = xTaskCreatePinnedToCoreWithCaps(
        native_worker, "coffee_uart", COFFEE_WORKER_STACK_BYTES,
        &coffee_uart.worker_args[direction], ESP_TASKD_EVENT_PRIO,
        &coffee_uart.workers[direction], tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (result != pdPASS) {
        vSemaphoreDelete(coffee_uart.worker_done[direction]);
        coffee_uart.worker_done[direction] = NULL;
        coffee_uart.workers[direction] = NULL;
        return ESP_ERR_NO_MEM;
    }
    return 0;
}

static void idf_request_stop(void *context) {
    (void)context;
    request_workers_stop();
}

static int idf_join_worker(void *context, unsigned direction,
                           uint32_t timeout_ms) {
    (void)context;
    if (direction >= COFFEE_TRANSPORT_PORTS) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t done = coffee_uart.worker_done[direction];
    if (done == NULL) {
        return coffee_uart.workers[direction] == NULL ? 0 : ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    vTaskDeleteWithCaps(coffee_uart.workers[direction]);
    state_lock();
    coffee_uart.workers[direction] = NULL;
    state_unlock();
    vSemaphoreDelete(done);
    coffee_uart.worker_done[direction] = NULL;
    return 0;
}

static int idf_drain_tx(void *context, unsigned port, uint32_t timeout_ms) {
    (void)context;
    if (port >= COFFEE_TRANSPORT_PORTS ||
        coffee_uart.tx_locks[port] == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    TickType_t started = xTaskGetTickCount();
    TickType_t budget = pdMS_TO_TICKS(timeout_ms);
    if (xSemaphoreTake(coffee_uart.tx_locks[port], budget) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    TickType_t elapsed = xTaskGetTickCount() - started;
    TickType_t remaining = elapsed < budget ? budget - elapsed : 0;
    esp_err_t result = uart_wait_tx_done((uart_port_t)port, remaining);
    xSemaphoreGive(coffee_uart.tx_locks[port]);
    return result;
}

static bool drain_worker_queue_set(unsigned direction) {
    if (direction >= COFFEE_TRANSPORT_PORTS) return false;
    QueueSetHandle_t queue_set = coffee_uart.worker_queue_sets[direction];
    QueueHandle_t commands = coffee_uart.command_queues[direction];
    QueueHandle_t events = coffee_uart.events[direction];
    if (queue_set != NULL) {
        for (unsigned drained = 0;
             drained < COFFEE_WORKER_QUEUE_SET_DEPTH; drained++) {
            QueueSetMemberHandle_t selected = xQueueSelectFromSet(queue_set, 0);
            if (selected == NULL) break;
            if (selected == (QueueSetMemberHandle_t)events && events != NULL) {
                uart_event_t event;
                if (xQueueReceive(events, &event, 0) != pdTRUE) return false;
                continue;
            }
            if (selected == (QueueSetMemberHandle_t)commands &&
                commands != NULL) {
                coffee_generated_command_t command;
                if (xQueueReceive(commands, &command, 0) != pdTRUE) {
                    return false;
                }
                cancel_queued_generated_command(direction, &command);
                continue;
            }
            return false;
        }
        if (uxQueueMessagesWaiting((QueueHandle_t)queue_set) != 0) return false;
    }
    if (events != NULL && !coffee_uart.event_queue_in_set[direction]) {
        uart_event_t event;
        for (unsigned drained = 0; drained < COFFEE_UART_EVENT_QUEUE; drained++) {
            if (xQueueReceive(events, &event, 0) != pdTRUE) break;
        }
        if (uxQueueMessagesWaiting(events) != 0) return false;
    } else if (events != NULL && uxQueueMessagesWaiting(events) != 0) {
        return false;
    }
    if (commands != NULL && !coffee_uart.command_queue_in_set[direction]) {
        coffee_generated_command_t command;
        for (unsigned drained = 0; drained < COFFEE_COMMAND_QUEUE_DEPTH;
             drained++) {
            if (xQueueReceive(commands, &command, 0) != pdTRUE) break;
            cancel_queued_generated_command(direction, &command);
        }
        if (uxQueueMessagesWaiting(commands) != 0) return false;
    } else if (commands != NULL && uxQueueMessagesWaiting(commands) != 0) {
        return false;
    }
    return true;
}

static bool detach_worker_queue_members(unsigned direction) {
    if (direction >= COFFEE_TRANSPORT_PORTS) return false;
    // An in-flight ISR may leave one event after masking. A failed remove is
    // retried only a bounded number of times after draining the set again.
    for (unsigned attempt = 0; attempt < COFFEE_QUEUE_SET_QUIESCE_ATTEMPTS;
         attempt++) {
        if (!drain_worker_queue_set(direction)) continue;
        QueueSetHandle_t queue_set =
            coffee_uart.worker_queue_sets[direction];
        QueueHandle_t commands = coffee_uart.command_queues[direction];
        QueueHandle_t events = coffee_uart.events[direction];
        if (queue_set != NULL && coffee_uart.event_queue_in_set[direction]) {
            if (events == NULL || uxQueueMessagesWaiting(events) != 0 ||
                xQueueRemoveFromSet((QueueSetMemberHandle_t)events,
                                   queue_set) != pdPASS) {
                continue;
            }
            coffee_uart.event_queue_in_set[direction] = false;
        }
        if (queue_set != NULL &&
            coffee_uart.command_queue_in_set[direction]) {
            if (commands == NULL || uxQueueMessagesWaiting(commands) != 0 ||
                xQueueRemoveFromSet((QueueSetMemberHandle_t)commands,
                                   queue_set) != pdPASS) {
                continue;
            }
            coffee_uart.command_queue_in_set[direction] = false;
        }
        if (queue_set == NULL ||
            uxQueueMessagesWaiting((QueueHandle_t)queue_set) == 0) {
            return true;
        }
    }
    return false;
}

static esp_err_t quiesce_and_detach_worker_queue_members(unsigned port) {
    if (port >= COFFEE_TRANSPORT_PORTS) return ESP_ERR_INVALID_ARG;
    if (coffee_uart.driver_installed[port] &&
        !coffee_uart.event_sources_quiesced[port]) {
        esp_err_t result = uart_disable_intr_mask(
            (uart_port_t)port, COFFEE_UART_EVENT_INTR_MASK);
        if (result != ESP_OK) return result;
        size_t pending_rx = 0;
        result = uart_get_buffered_data_len((uart_port_t)port, &pending_rx);
        if (result != ESP_OK) return result;
        result = uart_flush_input((uart_port_t)port);
        if (result != ESP_OK) return result;
        state_lock();
        if (pending_rx > UINT32_MAX - coffee_uart.rx_buffer_discarded[port]) {
            coffee_uart.rx_buffer_discarded[port] = UINT32_MAX;
        } else {
            coffee_uart.rx_buffer_discarded[port] += (uint32_t)pending_rx;
        }
        state_unlock();
        coffee_uart.event_sources_quiesced[port] = true;
    }
    return detach_worker_queue_members(port) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static int idf_delete_driver(void *context, unsigned port) {
    (void)context;
    if (port >= COFFEE_TRANSPORT_PORTS) {
        return ESP_ERR_INVALID_ARG;
    }
    state_lock();
    bool submitter_active =
        coffee_uart.generated_admission.submitters[port] != 0;
    state_unlock();
    if (submitter_active) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t quiesce_result =
        quiesce_and_detach_worker_queue_members(port);
    if (quiesce_result != ESP_OK) return quiesce_result;
    state_lock();
    bool pending_commands =
        coffee_uart.generated_admission.pending_by_direction[port] != 0;
    submitter_active = coffee_uart.generated_admission.submitters[port] != 0;
    state_unlock();
    if (pending_commands || submitter_active) return ESP_ERR_INVALID_STATE;

    QueueSetHandle_t queue_set = coffee_uart.worker_queue_sets[port];
    QueueHandle_t commands = coffee_uart.command_queues[port];
    if (queue_set != NULL) {
        if (uxQueueMessagesWaiting((QueueHandle_t)queue_set) != 0) {
            return ESP_ERR_INVALID_STATE;
        }
        vQueueDelete((QueueHandle_t)queue_set);
        coffee_uart.worker_queue_sets[port] = NULL;
    }
    if (commands != NULL) {
        if (uxQueueMessagesWaiting(commands) != 0) {
            return ESP_ERR_INVALID_STATE;
        }
        vQueueDelete(commands);
        coffee_uart.command_queues[port] = NULL;
    }

    if (coffee_uart.driver_installed[port]) {
        esp_err_t result = uart_driver_delete((uart_port_t)port);
        if (result != ESP_OK) return result;
        coffee_uart.driver_installed[port] = false;
    }
    coffee_uart.events[port] = NULL;
    coffee_uart.event_sources_quiesced[port] = false;
    return 0;
}

static void idf_release(void *context) {
    (void)context;
    // The persistent supervisor keeps both ports reserved between retries.
    coffee_uart.reservation.state = COFFEE_RESERVATION_PRECLAIMED;
}
