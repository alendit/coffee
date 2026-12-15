static bool tare_diagnostic_busy_locked(void) {
#ifdef COFFEE_BLE_ATT_RX_DIAG
    return diagnostic_probe.state == COFFEE_SCALE_DIAG_STATE_QUEUED ||
        diagnostic_probe.state == COFFEE_SCALE_DIAG_STATE_PENDING ||
        (cccd_readback_started && !cccd_readback_result_seen);
#else
    return false;
#endif
}

static bool queue_tare_locked(owner_request_t *request, uint64_t at_us) {
    request->tare_id = tare_id + 1;
    if (request->tare_id == 0) request->tare_id = 1;
    if (request_queue == NULL || xQueueSend(request_queue, request, 0) != pdTRUE)
        return false;
    tare_id = request->tare_id;
    tare_state = TARE_QUEUED;
    tare_transport_status = 0;
    tare_started_us = at_us;
    tare_completed_us = 0;
    tare_acknowledged_id = request->acknowledge_tare_id;
    tare_generation = live.generation;
    tare_sequence_at_transport = live.sample.sequence;
    const ble_addr_t *device = connected_device_set ?
        &connected_device : &remembered_device;
    tare_address_type = device->type;
    memcpy(tare_address, device->val, sizeof(tare_address));
    return true;
}

