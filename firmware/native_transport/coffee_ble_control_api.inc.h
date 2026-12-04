static int parse_address(const char *text, uint8_t address[6]) {
    if (text == NULL || strlen(text) != 17) return -1;
    for (size_t index = 0; index < 6; index++) {
        size_t offset = index * 3;
        char high = text[offset], low = text[offset + 1];
        int hi = high >= '0' && high <= '9' ? high - '0' :
            high >= 'A' && high <= 'F' ? high - 'A' + 10 :
            high >= 'a' && high <= 'f' ? high - 'a' + 10 : -1;
        int lo = low >= '0' && low <= '9' ? low - '0' :
            low >= 'A' && low <= 'F' ? low - 'A' + 10 :
            low >= 'a' && low <= 'f' ? low - 'a' + 10 : -1;
        if (hi < 0 || lo < 0 || (index < 5 && text[offset + 2] != ':')) return -1;
        address[5 - index] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static mp_obj_t coffee_ble_configure(mp_obj_t address_obj,
                                     mp_obj_t address_type_obj) {
    ensure_initialized();
    const char *address_text = mp_obj_str_get_str(address_obj);
    mp_int_t address_type = mp_obj_get_int(address_type_obj);
    if (address_type < 0 || address_type > 1) {
        mp_raise_ValueError(MP_ERROR_TEXT("BLE address type must be 0 or 1"));
    }
    ble_addr_t address = { .type = (uint8_t)address_type };
    if (parse_address(address_text, address.val) != 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("BLE address must use six colon-separated octets"));
    }
    portENTER_CRITICAL(&owner_mux);
    bool same = remembered_device_set && remembered_device.type == address.type &&
        memcmp(remembered_device.val, address.val, sizeof(address.val)) == 0;
    if (lifecycle.state != COFFEE_SCALE_DISABLED && !same) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("BLE owner already started with another selection"));
    }
    remembered_device = address;
    remembered_device_set = true;
    portEXIT_CRITICAL(&owner_mux);
    submit_scale_quality(COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
        (uint64_t)esp_timer_get_time(), 0, 0, address.type, address.val,
        1, 0, 0);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_ble_configure_obj, coffee_ble_configure);

static mp_obj_t coffee_ble_scan(void) {
    ensure_initialized();
    owner_request_t request = { .kind = REQUEST_SCAN };
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_owner_state_t state = lifecycle.state;
    bool accepted_state = state == COFFEE_SCALE_SELECTABLE ||
        state == COFFEE_SCALE_READY || state == COFFEE_SCALE_RECONNECTING;
    if (!accepted_state || request_queue == NULL || scan_request_pending ||
        pending_manual_scan || scan_active || selection_request_pending ||
        pending_selection) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("scale scan is unavailable in the current state"));
    }
    BaseType_t queued = xQueueSend(request_queue, &request, 0);
    if (queued == pdTRUE) scan_request_pending = true;
    portEXIT_CRITICAL(&owner_mux);
    if (queued != pdTRUE) {
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("scale request queue is full"));
    }
    wake_manager();
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_ble_scan_obj, coffee_ble_scan);

static mp_obj_t coffee_ble_select(mp_obj_t candidate_id_obj,
                                  mp_obj_t generation_obj) {
    ensure_initialized();
    mp_int_t candidate_id = mp_obj_get_int(candidate_id_obj);
    mp_int_t generation = mp_obj_get_int(generation_obj);
    if (candidate_id < 0 || candidate_id >= COFFEE_BLE_MAX_CANDIDATES ||
        generation < 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("candidate id or scan generation is invalid"));
    }
    owner_request_t request = { .kind = REQUEST_SELECT };
    scale_candidate_t selected;
    uint32_t generation_for_event = 0;
    portENTER_CRITICAL(&owner_mux);
    bool state_ok = lifecycle.state == COFFEE_SCALE_SELECTABLE ||
        lifecycle.state == COFFEE_SCALE_READY ||
        lifecycle.state == COFFEE_SCALE_RECONNECTING;
    if (!state_ok || (uint32_t)generation != scan_generation ||
        (uint8_t)candidate_id >= candidate_count || request_queue == NULL ||
        selection_request_pending || pending_selection ||
        scan_request_pending || pending_manual_scan || scan_active) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("candidate is stale or not selectable"));
    }
    selected = candidates[candidate_id];
    generation_for_event = live.generation;
    request.address_type = selected.address_type;
    memcpy(request.address, selected.address, sizeof(request.address));
    request.candidate_id = (uint8_t)candidate_id;
    request.scan_generation = (uint32_t)generation;
    if (xQueueSend(request_queue, &request, 0) != pdTRUE) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("scale request queue is full"));
    }
    selection_request_pending = true;
    remembered_device.type = selected.address_type;
    memcpy(remembered_device.val, selected.address, sizeof(remembered_device.val));
    remembered_device_set = true;
    portEXIT_CRITICAL(&owner_mux);
    submit_scale_quality(COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
        (uint64_t)esp_timer_get_time(), generation_for_event, 0,
        selected.address_type, selected.address, 1, 0, 0);
    wake_manager();
    return candidate_object(&selected, (uint8_t)candidate_id, (uint32_t)generation);
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_ble_select_obj, coffee_ble_select);

