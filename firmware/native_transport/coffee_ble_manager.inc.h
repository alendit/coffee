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

static void execute_request(const owner_request_t *request,
                            coffee_radio_turn_t *turn) {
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
        execute_diagnostic_probe(request, turn);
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
            request_connection(turn, &target);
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

static void process_timers(uint64_t now_us) {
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
}

// Select the deadlines under their respective locks. The manager decides
// when to sleep and never uses zero to stand for an absent deadline.
static void sample_deadlines(coffee_radio_turn_t *turn) {
    turn->now_us = (uint64_t)esp_timer_get_time();
    uint64_t *at = turn->deadlines;
    portENTER_CRITICAL(&owner_mux);
    at[0] = reconnect_deadline_valid ? reconnect_deadline_us : UINT64_MAX;
    at[1] = (tare_state == TARE_TRANSPORT_COMPLETE && tare_completed_us != 0) ?
        tare_completed_us + COFFEE_BLE_TARE_VERIFY_MS * 1000ULL : UINT64_MAX;
    uint64_t timer = coffee_bookoo_timer_deadline_us(&brew_timer_owner);
    at[2] = timer == 0 ? UINT64_MAX : timer;
    at[3] = UINT64_MAX;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint64_t trace = 0;
    if (coffee_scale_att_trace_next_deadline(&att_trace, &trace)) at[3] = trace;
#endif
    portEXIT_CRITICAL(&owner_mux);
}

static int detach_samples(coffee_radio_turn_t *turn, coffee_scale_raw_frame_t *batch) {
    portENTER_CRITICAL(&pipeline_mux);
    size_t count = coffee_scale_handoff_take(&handoff, batch,
        COFFEE_SCALE_HANDOFF_CAPACITY, &turn->lost,
        &turn->handoff_first, &turn->handoff_last);
    portEXIT_CRITICAL(&pipeline_mux);

    portENTER_CRITICAL(&owner_mux);
    if (turn->dropped != critical_callback_event_drops) {
        turn->dropped = critical_callback_event_drops;
        turn->callback_first = critical_callback_loss_first_us;
        turn->callback_last = critical_callback_loss_last_us;
        critical_callback_loss_first_us = 0;
        critical_callback_loss_last_us = 0;
    }
    turn->generation = live.generation;
    turn->address_type = connected_device_set ? connected_device.type : 0;
    if (connected_device_set)
        memcpy(turn->address, connected_device.val, sizeof(turn->address));
    else
        memset(turn->address, 0, sizeof(turn->address));
    portEXIT_CRITICAL(&owner_mux);
    return (int)count;
}

// Keep dispatch alternatives explicit for the linked stack walk.
#if defined(ESP_PLATFORM) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("no-jump-tables")
#endif
static int scale_startup(uint8_t command, coffee_radio_turn_t *turn,
                         coffee_scale_raw_frame_t *batch,
                         const coffee_shot_scale_event_t *event,
                         const coffee_scale_snapshot_t *sample) {
    (void)batch;
    (void)event;
    (void)sample;
    switch (command) {
    case COFFEE_RADIO_BEGIN: {
        turn->config = (coffee_radio_config_t){
            .timeout_us = COFFEE_BLE_MTU_SETUP_TIMEOUT_US,
            .timeout = ESP_ERR_TIMEOUT, .invalid = BLE_HS_EINVAL,
            .already = BLE_HS_EALREADY, .done = BLE_HS_EDONE,
            .cid = BLE_L2CAP_CID_ATT, .notify_flag = BLE_GATT_CHR_F_NOTIFY,
            .write_flag = BLE_GATT_CHR_F_WRITE, .service = BOOKOO_SERVICE_UUID.value,
            .notify = BOOKOO_NOTIFY_UUID.value, .command = BOOKOO_COMMAND_UUID.value,
            .cccd = BOOKOO_CCCD_UUID.value,
        };
        uint64_t started = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        manager_task_handle = xTaskGetCurrentTaskHandle();
        bool begin = coffee_scale_lifecycle_begin_activation(&lifecycle);
        if (begin) stage_started_us = started;
        portEXIT_CRITICAL(&owner_mux);
        if (!begin)
            lifecycle_fail(COFFEE_SCALE_STAGE_MANAGER_TASK, ESP_ERR_INVALID_STATE);
        return begin;
    }
    case COFFEE_RADIO_INIT: return start_nimble();
    case COFFEE_RADIO_FENCE: expire_startup_at_deadline(); break;
    case COFFEE_RADIO_INIT_RESULT: {
        uint64_t now = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        bool ok = coffee_scale_lifecycle_nimble_init_result(&lifecycle, turn->result);
        if (ok) stage_started_us = now;
        portEXIT_CRITICAL(&owner_mux);
        if (!ok) lifecycle_fail(COFFEE_SCALE_STAGE_NIMBLE_INIT, turn->result);
        return ok;
    }
    case COFFEE_RADIO_HOST_ALLOWED: {
        portENTER_CRITICAL(&owner_mux);
        bool ready = lifecycle.state == COFFEE_SCALE_STARTING &&
            lifecycle.stage == COFFEE_SCALE_STAGE_HOST_TASK;
        portEXIT_CRITICAL(&owner_mux);
        return ready;
    }
    case COFFEE_RADIO_HOST_START:
        ble_hs_cfg.sync_cb = sync_callback;
        ble_hs_cfg.reset_cb = reset_callback;
        return start_nimble_host_task();
    case COFFEE_RADIO_HOST_RESULT: {
        uint64_t now = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        bool ok = coffee_scale_lifecycle_host_task_result(&lifecycle, turn->result);
        if (ok) stage_started_us = now;
        portEXIT_CRITICAL(&owner_mux);
        if (!ok) lifecycle_fail(COFFEE_SCALE_STAGE_HOST_TASK, turn->result);
        return ok;
    }
    case COFFEE_RADIO_PARK: hold_unavailable_until_reboot(); break;
    default: return -1;
    }
    return 0;
}

static int scale_service(uint8_t command, coffee_radio_turn_t *turn,
                         coffee_scale_raw_frame_t *batch,
                         const coffee_shot_scale_event_t *event,
                         const coffee_scale_snapshot_t *sample) {
    switch (command) {
    case COFFEE_RADIO_DEADLINES: sample_deadlines(turn); break;
    case COFFEE_RADIO_WAIT: {
        TickType_t wait = turn->wait_ms == UINT32_MAX ?
            portMAX_DELAY : pdMS_TO_TICKS(turn->wait_ms);
        if (!wait && turn->wait_ms) wait = 1;
        (void)ulTaskNotifyTake(pdTRUE, wait);
        portENTER_CRITICAL(&owner_mux);
        bool lost = critical_callback_lost;
        critical_callback_lost = false;
        portEXIT_CRITICAL(&owner_mux);
        return lost;
    }
    case COFFEE_RADIO_OVERRUN:
        portENTER_CRITICAL(&owner_mux);
#ifdef COFFEE_BLE_ATT_RX_DIAG
        (void)coffee_scale_diag_probe_disconnect(&diagnostic_probe,
            diagnostic_probe.connection, diagnostic_probe.generation,
            ESP_ERR_NO_MEM);
#endif
        coffee_bookoo_timer_connection_lost(&brew_timer_owner,
            live.generation, ESP_ERR_NO_MEM);
        portEXIT_CRITICAL(&owner_mux);
        mark_tare_unknown(ESP_ERR_NO_MEM);
        lifecycle_fail(COFFEE_SCALE_STAGE_NOTIFY, ESP_ERR_NO_MEM);
        break;
    case COFFEE_RADIO_TIMER_EVENTS: process_brew_timer_events(); break;
    case COFFEE_RADIO_TIMER_WRITE: advance_brew_timer(); break;
    case COFFEE_RADIO_REQUEST: {
        owner_request_t request;
        if (!request_queue || xQueuePeek(request_queue, &request, 0) != pdTRUE ||
            request_conflicts_with_brew_timer_write(&request) ||
            xQueueReceive(request_queue, &request, 0) != pdTRUE) return 0;
        execute_request(&request, turn);
        return 1;
    }
    case COFFEE_RADIO_CALLBACK: {
        callback_event_t callback;
        if (!callback_queue || xQueueReceive(callback_queue, &callback, 0) != pdTRUE)
            return 0;
        process_event(&callback, turn);
        return 1;
    }
    case COFFEE_RADIO_CONNECT: {
        ble_addr_t peer = { .type = turn->address_type };
        memcpy(peer.val, turn->address, sizeof(peer.val));
        begin_connect(&peer, turn->generation);
        break;
    }
    case COFFEE_RADIO_CLOCK:
        turn->now_us = (uint64_t)esp_timer_get_time();
        break;
    case COFFEE_RADIO_RETRY: begin_reconnect(turn->result); break;
    case COFFEE_RADIO_HANDLES: publish_link_handles(&turn->handles); break;
    case COFFEE_RADIO_READY: publish_stream_ready(&turn->link); break;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    case COFFEE_RADIO_PROBE_RESULT: publish_probe_result(turn); break;
#endif
    case COFFEE_RADIO_TIMEOUTS:
        process_timers(turn->now_us);
        break;
    case COFFEE_RADIO_DETACH: return detach_samples(turn, batch);
    case COFFEE_RADIO_RECORD: return coffee_data_plane_scale_event(event);
    case COFFEE_RADIO_PUBLISH: {
        coffee_scale_snapshot_t published;
        coffee_ble_publish_scale_snapshot_for_owner(sample, &published);
        update_tare_from_snapshot(&published, turn->now_us);
        break;
    }
    case COFFEE_RADIO_REARM: {
        portENTER_CRITICAL(&owner_mux);
        bool pending = coffee_bookoo_timer_write_pending(&brew_timer_owner);
        portEXIT_CRITICAL(&owner_mux);
        if ((callback_queue && uxQueueMessagesWaiting(callback_queue)) ||
            (request_queue && !pending && uxQueueMessagesWaiting(request_queue)))
            wake_manager();
        break;
    }
    default: return -1;
    }
    return 0;
}

#if defined(ESP_PLATFORM) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

static const coffee_radio_driver_t scale_driver = {
    .startup = scale_startup,
    .service = scale_service,
    .gatt = {
        .exchange_mtu = gatt_exchange_mtu,
        .discover_service = gatt_discover_service,
        .discover_characteristics = gatt_discover_characteristics,
        .discover_descriptors = gatt_discover_descriptors,
        .write_cccd = gatt_write_cccd,
    },
};