static void execute_request(const owner_request_t *request) {
    uint64_t request_now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    bool unavailable = lifecycle.state == COFFEE_SCALE_FAILED;
    portEXIT_CRITICAL(&owner_mux);
#ifdef COFFEE_BLE_ATT_RX_DIAG
    if (request->kind == REQUEST_DIAG_PROBE) {
        if (unavailable) {
            portENTER_CRITICAL(&owner_mux);
            (void)coffee_scale_diag_probe_reject(&diagnostic_probe,
                request->probe_id, ESP_ERR_INVALID_STATE);
            portEXIT_CRITICAL(&owner_mux);
            return;
        }
        execute_diagnostic_probe(request);
        return;
    }
#endif
    if (unavailable) return;
    if (request->kind == REQUEST_SCAN) {
        portENTER_CRITICAL(&owner_mux);
        scan_request_pending = false;
        coffee_scale_owner_state_t state = lifecycle.state;
        bool link_pending = live.connected || disconnect_pending ||
            termination_pending;
        if ((state == COFFEE_SCALE_READY ||
             state == COFFEE_SCALE_RECONNECTING) && link_pending) {
            pending_manual_scan = true;
            uint16_t handle = connection_handle;
#ifdef COFFEE_BLE_ATT_RX_DIAG
            uint32_t terminate_generation = live.generation;
#endif
            bool terminate = live.connected && !disconnect_pending &&
                !termination_pending;
            if (terminate) termination_pending = true;
            reconnect_deadline_valid = false;
            portEXIT_CRITICAL(&owner_mux);
            if (state == COFFEE_SCALE_READY &&
                !lifecycle_transition(COFFEE_SCALE_RECONNECTING,
                                     COFFEE_SCALE_STAGE_SCAN)) {
                return;
            }
            if (terminate) {
                int result = COFFEE_BLE_TERMINATE(handle,
                    terminate_generation,
                    COFFEE_SCALE_LINK_DIAG_ORIGIN_MANUAL_SCAN,
                    BLE_ERR_REM_USER_CONN_TERM);
                if (result != 0) lifecycle_fail(COFFEE_SCALE_STAGE_SCAN, result);
            }
            return;
        }
        portEXIT_CRITICAL(&owner_mux);
        if (state == COFFEE_SCALE_SELECTABLE &&
            lifecycle_transition(COFFEE_SCALE_SCANNING,
                                 COFFEE_SCALE_STAGE_SCAN)) {
            begin_scan(true);
        } else if (state == COFFEE_SCALE_RECONNECTING) {
            portENTER_CRITICAL(&owner_mux);
            reconnect_deadline_valid = false;
            portEXIT_CRITICAL(&owner_mux);
            if (lifecycle_transition(COFFEE_SCALE_SCANNING,
                                     COFFEE_SCALE_STAGE_SCAN)) {
                begin_scan(true);
            }
        }
        return;
    }
    if (request->kind == REQUEST_SELECT) {
        ble_addr_t target = { .type = request->address_type };
        memcpy(target.val, request->address, sizeof(target.val));
        portENTER_CRITICAL(&owner_mux);
        selection_request_pending = false;
        coffee_scale_owner_state_t state = lifecycle.state;
        bool link_pending = live.connected || disconnect_pending ||
            termination_pending;
        if (state == COFFEE_SCALE_READY && link_pending) {
            pending_selection = true;
            pending_device = target;
            uint16_t handle = connection_handle;
#ifdef COFFEE_BLE_ATT_RX_DIAG
            uint32_t terminate_generation = live.generation;
#endif
            bool terminate = live.connected && !disconnect_pending &&
                !termination_pending;
            if (terminate) termination_pending = true;
            portEXIT_CRITICAL(&owner_mux);
            if (lifecycle_transition(COFFEE_SCALE_RECONNECTING,
                                     COFFEE_SCALE_STAGE_CONNECT)) {
                if (terminate) {
                    int result = COFFEE_BLE_TERMINATE(handle,
                        terminate_generation,
                        COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT,
                        BLE_ERR_REM_USER_CONN_TERM);
                    if (result != 0) lifecycle_fail(COFFEE_SCALE_STAGE_CONNECT,
                                                    result);
                }
            }
            return;
        }
        if (state == COFFEE_SCALE_RECONNECTING && link_pending) {
            pending_selection = true;
            pending_device = target;
            uint16_t handle = connection_handle;
#ifdef COFFEE_BLE_ATT_RX_DIAG
            uint32_t terminate_generation = live.generation;
#endif
            bool terminate = live.connected && !disconnect_pending &&
                !termination_pending;
            if (terminate) termination_pending = true;
            reconnect_deadline_valid = false;
            portEXIT_CRITICAL(&owner_mux);
            if (terminate) {
                int result = COFFEE_BLE_TERMINATE(handle,
                    terminate_generation,
                    COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT,
                    BLE_ERR_REM_USER_CONN_TERM);
                if (result != 0) lifecycle_fail(COFFEE_SCALE_STAGE_CONNECT,
                                                result);
            }
            return;
        }
        portEXIT_CRITICAL(&owner_mux);
        if ((state == COFFEE_SCALE_SELECTABLE ||
             state == COFFEE_SCALE_RECONNECTING) &&
            lifecycle_transition(COFFEE_SCALE_CONNECTING,
                                 COFFEE_SCALE_STAGE_CONNECT)) {
            portENTER_CRITICAL(&owner_mux);
            reconnect_deadline_valid = false;
            portEXIT_CRITICAL(&owner_mux);
            begin_connect(&target);
        }
        return;
    }
    if (request->kind == REQUEST_TARE) {
        portENTER_CRITICAL(&owner_mux);
        uint16_t handle = command_value_handle;
        uint16_t connection = connection_handle;
        uint32_t generation = tare_generation;
        uint32_t connection_generation = live.generation;
        uint32_t sequence = tare_sequence_at_transport;
        uint8_t address_type = tare_address_type;
        uint8_t address[6];
        memcpy(address, tare_address, sizeof(address));
        bool ready = lifecycle.state == COFFEE_SCALE_READY && live.connected &&
            tare_state == TARE_QUEUED && request->tare_id == tare_id;
        if (ready) {
            tare_state = TARE_SUBMITTED;
            tare_started_us = request_now_us;
            tare_completed_us = 0;
        }
        portEXIT_CRITICAL(&owner_mux);
        if (!ready || handle == 0) {
            mark_tare_unknown(ESP_ERR_INVALID_STATE);
            return;
        }
        if (request->shot_start_tare)
            submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_REQUEST,
                request_now_us, generation, sequence, address_type, address,
                1, request->tare_id, (int32_t)request->acknowledge_tare_id);
        submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED,
            request_now_us, generation, sequence, address_type, address, 1,
            request->tare_id, request->shot_start_tare ?
                COFFEE_SHOT_SCALE_TARE_AT_SHOT_START : 0);
        int result = ble_gattc_write_flat(connection, handle,
            BOOKOO_PLAIN_TARE, sizeof(BOOKOO_PLAIN_TARE),
            tare_write_complete_callback,
            (void *)(uintptr_t)connection_generation);
        if (result != 0) mark_tare_unknown(result);
    }
}

