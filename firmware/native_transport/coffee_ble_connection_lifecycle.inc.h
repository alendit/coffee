static bool lifecycle_transition(coffee_scale_owner_state_t next,
                                 coffee_scale_owner_stage_t stage) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    bool ok = coffee_scale_lifecycle_transition(&lifecycle, next, stage);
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
        pending_connection_generation = 0;
        reconnect_deadline_valid = false;
        pending_manual_scan = false;
        pending_selection = false;
        selection_request_pending = false;
        scan_request_pending = false;
        last_runtime_error = lifecycle.error_code;
        last_runtime_stage = stage;
    } else {
        stage_started_us = now_us;
    }
    portEXIT_CRITICAL(&owner_mux);
    return ok;
}

static void lifecycle_fail(coffee_scale_owner_stage_t stage, int error) {
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_lifecycle_fail(&lifecycle, stage, error);
    coffee_scale_live_disconnect(&live);
    connected_device_set = false;
    connecting_device_set = false;
    memset(&connected_device, 0, sizeof(connected_device));
    memset(&connecting_device, 0, sizeof(connecting_device));
    disconnect_pending = false;
    termination_pending = false;
    reset_gatt_link_status_locked();
    connection_handle = BLE_HS_CONN_HANDLE_NONE;
    pending_connection_generation = 0;
    reconnect_deadline_valid = false;
    pending_manual_scan = false;
    pending_selection = false;
    selection_request_pending = false;
    scan_request_pending = false;
    last_runtime_error = error;
    last_runtime_stage = stage;
    portEXIT_CRITICAL(&owner_mux);
}

static void expire_startup_at_deadline(void) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    TaskHandle_t task = NULL;
    portENTER_CRITICAL(&owner_mux);
    bool due = startup_started_us != 0 && now_us >= startup_started_us &&
        now_us - startup_started_us >= COFFEE_BLE_STARTUP_DEADLINE_US;
    if (due && coffee_scale_lifecycle_expire_startup(&lifecycle,
            ESP_ERR_TIMEOUT)) {
        last_runtime_error = ESP_ERR_TIMEOUT;
        last_runtime_stage = lifecycle.stage;
        coffee_scale_live_disconnect(&live);
        connected_device_set = false;
        connecting_device_set = false;
        memset(&connected_device, 0, sizeof(connected_device));
        memset(&connecting_device, 0, sizeof(connecting_device));
        disconnect_pending = false;
        termination_pending = false;
        reset_gatt_link_status_locked();
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
        pending_connection_generation = 0;
        reconnect_deadline_valid = false;
        pending_manual_scan = false;
        pending_selection = false;
        selection_request_pending = false;
        scan_request_pending = false;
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
    last_runtime_stage = stage;
    last_runtime_error = error;
    portEXIT_CRITICAL(&owner_mux);
}

static bool selected_address_matches(const ble_addr_t *address) {
    bool matches;
    portENTER_CRITICAL(&owner_mux);
    matches = remembered_device_set && address != NULL &&
        remembered_device.type == address->type &&
        memcmp(remembered_device.val, address->val, sizeof(address->val)) == 0;
    portEXIT_CRITICAL(&owner_mux);
    return matches;
}

/* Caller holds owner_mux. Retry delay grows to 30 seconds and stays capped;
 * the selected address remains sticky through every attempt. */
static void schedule_reconnect_retry_locked(uint64_t now_us) {
    reconnect_deadline_us =
        coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle, now_us);
    reconnect_deadline_valid = reconnect_deadline_us != 0;
}

static int find_candidate(const ble_addr_t *address) {
    int found = -1;
    portENTER_CRITICAL(&owner_mux);
    for (uint8_t index = 0; index < candidate_count; index++) {
        if (candidates[index].address_type == address->type &&
            memcmp(candidates[index].address, address->val, 6) == 0) {
            found = index;
            break;
        }
    }
    portEXIT_CRITICAL(&owner_mux);
    return found;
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
    char name[COFFEE_BLE_NAME_BYTES];
    bool has_service = false;
    if (!coffee_scale_parse_advertisement(event->data, event->data_length,
            name, sizeof(name), &has_service)) {
        return;
    }
    ble_addr_t address = { .type = event->address_type };
    memcpy(address.val, event->address, sizeof(address.val));
    bool remembered = selected_address_matches(&address);
    if (!has_service && !remembered) return;
    portENTER_CRITICAL(&owner_mux);
    if (event->scan_generation != scan_generation) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    int index = -1;
    for (uint8_t current = 0; current < candidate_count; current++) {
        if (candidates[current].address_type == event->address_type &&
            memcmp(candidates[current].address, event->address, 6) == 0) {
            index = current;
            break;
        }
    }
    if (index < 0) {
        if (candidate_count >= COFFEE_BLE_MAX_CANDIDATES) {
            advertisement_drops++;
            portEXIT_CRITICAL(&owner_mux);
            return;
        }
        index = candidate_count++;
        memset(&candidates[index], 0, sizeof(candidates[index]));
        candidates[index].address_type = event->address_type;
        memcpy(candidates[index].address, event->address, 6);
    }
    if (has_service) candidates[index].has_service = true;
    if (event->rssi != 127) candidates[index].rssi = event->rssi;
    if (name[0] != '\0') coffee_text_copy(candidates[index].name,
        sizeof(candidates[index].name), name);
    portEXIT_CRITICAL(&owner_mux);
}

