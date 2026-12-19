static void clear_failed_link_locked(void) {
    coffee_scale_live_disconnect(&live);
    connected_device_set = false;
    connecting_device_set = false;
    memset(&connected_device, 0, sizeof(connected_device));
    memset(&connecting_device, 0, sizeof(connecting_device));
    disconnect_pending = false;
    termination_pending = false;
    reset_gatt_link_status_locked();
    connection_handle = BLE_HS_CONN_HANDLE_NONE;
}

static bool lifecycle_transition(coffee_scale_owner_state_t next,
                                 coffee_scale_owner_stage_t stage) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    bool ok = coffee_scale_lifecycle_transition_locked(next, stage, now_us);
    if (!ok) {
        coffee_scale_live_disconnect(&live);
        coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
        connected_device_set = false;
        connecting_device_set = false;
        memset(&connected_device, 0, sizeof(connected_device));
        memset(&connecting_device, 0, sizeof(connecting_device));
        disconnect_pending = false;
        reset_gatt_link_status_locked();
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
    }
    portEXIT_CRITICAL(&owner_mux);
    return ok;
}

static void lifecycle_fail(coffee_scale_owner_stage_t stage, int error) {
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_lifecycle_fail_locked(stage, error);
    clear_failed_link_locked();
    portEXIT_CRITICAL(&owner_mux);
}

static void expire_startup_at_deadline(void) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    TaskHandle_t task = NULL;
    portENTER_CRITICAL(&owner_mux);
    if (coffee_scale_lifecycle_expire_startup_locked(now_us, ESP_ERR_TIMEOUT)) {
        clear_failed_link_locked();
        task = manager_task_handle;
    }
    portEXIT_CRITICAL(&owner_mux);
    if (task != NULL) xTaskNotifyGive(task);
}

static void startup_deadline_callback(void *argument) {
    (void)argument;
    expire_startup_at_deadline();
}

static void set_runtime_error(coffee_scale_owner_stage_t stage, int error) {
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_lifecycle_report_locked(stage, error);
    portEXIT_CRITICAL(&owner_mux);
}

/* Caller holds owner_mux. Retry delay grows to 30 seconds and stays capped;
 * the selected address remains sticky through every attempt. */
static void schedule_reconnect_retry_locked(uint64_t now_us) {
    (void)coffee_scale_lifecycle_schedule_reconnect_retry_us_locked(now_us);
}

static void format_address(const uint8_t address[6], char output[18]) {
    static const char hex[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < 6; ++i) {
        uint8_t byte = address[5 - i];
        output[3 * i] = hex[byte >> 4];
        output[3 * i + 1] = hex[byte & 15];
        output[3 * i + 2] = i == 5 ? '\0' : ':';
    }
}

static void add_candidate(const callback_event_t *event) {
    scale_candidate_t row = { .address_type = event->address_type, .rssi = event->rssi };
    memcpy(row.address, event->address, sizeof(row.address));
    if (!coffee_scale_parse_advertisement(event->data, event->data_length,
            row.name, sizeof(row.name), &row.has_service)) return;
    portENTER_CRITICAL(&owner_mux);
    if (!coffee_scale_scan_observe_locked(event->scan_generation, &row)) advertisement_drops++;
    portEXIT_CRITICAL(&owner_mux);
}

static void begin_reconnect_with_policy(int error, bool schedule_retry) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    uint16_t active_handle = BLE_HS_CONN_HANDLE_NONE;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint32_t active_generation = 0;
#endif
    bool terminate_active = false;
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_owner_state_t state = coffee_scale_lifecycle_state_locked();
    if (state == COFFEE_SCALE_FAILED) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    if (!coffee_scale_lifecycle_reconnect_locked(error, now_us)) {
        coffee_scale_live_disconnect(&live);
        disconnect_pending = false;
        termination_pending = false;
        reset_gatt_link_status_locked();
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    terminate_active = live.connected && !disconnect_pending &&
        !termination_pending;
    active_handle = connection_handle;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    active_generation = live.generation;
#endif
    coffee_scale_live_invalidate(&live);
    if (live.connected)
        coffee_bookoo_timer_connection_lost(&brew_timer_owner,
            live.generation, error == 0 ? ESP_ERR_INVALID_STATE : error);
    if (live.connected || disconnect_pending) {
        if (terminate_active) termination_pending = true;
        coffee_scale_lifecycle_cancel_retry_locked();
    } else {
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
        reset_gatt_link_status_locked();
        termination_pending = false;
        if (schedule_retry) {
            schedule_reconnect_retry_locked(now_us);
        } else {
            coffee_scale_lifecycle_cancel_retry_locked();
        }
    }
    portEXIT_CRITICAL(&owner_mux);
    if (terminate_active) {
        int result = COFFEE_BLE_TERMINATE(active_handle, active_generation,
            COFFEE_SCALE_LINK_DIAG_ORIGIN_RECONNECT_ERROR,
            BLE_ERR_REM_USER_CONN_TERM);
        if (result != 0) lifecycle_fail(COFFEE_SCALE_STAGE_CONNECT, result);
    }
}

static void begin_reconnect(int error) {
    begin_reconnect_with_policy(error, true);
}

static void begin_scan(void) {
    uint8_t address_type;
    int result = ble_hs_id_infer_auto(0, &address_type);
    if (result == 0) {
        portENTER_CRITICAL(&owner_mux);
        int32_t duration_ms;
        uint32_t generation = coffee_scale_scan_begin_locked(&duration_ms);
        if (generation != 0) own_address_type = address_type;
        portEXIT_CRITICAL(&owner_mux);
        if (generation == 0) return;

        struct ble_gap_disc_params parameters = { 0 };
        parameters.filter_duplicates = 1;
        result = ble_gap_disc(address_type, duration_ms, &parameters,
            gap_event, (void *)(uintptr_t)generation);
    }
    if (result != 0) {
        uint64_t now = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        coffee_scale_scan_error_locked(result, now);
        portEXIT_CRITICAL(&owner_mux);
    }
}

static void request_connection(coffee_radio_turn_t *turn, const ble_addr_t *peer) {
    turn->dial = true;
    turn->address_type = peer->type;
    memcpy(turn->address, peer->val, sizeof(turn->address));
}

static void begin_connect(const ble_addr_t *peer, uint32_t generation) {
    if (peer == NULL) return;
    portENTER_CRITICAL(&owner_mux);
    if (!coffee_scale_lifecycle_begin_attempt_locked(generation)) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
    connecting_device = *peer;
    connecting_device_set = true;
    portEXIT_CRITICAL(&owner_mux);
    int result = ble_gap_connect(own_address_type, peer, COFFEE_BLE_CONNECT_MS,
                                 NULL, gap_event,
                                 (void *)(uintptr_t)generation);
    if (result != 0) {
        portENTER_CRITICAL(&owner_mux);
        bool current = coffee_scale_lifecycle_take_connection_attempt_locked(generation);
        if (current) {
            coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
            connecting_device_set = false;
            memset(&connecting_device, 0, sizeof(connecting_device));
        }
        portEXIT_CRITICAL(&owner_mux);
        if (!current) return;
        begin_reconnect(result);
        set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_CALL, result);
        return;
    }
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_dial_started_locked(generation, peer);
    portEXIT_CRITICAL(&owner_mux);
}