static coffee_timer_link_t timer_link_locked(void) {
    coffee_timer_link_t link = {
        .ready_us = gatt_ready_at_us,
        .generation = live.generation,
        .address_type = connected_device.type,
        .ready = lifecycle.state == COFFEE_SCALE_READY && live.connected &&
            !disconnect_pending && !termination_pending && connected_device_set &&
            gatt_phase == GATT_READY && command_value_handle != 0,
    };
    memcpy(link.address, connected_device.val, sizeof(link.address));
    return link;
}

static void process_brew_timer_events_locked(uint64_t now_us) {
    const coffee_timer_link_t link = timer_link_locked();
    while (coffee_timer_drain(&brew_timer_owner, &brew_timer_events, &link,
            now_us, COFFEE_BLE_MTU_SETUP_TIMEOUT_US)) {
        if (!tare_diagnostic_busy_locked() &&
            coffee_scale_tare_request_allowed(tare_state, tare_id, tare_id)) {
            owner_request_t request = { .kind = REQUEST_TARE,
                .acknowledge_tare_id = tare_id, .shot_start_tare = true };
            (void)queue_tare_locked(&request, now_us);
        }
    }
}

static void process_brew_timer_events(void) {
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    process_brew_timer_events_locked(now_us);
    portEXIT_CRITICAL(&owner_mux);
}

static void advance_brew_timer(void) {
    uint8_t payload[6] = { 0 };
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    /* An end already published by telemetry cancels an unsent start. */
    process_brew_timer_events_locked(now_us);
    const coffee_timer_link_t link = timer_link_locked();
    const bool busy = tare_state == TARE_QUEUED || tare_state == TARE_SUBMITTED ||
        tare_diagnostic_busy_locked();
    const uint8_t command = coffee_timer_prepare(&brew_timer_owner, &link, busy,
        now_us, COFFEE_BLE_MTU_SETUP_TIMEOUT_US, ESP_ERR_INVALID_STATE, payload);
    const uint16_t connection = connection_handle;
    const uint16_t handle = command_value_handle;
    portEXIT_CRITICAL(&owner_mux);

    if (command == COFFEE_BOOKOO_TIMER_COMMAND_NONE) return;
    const int result = ble_gattc_write_flat(connection, handle, payload,
        sizeof(payload), brew_timer_write_complete_callback,
        (void *)(uintptr_t)link.generation);
    if (result != 0) {
        portENTER_CRITICAL(&owner_mux);
        (void)coffee_timer_receipt(&brew_timer_owner, link.generation, 0,
            NULL, command, result, (uint64_t)esp_timer_get_time());
        portEXIT_CRITICAL(&owner_mux);
    }
}

static bool request_conflicts_with_brew_timer_write(
        const owner_request_t *request) {
    if (request == NULL) return false;
    bool serialized = request->kind == REQUEST_TARE;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    serialized = serialized || request->kind == REQUEST_DIAG_PROBE;
#endif
    if (!serialized) return false;
    portENTER_CRITICAL(&owner_mux);
    const bool pending =
        coffee_bookoo_timer_write_pending(&brew_timer_owner);
    portEXIT_CRITICAL(&owner_mux);
    return pending;
}