static bool find_remembered_candidate(ble_addr_t *out) {
    bool found = false;
    portENTER_CRITICAL(&owner_mux);
    if (remembered_device_set) {
        for (uint8_t index = 0; index < candidate_count; index++) {
            if (candidates[index].address_type == remembered_device.type &&
                memcmp(candidates[index].address, remembered_device.val, 6) == 0) {
                out->type = candidates[index].address_type;
                memcpy(out->val, candidates[index].address, 6);
                found = true;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&owner_mux);
    return found;
}

static void begin_reconnect_with_policy(int error, bool schedule_retry) {
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    uint16_t active_handle = BLE_HS_CONN_HANDLE_NONE;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint32_t active_generation = 0;
#endif
    bool terminate_active = false;
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_owner_state_t state = lifecycle.state;
    if (state == COFFEE_SCALE_FAILED) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    if (state != COFFEE_SCALE_RECONNECTING) {
        coffee_scale_owner_stage_t stage = lifecycle.stage;
        if (stage == COFFEE_SCALE_STAGE_NONE ||
            stage == COFFEE_SCALE_STAGE_SUBSCRIBE) {
            stage = COFFEE_SCALE_STAGE_CONNECT;
        }
        if (!coffee_scale_lifecycle_transition(&lifecycle,
                COFFEE_SCALE_RECONNECTING, stage)) {
            coffee_scale_lifecycle_fail(&lifecycle, stage,
                                        error == 0 ? -1 : error);
            coffee_scale_live_disconnect(&live);
            disconnect_pending = false;
            termination_pending = false;
            reset_gatt_link_status_locked();
            connection_handle = BLE_HS_CONN_HANDLE_NONE;
            pending_connection_generation = 0;
        } else {
            stage_started_us = now_us;
        }
    }
    if (error != 0) {
        last_runtime_stage = lifecycle.stage;
        last_runtime_error = error;
    }
    if (lifecycle.state == COFFEE_SCALE_FAILED) {
        reconnect_deadline_valid = false;
        pending_manual_scan = false;
        pending_selection = false;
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
        reconnect_deadline_valid = false;
    } else {
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
        pending_connection_generation = 0;
        reset_gatt_link_status_locked();
        termination_pending = false;
        reset_bookoo_gatt();
        if (schedule_retry) {
            schedule_reconnect_retry_locked(now_us);
        } else {
            reconnect_deadline_valid = false;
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

static void begin_scan(bool manual) {
    uint8_t address_type;
    int identity_status = ble_hs_id_infer_auto(0, &address_type);
    if (identity_status != 0) {
        uint64_t now_us = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        bool reconnect = lifecycle.state == COFFEE_SCALE_RECONNECTING;
        if (reconnect) {
            schedule_reconnect_retry_locked(now_us);
        }
        portEXIT_CRITICAL(&owner_mux);
        if (!reconnect) {
            (void)lifecycle_transition(COFFEE_SCALE_SELECTABLE,
                                       COFFEE_SCALE_STAGE_SCAN);
        }
        set_runtime_error(COFFEE_SCALE_STAGE_SCAN, identity_status);
        return;
    }
    portENTER_CRITICAL(&owner_mux);
    scan_generation++;
    if (scan_generation == 0) scan_generation = 1;
    candidate_count = 0;
    memset(candidates, 0, sizeof(candidates));
    scan_active = true;
    scan_is_manual = manual;
    own_address_type = address_type;
    portEXIT_CRITICAL(&owner_mux);

    struct ble_gap_disc_params parameters = { 0 };
    parameters.passive = 0;
    parameters.filter_duplicates = 1;
    int result = ble_gap_disc(address_type,
                              manual ? COFFEE_BLE_SCAN_MS :
                                       COFFEE_BLE_RECONNECT_SCAN_MS,
                              &parameters,
                              gap_event, NULL);
    if (result != 0) {
        portENTER_CRITICAL(&owner_mux);
        scan_active = false;
        bool reconnect = lifecycle.state == COFFEE_SCALE_RECONNECTING;
        portEXIT_CRITICAL(&owner_mux);
        set_runtime_error(COFFEE_SCALE_STAGE_SCAN, result);
        if (reconnect) {
            uint64_t now_us = (uint64_t)esp_timer_get_time();
            portENTER_CRITICAL(&owner_mux);
            schedule_reconnect_retry_locked(now_us);
            portEXIT_CRITICAL(&owner_mux);
        } else {
            (void)lifecycle_transition(COFFEE_SCALE_SELECTABLE,
                                       COFFEE_SCALE_STAGE_SCAN);
        }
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
    pending_connection_generation = generation;
    coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
    connecting_device = *peer;
    connecting_device_set = true;
    portEXIT_CRITICAL(&owner_mux);
    int result = ble_gap_connect(own_address_type, peer, COFFEE_BLE_CONNECT_MS,
                                 NULL, gap_event,
                                 (void *)(uintptr_t)generation);
    if (result != 0) {
        portENTER_CRITICAL(&owner_mux);
        if (pending_connection_generation == generation) {
            pending_connection_generation = 0;
            coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
            connecting_device_set = false;
            memset(&connecting_device, 0, sizeof(connecting_device));
        }
        portEXIT_CRITICAL(&owner_mux);
        begin_reconnect(result);
        set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_CALL, result);
        return;
    }
    portENTER_CRITICAL(&owner_mux);
    connecting_device = *peer;
    connecting_device_set = true;
    remembered_device = *peer;
    remembered_device_set = true;
    reconnect_deadline_valid = false;
    portEXIT_CRITICAL(&owner_mux);
}