#ifdef COFFEE_BLE_ATT_RX_DIAG
static mp_obj_t coffee_ble_probe(mp_obj_t kind_obj) {
    ensure_initialized();
    size_t name_length = 0;
    const char *name = mp_obj_str_get_data(kind_obj, &name_length);
    coffee_scale_diag_probe_kind_t kind;
    if (name_length == 3 && memcmp(name, "mtu", 3) == 0) {
        kind = COFFEE_SCALE_DIAG_PROBE_MTU;
    } else if (name_length == 21 &&
        memcmp(name, "command_notifications", 21) == 0) {
        kind = COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS;
    } else {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "probe must be 'mtu' or 'command_notifications'"));
    }

    owner_request_t request = { .kind = REQUEST_DIAG_PROBE,
        .probe_kind = kind };
    portENTER_CRITICAL(&owner_mux);
    if (lifecycle.state != COFFEE_SCALE_READY || !live.connected ||
        disconnect_pending || scan_request_pending || selection_request_pending ||
        termination_pending || tare_state == TARE_QUEUED ||
        tare_state == TARE_SUBMITTED ||
        (cccd_readback_started && !cccd_readback_result_seen) ||
        request_queue == NULL) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("diagnostic probe requires a ready connection"));
    }
    uint32_t previous_id = diagnostic_probe.request_id;
    request.probe_id = previous_id + 1;
    if (request.probe_id == 0) request.probe_id = 1;
    coffee_scale_diag_probe_t previous = diagnostic_probe;
    if (!coffee_scale_diag_probe_admit(&diagnostic_probe, kind,
            request.probe_id, connection_handle, live.generation)) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("a diagnostic probe is already pending"));
    }
    if (xQueueSend(request_queue, &request, 0) != pdTRUE) {
        diagnostic_probe = previous;
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("scale request queue is full"));
    }
    if (kind == COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS) {
        diagnostic_command_cccd = 0;
    }
    portEXIT_CRITICAL(&owner_mux);
    wake_manager();
    return mp_obj_new_int_from_uint(request.probe_id);
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_ble_probe_obj, coffee_ble_probe);
#endif

static mp_obj_t coffee_ble_tare_with_ack(mp_obj_t acknowledge_obj) {
    ensure_initialized();
    mp_int_t acknowledge = mp_obj_get_int(acknowledge_obj);
    if (acknowledge < 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("tare acknowledgement id must be nonnegative"));
    }
    owner_request_t request = { .kind = REQUEST_TARE,
        .acknowledge_tare_id = (uint32_t)acknowledge };
    uint64_t request_started_us = (uint64_t)esp_timer_get_time();
    uint8_t request_address_type = 0;
    uint8_t request_address[6] = { 0 };
    uint32_t request_generation = 0;
    uint32_t request_sequence = 0;
    portENTER_CRITICAL(&owner_mux);
    if (lifecycle.state != COFFEE_SCALE_READY || !live.connected ||
        command_value_handle == 0) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("scale is not ready for tare"));
    }
    if (tare_diagnostic_busy_locked()) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("diagnostic GATT operation is still pending"));
    }
    if (!coffee_scale_tare_request_allowed(tare_state, tare_id,
            request.acknowledge_tare_id)) {
        bool pending = tare_state == TARE_QUEUED || tare_state == TARE_SUBMITTED ||
            tare_state == TARE_TRANSPORT_COMPLETE;
        bool no_prior = tare_id == 0 && request.acknowledge_tare_id != 0;
        portEXIT_CRITICAL(&owner_mux);
        if (pending) {
            mp_raise_msg(&mp_type_RuntimeError,
                MP_ERROR_TEXT("previous tare is still pending"));
        }
        if (no_prior) {
            mp_raise_ValueError(MP_ERROR_TEXT("there is no prior tare to acknowledge"));
        }
        mp_raise_msg(&mp_type_RuntimeError,
            MP_ERROR_TEXT("read the previous tare disposition before requesting another"));
    }
    if (!queue_tare_locked(&request, request_started_us)) {
        portEXIT_CRITICAL(&owner_mux);
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("scale request queue is full"));
    }
    request_address_type = tare_address_type;
    memcpy(request_address, tare_address, sizeof(request_address));
    request_generation = tare_generation;
    request_sequence = tare_sequence_at_transport;
    portEXIT_CRITICAL(&owner_mux);
    submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_REQUEST,
        request_started_us, request_generation, request_sequence,
        request_address_type, request_address, 1, request.tare_id,
        (int32_t)request.acknowledge_tare_id);
    wake_manager();
    return mp_obj_new_int_from_uint(request.tare_id);
}