static TickType_t next_wait_ticks(uint64_t now_us) {
    uint64_t deadline = 0;
    bool valid = false;
    portENTER_CRITICAL(&owner_mux);
    if (reconnect_deadline_valid) {
        deadline = reconnect_deadline_us;
        valid = true;
    }
    if (tare_state == TARE_TRANSPORT_COMPLETE && tare_completed_us != 0) {
        uint64_t tare_deadline = tare_completed_us +
            COFFEE_BLE_TARE_VERIFY_MS * 1000ULL;
        if (!valid || tare_deadline < deadline) {
            deadline = tare_deadline;
            valid = true;
        }
    }
    const uint64_t brew_timer_deadline =
        coffee_bookoo_timer_deadline_us(&brew_timer_owner);
    if (brew_timer_deadline != 0 &&
        (!valid || brew_timer_deadline < deadline)) {
        deadline = brew_timer_deadline;
        valid = true;
    }
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint64_t trace_deadline = 0;
    if (coffee_scale_att_trace_next_deadline(&att_trace, &trace_deadline) &&
        (!valid || trace_deadline < deadline)) {
        deadline = trace_deadline;
        valid = true;
    }
#endif
    portEXIT_CRITICAL(&owner_mux);
    if ((gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PENDING ||
         gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING) &&
        gatt.setup_deadline_us != 0 &&
        (!valid || gatt.setup_deadline_us < deadline)) {
        deadline = gatt.setup_deadline_us;
        valid = true;
    }
    if (!valid) return portMAX_DELAY;
    if (deadline <= now_us) return 0;
    uint64_t milliseconds = (deadline - now_us + 999ULL) / 1000ULL;
    if (milliseconds > (uint64_t)portMAX_DELAY) return portMAX_DELAY;
    TickType_t ticks = pdMS_TO_TICKS((uint32_t)milliseconds);
    return ticks == 0 ? 1 : ticks;
}

static void coffee_ble_publish_scale_snapshot_for_owner(
        const coffee_scale_snapshot_t *processed,
        coffee_scale_snapshot_t *snapshot) {
    coffee_scale_snapshot_t previous = {};
    portENTER_CRITICAL(&owner_mux);
    bool owner_ready = lifecycle.state == COFFEE_SCALE_READY &&
        !disconnect_pending;
    coffee_scale_live_snapshot(&live, owner_ready, &previous);
    (void)coffee_scale_live_publish(&live, owner_ready, processed);
    coffee_scale_live_snapshot(&live, owner_ready, snapshot);
    portEXIT_CRITICAL(&owner_mux);
    const coffee_scale_decoded_t *before = &previous.decoded;
    const coffee_scale_decoded_t *after = &snapshot->decoded;
    const bool changed = previous.valid != snapshot->valid ||
        previous.generation != snapshot->generation ||
        previous.sequence != snapshot->sequence ||
        previous.received_us != snapshot->received_us ||
        previous.filtered_weight_cg != snapshot->filtered_weight_cg ||
        before->weight_cg != after->weight_cg ||
        before->flow_cg_s != after->flow_cg_s ||
        before->scale_timer_ms != after->scale_timer_ms ||
        before->display_unit_code != after->display_unit_code ||
        before->battery_percent != after->battery_percent ||
        before->smoothing != after->smoothing ||
        before->raw_byte_18 != after->raw_byte_18 ||
        previous.invalid_frames != snapshot->invalid_frames ||
        previous.stale_generation_frames != snapshot->stale_generation_frames ||
        previous.lost_frames != snapshot->lost_frames;
    if (changed) coffee_data_plane_control_owner_wake_for_scale();
}

static void process_timers(void) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    if (coffee_scale_gatt_setup_expire(&gatt, now_us, ESP_ERR_TIMEOUT)) {
        begin_reconnect(gatt.setup_error);
    }
    portENTER_CRITICAL(&owner_mux);
    const bool brew_timer_timeout =
        coffee_bookoo_timer_expire(&brew_timer_owner, now_us);
    portEXIT_CRITICAL(&owner_mux);
    if (brew_timer_timeout) begin_reconnect(ESP_ERR_TIMEOUT);
    portENTER_CRITICAL(&owner_mux);
#ifdef COFFEE_BLE_ATT_RX_DIAG
    (void)coffee_scale_att_trace_expire(&att_trace, now_us);
