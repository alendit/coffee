static bool coffee_ble_att_trace_ensure_storage(void) {
    coffee_scale_att_trace_record_t *allocation = NULL;
    bool installed = false;
    portENTER_CRITICAL(&owner_mux);
    if (att_trace.records != NULL) {
        att_trace_storage_failed = false;
        portEXIT_CRITICAL(&owner_mux);
        return true;
    }
    if (att_trace_storage_allocating) {
        portEXIT_CRITICAL(&owner_mux);
        return false;
    }
    att_trace_storage_allocating = true;
    portEXIT_CRITICAL(&owner_mux);

    allocation = heap_caps_malloc(
        sizeof(*allocation) * COFFEE_SCALE_ATT_TRACE_CAPACITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    portENTER_CRITICAL(&owner_mux);
    if (allocation != NULL && coffee_scale_att_trace_set_storage(
            &att_trace, allocation, COFFEE_SCALE_ATT_TRACE_CAPACITY)) {
        installed = true;
        allocation = NULL;
    } else if (att_trace.records != NULL) {
        installed = true;
    }
    att_trace_storage_failed = !installed;
    att_trace_storage_allocating = false;
    portEXIT_CRITICAL(&owner_mux);

    if (allocation != NULL) heap_caps_free(allocation);
    return installed;
}

static mp_obj_t att_trace_snapshot_object(
        const coffee_scale_att_trace_snapshot_t *snapshot,
        bool storage_available, bool storage_failed) {
    mp_obj_t result = mp_obj_new_dict(0);
    const char *state = coffee_scale_att_trace_state_name(snapshot->state);
    put(result, MP_QSTR_state, mp_obj_new_str(state, strlen(state)));
    put(result, MP_QSTR_storage_available,
        mp_obj_new_bool(storage_available));
    put(result, MP_QSTR_storage_failed, mp_obj_new_bool(storage_failed));
    put(result, MP_QSTR_capture_id,
        mp_obj_new_int_from_uint(snapshot->capture_id));
    put(result, MP_QSTR_armed_at_us,
        mp_obj_new_int_from_ull(snapshot->armed_at_us));
    put(result, MP_QSTR_deadline_us,
        mp_obj_new_int_from_ull(snapshot->arm_deadline_us));
    put(result, MP_QSTR_connection_birth_at_us,
        mp_obj_new_int_from_ull(snapshot->connection_birth_at_us));
    put(result, MP_QSTR_connection_birth_seen,
        mp_obj_new_bool(snapshot->connection_birth_seen));
    put(result, MP_QSTR_connected_at_us,
        mp_obj_new_int_from_ull(snapshot->connected_at_us));
    put(result, MP_QSTR_stopped_at_us,
        mp_obj_new_int_from_ull(snapshot->stopped_at_us));
    put(result, MP_QSTR_connection_handle,
        mp_obj_new_int(snapshot->connection_handle));
    put(result, MP_QSTR_connection_generation,
        mp_obj_new_int_from_uint(snapshot->connection_generation));
    put(result, MP_QSTR_disconnect_status,
        mp_obj_new_int(snapshot->disconnect_status));
    put(result, MP_QSTR_capacity, mp_obj_new_int(snapshot->capacity));
    put(result, MP_QSTR_record_count,
        mp_obj_new_int_from_uint(snapshot->record_count));
    put(result, MP_QSTR_dropped_packets,
        mp_obj_new_int_from_uint(snapshot->dropped_packets));
    put(result, MP_QSTR_truncated_packets,
        mp_obj_new_int_from_uint(snapshot->truncated_packets));
    put(result, MP_QSTR_copy_failures,
        mp_obj_new_int_from_uint(snapshot->copy_failures));
    put(result, MP_QSTR_stale_completions,
        mp_obj_new_int_from_uint(snapshot->stale_completions));
    put(result, MP_QSTR_gattc_timeout_seen,
        mp_obj_new_bool(snapshot->gattc_timeout_seen));
    if (snapshot->gattc_timeout_seen) {
        mp_obj_t timeout = mp_obj_new_dict(0);
        put(timeout, MP_QSTR_time_us,
            mp_obj_new_int_from_ull(snapshot->gattc_timeout_at_us));
        put(timeout, MP_QSTR_opcode,
            mp_obj_new_int(snapshot->gattc_timeout_opcode));
        put(timeout, MP_QSTR_connection_handle,
            mp_obj_new_int(snapshot->gattc_timeout_handle));
        put(timeout, MP_QSTR_connection_generation,
            mp_obj_new_int_from_uint(snapshot->gattc_timeout_generation));
        put(timeout, MP_QSTR_cid, mp_obj_new_int(snapshot->gattc_timeout_cid));
        put(timeout, MP_QSTR_status,
            mp_obj_new_int(snapshot->gattc_timeout_status));
        put(timeout, MP_QSTR_requested_reason,
            mp_obj_new_int(snapshot->gattc_timeout_reason));
        put(timeout, MP_QSTR_terminate_result,
            mp_obj_new_int(snapshot->terminate_result));
        put(result, MP_QSTR_gattc_timeout, timeout);
    } else {
        put(result, MP_QSTR_gattc_timeout, mp_const_none);
    }
    return result;
}

static mp_obj_t coffee_ble_att_trace_status(void) {
    ensure_initialized();
    coffee_scale_att_trace_snapshot_t snapshot;
    bool storage_available;
    bool storage_failed;
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_att_trace_snapshot(&att_trace, &snapshot);
    storage_available = att_trace.records != NULL;
    storage_failed = att_trace_storage_failed;
    portEXIT_CRITICAL(&owner_mux);
    return att_trace_snapshot_object(&snapshot, storage_available,
                                    storage_failed);
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_ble_att_trace_status_obj,
                                 coffee_ble_att_trace_status);

static mp_obj_t coffee_ble_att_trace_arm(mp_obj_t duration_obj) {
    mp_int_t duration_seconds = mp_obj_get_int(duration_obj);
    if (duration_seconds < 1 || duration_seconds > 45) {
        mp_raise_ValueError(MP_ERROR_TEXT(
            "ATT trace duration must be 1 to 45 seconds"));
    }
    ensure_initialized();

    bool storage_available = coffee_ble_att_trace_ensure_storage();
    uint32_t capture_id = 0;
    bool armed = false;
    uint8_t state;
    bool storage_failed;
    if (storage_available) {
        uint64_t now_us = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        capture_id = att_trace_next_capture_id + 1U;
        if (capture_id == 0) capture_id = 1;
        armed = coffee_scale_att_trace_arm(&att_trace, capture_id, now_us,
            (uint32_t)duration_seconds * 1000U);
        if (armed) att_trace_next_capture_id = capture_id;
        state = att_trace.state;
        storage_failed = att_trace_storage_failed;
        portEXIT_CRITICAL(&owner_mux);
    } else {
        portENTER_CRITICAL(&owner_mux);
        state = att_trace.state;
        storage_failed = att_trace_storage_failed;
        portEXIT_CRITICAL(&owner_mux);
    }
    if (armed) wake_manager();

    const char *reason = storage_available ?
        (armed ? "" : "capture_active_or_unavailable") : "psram_unavailable";
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_armed, mp_obj_new_bool(armed));
    put(result, MP_QSTR_capture_id, armed ?
        mp_obj_new_int_from_uint(capture_id) : mp_const_none);
    put(result, MP_QSTR_state, mp_obj_new_str(
        coffee_scale_att_trace_state_name(state),
        strlen(coffee_scale_att_trace_state_name(state))));
    put(result, MP_QSTR_storage_failed, mp_obj_new_bool(storage_failed));
    if (!armed) put(result, MP_QSTR_reason,
                    mp_obj_new_str(reason, strlen(reason)));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_1(coffee_ble_att_trace_arm_obj,
                                 coffee_ble_att_trace_arm);

static mp_obj_t coffee_ble_att_trace_stop(void) {
    ensure_initialized();
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    bool stopped;
    uint8_t state;
    portENTER_CRITICAL(&owner_mux);
    stopped = coffee_scale_att_trace_stop(&att_trace, now_us);
    state = att_trace.state;
    portEXIT_CRITICAL(&owner_mux);
    wake_manager();
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_stopped, mp_obj_new_bool(stopped));
    put(result, MP_QSTR_state, mp_obj_new_str(
        coffee_scale_att_trace_state_name(state),
        strlen(coffee_scale_att_trace_state_name(state))));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_0(coffee_ble_att_trace_stop_obj,
                                 coffee_ble_att_trace_stop);

typedef struct {
    coffee_scale_att_trace_record_t record;
    coffee_scale_att_trace_snapshot_t snapshot;
} coffee_ble_att_trace_page_data_t;

static void att_trace_append_pdu_hex(
        vstr_t *hex,
        const coffee_scale_att_trace_record_t *record) {
    static const char hex_digits[] = "0123456789abcdef";
    char *output = vstr_add_len(hex, (size_t)record->captured_length * 2U);
    for (uint16_t index = 0; index < record->captured_length; index++) {
        uint8_t byte = record->pdu[index];
        output[(size_t)index * 2U] = hex_digits[byte >> 4];
        output[(size_t)index * 2U + 1U] = hex_digits[byte & 0x0fU];
    }
}

static mp_obj_t att_trace_record_object(
        const coffee_scale_att_trace_record_t *record) {
    vstr_t hex;
    vstr_init(&hex, (size_t)record->captured_length * 2U + 1U);
    att_trace_append_pdu_hex(&hex, record);
    mp_obj_t pdu_hex = mp_obj_new_str_from_vstr(&hex);
    const char *direction = record->direction == COFFEE_SCALE_ATT_TRACE_TX ?
        "tx" : "rx";
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_time_us, mp_obj_new_int_from_ull(record->time_us));
    put(result, MP_QSTR_direction,
        mp_obj_new_str(direction, strlen(direction)));
    put(result, MP_QSTR_connection_handle,
        mp_obj_new_int(record->connection_handle));
    put(result, MP_QSTR_connection_generation,
        mp_obj_new_int_from_uint(record->connection_generation));
    put(result, MP_QSTR_cid, mp_obj_new_int(record->cid));
    put(result, MP_QSTR_pdu_length,
        mp_obj_new_int_from_uint(record->pdu_length));
    put(result, MP_QSTR_captured_length,
        mp_obj_new_int(record->captured_length));
    put(result, MP_QSTR_result, mp_obj_new_int(record->result));
    put(result, MP_QSTR_flags, mp_obj_new_int(record->flags));
    put(result, MP_QSTR_truncated, mp_obj_new_bool(
        (record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_TRUNCATED) != 0));
    put(result, MP_QSTR_copy_failed, mp_obj_new_bool(
        (record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_COPY_FAILED) != 0));
    put(result, MP_QSTR_result_pending, mp_obj_new_bool(
        (record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_RESULT_PENDING) != 0));
    put(result, MP_QSTR_no_pdu, mp_obj_new_bool(
        (record->flags & COFFEE_SCALE_ATT_TRACE_FLAG_NO_PDU) != 0));
    put(result, MP_QSTR_pdu_hex, pdu_hex);
    return result;
}