#endif
    bool retry = reconnect_deadline_valid && now_us >= reconnect_deadline_us &&
        lifecycle.state == COFFEE_SCALE_RECONNECTING;
    if (retry) {
        reconnect_deadline_valid = false;
    }
    portEXIT_CRITICAL(&owner_mux);
    if (retry) begin_scan(false);

    coffee_scale_raw_frame_t batch[COFFEE_SCALE_HANDOFF_CAPACITY];
    uint32_t lost_frames = 0;
    uint64_t handoff_loss_first_us = 0;
    uint64_t handoff_loss_last_us = 0;
    portENTER_CRITICAL(&pipeline_mux);
    size_t count = coffee_scale_handoff_take(&handoff, batch,
        COFFEE_SCALE_HANDOFF_CAPACITY, &lost_frames,
        &handoff_loss_first_us, &handoff_loss_last_us);
    portEXIT_CRITICAL(&pipeline_mux);

    /* Decode/filter and per-notification handoff run after the short lock.
     * The shared processor still publishes one coherent latest snapshot. */
    if (lost_frames != last_handoff_lost_frames) {
        uint32_t lost_delta = lost_frames - last_handoff_lost_frames;
        last_handoff_lost_frames = lost_frames;
        uint32_t generation = 0;
        uint8_t address_type = 0;
        uint8_t address[6] = { 0 };
        portENTER_CRITICAL(&owner_mux);
        generation = live.generation;
        if (connected_device_set) {
            address_type = connected_device.type;
            memcpy(address, connected_device.val, sizeof(address));
        }
        portEXIT_CRITICAL(&owner_mux);
        submit_scale_loss(COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS,
            handoff_loss_first_us, handoff_loss_last_us, generation,
            processor.latest.sequence, address_type, address, lost_delta);
    }
    uint32_t callback_drops = 0;
    uint32_t generation = 0;
    uint64_t callback_loss_first_us = 0;
    uint64_t callback_loss_last_us = 0;
    uint8_t address_type = 0;
    uint8_t address[6] = { 0 };
    portENTER_CRITICAL(&owner_mux);
    callback_drops = critical_callback_event_drops;
    if (callback_drops != last_critical_callback_event_drops) {
        callback_loss_first_us = critical_callback_loss_first_us;
        callback_loss_last_us = critical_callback_loss_last_us;
        critical_callback_loss_first_us = 0;
        critical_callback_loss_last_us = 0;
    }
    generation = live.generation;
    if (connected_device_set) {
        address_type = connected_device.type;
        memcpy(address, connected_device.val, sizeof(address));
    }
    portEXIT_CRITICAL(&owner_mux);
    if (callback_drops != last_critical_callback_event_drops) {
        uint32_t dropped = callback_drops - last_critical_callback_event_drops;
        last_critical_callback_event_drops = callback_drops;
        submit_scale_loss(COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS,
            callback_loss_first_us, callback_loss_last_us, generation,
            processor.latest.sequence, address_type, address, dropped);
    }
    for (size_t index = 0; index < count; ++index) {
        coffee_scale_snapshot_t frame_snapshot = { 0 };
        coffee_scale_process_result_t result =
            coffee_scale_processor_process_one(&processor, &batch[index],
                lost_frames, &frame_snapshot);
        submit_scale_frame(&batch[index], result, &frame_snapshot);
    }
    processor.latest.lost_frames = lost_frames;
    coffee_scale_snapshot_t processed;
    coffee_scale_processor_snapshot(&processor, &processed);
    coffee_scale_snapshot_t snapshot;
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &snapshot);
    update_tare_from_snapshot(&snapshot, now_us);
}

static void manager_task(void *argument) {
    (void)argument;
    uint64_t manager_started_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    manager_task_handle = xTaskGetCurrentTaskHandle();
    bool begin = coffee_scale_lifecycle_begin_activation(&lifecycle);
    if (begin) stage_started_us = manager_started_us;
    portEXIT_CRITICAL(&owner_mux);
    if (!begin) {
        lifecycle_fail(COFFEE_SCALE_STAGE_MANAGER_TASK, ESP_ERR_INVALID_STATE);
        hold_unavailable_until_reboot();
        return;
    }

    int result = start_ops.nimble_init(start_ops.context);
    expire_startup_at_deadline();
    uint64_t init_result_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    bool init_ok = coffee_scale_lifecycle_nimble_init_result(&lifecycle, result);
    if (init_ok) stage_started_us = init_result_us;
    portEXIT_CRITICAL(&owner_mux);
    if (!init_ok) {
        lifecycle_fail(COFFEE_SCALE_STAGE_NIMBLE_INIT, result);
        hold_unavailable_until_reboot();
        return;
    }
    expire_startup_at_deadline();
    portENTER_CRITICAL(&owner_mux);
    bool may_start_host = lifecycle.state == COFFEE_SCALE_STARTING &&
        lifecycle.stage == COFFEE_SCALE_STAGE_HOST_TASK;
    portEXIT_CRITICAL(&owner_mux);
    if (!may_start_host) {
        hold_unavailable_until_reboot();
        return;
    }
    ble_hs_cfg.sync_cb = sync_callback;
    ble_hs_cfg.reset_cb = reset_callback;
    result = start_ops.host_task_start(start_ops.context);
    expire_startup_at_deadline();
    uint64_t task_result_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    bool task_ok = coffee_scale_lifecycle_host_task_result(&lifecycle, result);
    if (task_ok) stage_started_us = task_result_us;
    portEXIT_CRITICAL(&owner_mux);
    if (!task_ok) {
        lifecycle_fail(COFFEE_SCALE_STAGE_HOST_TASK, result);
        hold_unavailable_until_reboot();
        return;
    }

    for (;;) {
        uint64_t now_us = (uint64_t)esp_timer_get_time();
        TickType_t wait = next_wait_ticks(now_us);
        (void)ulTaskNotifyTake(pdTRUE, wait);
        portENTER_CRITICAL(&owner_mux);
        bool callback_lost = critical_callback_lost;
        critical_callback_lost = false;
        portEXIT_CRITICAL(&owner_mux);
        if (callback_lost) {
#ifdef COFFEE_BLE_ATT_RX_DIAG
            portENTER_CRITICAL(&owner_mux);
            (void)coffee_scale_diag_probe_disconnect(&diagnostic_probe,
                diagnostic_probe.connection, diagnostic_probe.generation,
                ESP_ERR_NO_MEM);
            portEXIT_CRITICAL(&owner_mux);
#endif
            portENTER_CRITICAL(&owner_mux);
            coffee_bookoo_timer_connection_lost(&brew_timer_owner,
                live.generation, ESP_ERR_NO_MEM);
            portEXIT_CRITICAL(&owner_mux);
            mark_tare_unknown(ESP_ERR_NO_MEM);
            lifecycle_fail(COFFEE_SCALE_STAGE_NOTIFY, ESP_ERR_NO_MEM);
            continue;
        }
        process_brew_timer_events();
        advance_brew_timer();
        owner_request_t request;
        while (request_queue != NULL &&
               xQueuePeek(request_queue, &request, 0) == pdTRUE) {
            if (request_conflicts_with_brew_timer_write(&request)) break;
            if (xQueueReceive(request_queue, &request, 0) != pdTRUE) continue;
            execute_request(&request);
        }
        process_brew_timer_events();
        callback_event_t event;
        while (callback_queue != NULL &&
               xQueueReceive(callback_queue, &event, 0) == pdTRUE) {
            process_event(&event);
        }
        process_brew_timer_events();
        process_timers();
        advance_brew_timer();
        portENTER_CRITICAL(&owner_mux);
        const bool timer_write_pending =
            coffee_bookoo_timer_write_pending(&brew_timer_owner);
        portEXIT_CRITICAL(&owner_mux);
        if (request_queue != NULL &&
            uxQueueMessagesWaiting(request_queue) != 0 &&
            !timer_write_pending)
            wake_manager();
    }
}