static mp_obj_t coffee_ble_att_trace_page(mp_obj_t capture_obj,
                                          mp_obj_t cursor_obj) {
    mp_int_t capture_value = mp_obj_get_int(capture_obj);
    mp_int_t cursor_value = mp_obj_get_int(cursor_obj);
    if (capture_value <= 0 || (uint64_t)capture_value > UINT32_MAX ||
        cursor_value < 0 || (uint64_t)cursor_value > UINT32_MAX) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid ATT trace page cursor"));
    }
    ensure_initialized();
    uint32_t capture_id = (uint32_t)capture_value;
    uint32_t cursor = (uint32_t)cursor_value;
    uint32_t next_cursor = cursor;
    size_t count = 0;
    bool at_end = false;
    bool complete = false;
    coffee_ble_att_trace_page_data_t *page_data =
        m_new_obj(coffee_ble_att_trace_page_data_t);
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_att_trace_snapshot(&att_trace, &page_data->snapshot);
    bool valid = page_data->snapshot.capture_id == capture_id &&
        cursor <= page_data->snapshot.record_count;
    if (valid) {
        count = coffee_scale_att_trace_copy_page(
            &att_trace, capture_id, cursor, &page_data->record, 1,
            &next_cursor);
        at_end = next_cursor == page_data->snapshot.record_count;
        complete = coffee_scale_att_trace_page_complete(
            &att_trace, next_cursor);
    }
    portEXIT_CRITICAL(&owner_mux);
    if (!valid) {
        m_del_obj(coffee_ble_att_trace_page_data_t, page_data);
        mp_raise_ValueError(MP_ERROR_TEXT(
            "ATT trace capture id or cursor is stale"));
    }

    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_capture_id, mp_obj_new_int_from_uint(capture_id));
    put(result, MP_QSTR_cursor, mp_obj_new_int_from_uint(cursor));
    put(result, MP_QSTR_next_cursor, mp_obj_new_int_from_uint(next_cursor));
    const char *state = coffee_scale_att_trace_state_name(
        page_data->snapshot.state);
    put(result, MP_QSTR_state, mp_obj_new_str(state, strlen(state)));
    put(result, MP_QSTR_at_end, mp_obj_new_bool(at_end));
    put(result, MP_QSTR_complete, mp_obj_new_bool(complete));
    put(result, MP_QSTR_record,
        count == 0 ? mp_const_none : att_trace_record_object(&page_data->record));
    m_del_obj(coffee_ble_att_trace_page_data_t, page_data);
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_2(coffee_ble_att_trace_page_obj,
                                 coffee_ble_att_trace_page);

static mp_obj_t coffee_ble_link_diagnostics(void) {
    ensure_initialized();
    coffee_scale_link_diag_snapshot_t snapshot;
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_link_diag_snapshot(&link_diag, &snapshot);
    portEXIT_CRITICAL(&owner_mux);
    coffee_scale_link_diag_sort_snapshot(&snapshot);
    return link_diagnostics_object(&snapshot);
}
