static mp_obj_t candidate_object(const scale_candidate_t *candidate,
                                uint8_t candidate_id, uint32_t generation) {
    mp_obj_t item = mp_obj_new_dict(0);
    char address[18];
    format_address(candidate->address, address);
    put(item, MP_QSTR_candidate_id, mp_obj_new_int(candidate_id));
    put(item, MP_QSTR_scan_generation, mp_obj_new_int_from_uint(generation));
    put(item, MP_QSTR_address, mp_obj_new_str(address, 17));
    put(item, MP_QSTR_address_type, mp_obj_new_int(candidate->address_type));
    put(item, MP_QSTR_rssi, mp_obj_new_int(candidate->rssi));
    put(item, MP_QSTR_name, mp_obj_new_str(candidate->name,
                                            strlen(candidate->name)));
    put(item, MP_QSTR_service_uuid, mp_obj_new_int(0x0FFE));
    return item;
}

bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *output) {
    if (output == NULL) return false;
    memset(output, 0, sizeof(*output));
    coffee_scale_snapshot_t sample;
    memset(&sample, 0, sizeof(sample));
    portENTER_CRITICAL(&owner_mux);
    output->selected = remembered_device_set ? 1U : 0U;
    if (remembered_device_set) {
        output->address_type = remembered_device.type;
        memcpy(output->address, remembered_device.val,
               sizeof(output->address));
    }
    output->connected = live.connected && !disconnect_pending ? 1U : 0U;
    output->ready = lifecycle.state == COFFEE_SCALE_READY &&
        !disconnect_pending ? 1U : 0U;
    output->connection_generation = live.generation;
    coffee_scale_live_snapshot(&live, output->ready != 0U, &sample);
    output->sample_valid = sample.valid ? 1U : 0U;
    output->sample_generation = sample.generation;
    output->sample_sequence = sample.sequence;
    output->sample_received_us = sample.received_us;
    portEXIT_CRITICAL(&owner_mux);
    return true;
}

static mp_obj_t status_object(void) {
    ensure_initialized();
    expire_startup_at_deadline();
    coffee_scale_lifecycle_t owner;
    scale_candidate_t candidate_copy[COFFEE_BLE_MAX_CANDIDATES];
    uint8_t count;
    uint32_t generation;
    uint32_t event_drops, adv_drops;
    uint32_t notify_callbacks, notify_matches, notify_rejections;
    uint32_t notify_copy_failures, notify_handoff_failures;
    uint16_t service_start, service_end, notify_definition, notify_value;
    uint16_t notify_end, command_value, cccd_handle;
    uint16_t last_notify_conn, last_notify_attr, last_notify_length_copy;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    uint32_t att_ingress_count;
    uint16_t att_ingress_conn, att_ingress_attr;
    coffee_scale_att_rx_diag_t att_rx_copy;
    int32_t cccd_read_status, cccd_read_copy_status;
    uint16_t cccd_read_length, cccd_read_conn, cccd_read_attr;
    uint8_t cccd_read_value[2];
    bool cccd_read_started, cccd_read_seen;
    coffee_scale_diag_probe_t diagnostic_probe_copy;
    uint16_t diagnostic_att_mtu_copy, diagnostic_command_cccd_copy;
    uint8_t link_diag_count_copy, link_diag_pending_origin_copy;
    uint8_t link_diag_pending_reason_copy;
    uint16_t link_diag_pending_handle_copy;
    uint32_t link_diag_overwritten_copy, link_diag_next_sequence_copy;
    uint32_t link_diag_pending_sequence_copy;
    uint32_t link_diag_pending_generation_copy;
    bool link_diag_pending_active_copy;
#endif
    gatt_phase_t current_gatt_phase;
    notify_reason_t current_notify_reason;
    int32_t runtime_error;
    coffee_scale_owner_stage_t runtime_stage;
    bool selected;
    ble_addr_t selected_address;
    bool is_connected;
    uint8_t retry_count;
    tare_state_t tare;
    uint32_t current_tare_id;
    uint32_t visible_tare_id;
    uint32_t current_connection_generation;
    int32_t tare_status;
    uint64_t tare_started, tare_completed;
    coffee_bookoo_timer_status_t brew_timer_status;
    uint32_t brew_timer_event_drops;
    uint64_t gatt_ready_at_us_copy;
    uint64_t stage_started, start_started;
    coffee_scale_snapshot_t snapshot;
    uint32_t start_internal_free_copy, start_internal_largest_copy;
    uint32_t start_psram_free_copy, start_psram_largest_copy;
    nimble_init_memory_t nimble_memory_copy;
    uint32_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t internal_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    portENTER_CRITICAL(&owner_mux);
    owner = lifecycle;
    count = candidate_count;
    if (count > COFFEE_BLE_MAX_CANDIDATES) count = COFFEE_BLE_MAX_CANDIDATES;
    memcpy(candidate_copy, candidates, count * sizeof(candidate_copy[0]));
    generation = scan_generation;
    event_drops = callback_event_drops;
    adv_drops = advertisement_drops;
    notify_callbacks = notify_callback_count;
    notify_matches = notify_route_match_count;
    notify_rejections = notify_route_reject_count;
    notify_copy_failures = notify_copy_failure_count;
    notify_handoff_failures = notify_handoff_failure_count;
    service_start = gatt_service_start_handle;
    service_end = gatt_service_end_handle;
    notify_definition = gatt_notify_definition_handle;
    notify_value = notify_callback_handle;
    notify_end = gatt_notify_end_handle;
    command_value = command_value_handle;
    cccd_handle = gatt_cccd_handle;
    current_gatt_phase = gatt_phase;
    last_notify_conn = last_notify_conn_handle;
    last_notify_attr = last_notify_attr_handle;
    last_notify_length_copy = last_notify_length;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    att_ingress_count = att_notify_ingress_count;
    att_ingress_conn = att_notify_ingress_conn_handle;
    att_ingress_attr = att_notify_ingress_attr_handle;
    att_rx_copy = att_rx_diag;
    cccd_read_status = cccd_readback_status;
    cccd_read_copy_status = cccd_readback_copy_status;
    cccd_read_length = cccd_readback_length;
    cccd_read_conn = cccd_readback_conn_handle;
    cccd_read_attr = cccd_readback_attr_handle;
    memcpy(cccd_read_value, cccd_readback_value, sizeof(cccd_read_value));
    cccd_read_started = cccd_readback_started;
    cccd_read_seen = cccd_readback_result_seen;
    diagnostic_probe_copy = diagnostic_probe;
    diagnostic_att_mtu_copy = diagnostic_att_mtu;
    diagnostic_command_cccd_copy = diagnostic_command_cccd;
    link_diag_count_copy = link_diag.count;
    link_diag_overwritten_copy = link_diag.overwritten;
    link_diag_next_sequence_copy = link_diag.next_sequence;
    link_diag_pending_active_copy = link_diag.pending_active;
    link_diag_pending_origin_copy = link_diag.pending_origin;
    link_diag_pending_reason_copy = link_diag.pending_reason;
    link_diag_pending_handle_copy = link_diag.pending_connection_handle;
    link_diag_pending_sequence_copy = link_diag.pending_sequence;
    link_diag_pending_generation_copy = link_diag.pending_generation;
#endif
    current_notify_reason = last_notify_reason;
    runtime_error = last_runtime_error;
    runtime_stage = last_runtime_stage;
    selected = remembered_device_set;
    selected_address = remembered_device;
    is_connected = live.connected && !disconnect_pending;
    current_connection_generation = live.generation;
    retry_count = lifecycle.reconnect_attempts;
    tare = tare_state;
    current_tare_id = tare_id;
    visible_tare_id = tare_acknowledged_id;
    tare_status = tare_transport_status;
    tare_started = tare_started_us;
    tare_completed = tare_completed_us;
    brew_timer_event_drops = coffee_timer_snapshot(&brew_timer_owner,
        &brew_timer_events, &brew_timer_status);
    gatt_ready_at_us_copy = gatt_ready_at_us;
    stage_started = stage_started_us;
    start_started = startup_started_us;
    coffee_scale_live_snapshot(&live,
        owner.state == COFFEE_SCALE_READY && !disconnect_pending, &snapshot);
    start_internal_free_copy = start_internal_free;
    start_internal_largest_copy = start_internal_largest;
    start_psram_free_copy = start_psram_free;
    start_psram_largest_copy = start_psram_largest;
    nimble_memory_copy = nimble_init_memory;
    portEXIT_CRITICAL(&owner_mux);
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    uint64_t stage_age_ms = now_us >= stage_started ?
        (now_us - stage_started) / 1000ULL : 0;
    uint64_t startup_elapsed_ms = start_started != 0 && now_us >= start_started ?
        (now_us - start_started) / 1000ULL : 0;
    uint64_t age_ms = snapshot.valid && now_us >= snapshot.received_us ?
        (now_us - snapshot.received_us) / 1000ULL : UINT64_MAX;
    mp_obj_t result = mp_obj_new_dict(0);
    put(result, MP_QSTR_state, state_name(owner.state));
    put(result, MP_QSTR_stage, stage_name(owner.stage));
    put(result, MP_QSTR_stage_age_ms, mp_obj_new_int_from_ull(stage_age_ms));
    put(result, MP_QSTR_startup_elapsed_ms,
        start_started == 0 ? mp_const_none : mp_obj_new_int_from_ull(startup_elapsed_ms));
    put(result, MP_QSTR_startup_deadline_ms,
        mp_obj_new_int(COFFEE_BLE_STARTUP_DEADLINE_US / 1000ULL));
    put(result, MP_QSTR_start_requested, mp_obj_new_bool(owner.start_requested));
    put(result, MP_QSTR_error_code, mp_obj_new_int(owner.error_code));
    put(result, MP_QSTR_last_error_code, mp_obj_new_int(runtime_error));
    put(result, MP_QSTR_last_error_stage, stage_name(runtime_stage));
    put(result, MP_QSTR_connected, mp_obj_new_bool(is_connected));
    put(result, MP_QSTR_gatt_phase,
        mp_obj_new_str(gatt_phase_name(current_gatt_phase),
                       strlen(gatt_phase_name(current_gatt_phase))));
    put(result, MP_QSTR_gatt_service_start_handle, mp_obj_new_int(service_start));
    put(result, MP_QSTR_gatt_service_end_handle, mp_obj_new_int(service_end));
    put(result, MP_QSTR_gatt_notify_definition_handle,
        mp_obj_new_int(notify_definition));
    put(result, MP_QSTR_gatt_notify_value_handle, mp_obj_new_int(notify_value));
    put(result, MP_QSTR_gatt_notify_end_handle, mp_obj_new_int(notify_end));
    put(result, MP_QSTR_gatt_command_value_handle, mp_obj_new_int(command_value));
    put(result, MP_QSTR_gatt_cccd_handle, mp_obj_new_int(cccd_handle));
    put(result, MP_QSTR_notification_callbacks_seen,
        mp_obj_new_int_from_uint(notify_callbacks));
    put(result, MP_QSTR_notification_route_matches,
        mp_obj_new_int_from_uint(notify_matches));
    put(result, MP_QSTR_notification_route_rejections,
        mp_obj_new_int_from_uint(notify_rejections));
    put(result, MP_QSTR_notification_copy_failures,
        mp_obj_new_int_from_uint(notify_copy_failures));
    put(result, MP_QSTR_notification_handoff_failures,
        mp_obj_new_int_from_uint(notify_handoff_failures));
#ifdef COFFEE_BLE_ATT_RX_DIAG
    put(result, MP_QSTR_att_notify_ingress_count,
        mp_obj_new_int_from_uint(att_ingress_count));
    put(result, MP_QSTR_att_notify_ingress_connection_handle,
        mp_obj_new_int(att_ingress_conn));
    put(result, MP_QSTR_att_notify_ingress_attribute_handle,
        mp_obj_new_int(att_ingress_attr));
    mp_obj_t att_rx = mp_obj_new_dict(0);
    put(att_rx, MP_QSTR_att_rx_total,
        mp_obj_new_int_from_uint(att_rx_copy.all));
    put(att_rx, MP_QSTR_att_rx_notify,
        mp_obj_new_int_from_uint(att_rx_copy.notify));
    put(att_rx, MP_QSTR_att_rx_indicate,
        mp_obj_new_int_from_uint(att_rx_copy.indicate));
    put(att_rx, MP_QSTR_att_rx_multi_notify,
        mp_obj_new_int_from_uint(att_rx_copy.multi_notify));
    put(att_rx, MP_QSTR_att_rx_gatt_response,
        mp_obj_new_int_from_uint(att_rx_copy.gatt_response));
    put(att_rx, MP_QSTR_att_rx_other,
        mp_obj_new_int_from_uint(att_rx_copy.other));
    put(att_rx, MP_QSTR_att_rx_notify_pullup_failures,
        mp_obj_new_int_from_uint(att_rx_copy.notify_pullup_failures));
    put(att_rx, MP_QSTR_att_rx_last_connection_handle,
        att_rx_copy.all == 0 ? mp_const_none :
        mp_obj_new_int(att_rx_copy.last_connection_handle));
    put(att_rx, MP_QSTR_att_rx_last_opcode,
        att_rx_copy.all == 0 ? mp_const_none :
        mp_obj_new_int(att_rx_copy.last_opcode));
    put(att_rx, MP_QSTR_att_rx_last_bucket,
        att_rx_copy.all == 0 ? mp_const_none :
        mp_obj_new_str(att_rx_bucket_name(att_rx_copy.last_bucket),
                       strlen(att_rx_bucket_name(att_rx_copy.last_bucket))));
    put(att_rx, MP_QSTR_att_rx_pullup_connection_handle,
        att_rx_copy.notify_pullup_failures == 0 ? mp_const_none :
        mp_obj_new_int(att_rx_copy.notify_pullup_connection_handle));
    put(att_rx, MP_QSTR_att_rx_pullup_result,
        att_rx_copy.notify_pullup_failures == 0 ? mp_const_none :
        mp_obj_new_int(att_rx_copy.notify_pullup_result));
    put(result, MP_QSTR_att_rx, att_rx);
    put(result, MP_QSTR_cccd_readback_started,
        mp_obj_new_bool(cccd_read_started));
    put(result, MP_QSTR_cccd_readback_result_seen,
        mp_obj_new_bool(cccd_read_seen));
    put(result, MP_QSTR_cccd_readback_status,
        mp_obj_new_int(cccd_read_status));
    put(result, MP_QSTR_cccd_readback_copy_status,
        mp_obj_new_int(cccd_read_copy_status));
    put(result, MP_QSTR_cccd_readback_length,
        mp_obj_new_int(cccd_read_length));
    put(result, MP_QSTR_cccd_readback_connection_handle,
        mp_obj_new_int(cccd_read_conn));
    put(result, MP_QSTR_cccd_readback_attribute_handle,
        mp_obj_new_int(cccd_read_attr));
    put(result, MP_QSTR_cccd_readback_byte0,
        mp_obj_new_int(cccd_read_value[0]));
    put(result, MP_QSTR_cccd_readback_byte1,
        mp_obj_new_int(cccd_read_value[1]));
    put(result, MP_QSTR_att_mtu, diagnostic_att_mtu_copy == 0 ?
        mp_const_none : mp_obj_new_int(diagnostic_att_mtu_copy));
    put(result, MP_QSTR_diagnostic_command_cccd_handle,
        diagnostic_command_cccd_copy == 0 ? mp_const_none :
        mp_obj_new_int(diagnostic_command_cccd_copy));
    mp_obj_t diagnostic = mp_obj_new_dict(0);
    put(diagnostic, MP_QSTR_admitted, mp_obj_new_bool(
        diagnostic_probe_copy.kind != COFFEE_SCALE_DIAG_PROBE_NONE));
    put(diagnostic, MP_QSTR_kind, mp_obj_new_str(
        diagnostic_probe_kind_name(diagnostic_probe_copy.kind),
        strlen(diagnostic_probe_kind_name(diagnostic_probe_copy.kind))));
    put(diagnostic, MP_QSTR_state, mp_obj_new_str(
        diagnostic_probe_state_name(diagnostic_probe_copy.state),
        strlen(diagnostic_probe_state_name(diagnostic_probe_copy.state))));
    put(diagnostic, MP_QSTR_request_id,
        mp_obj_new_int_from_uint(diagnostic_probe_copy.request_id));
    put(diagnostic, MP_QSTR_connection_generation,
        mp_obj_new_int_from_uint(diagnostic_probe_copy.generation));
    put(diagnostic, MP_QSTR_connection_handle,
        mp_obj_new_int(diagnostic_probe_copy.connection));
    put(diagnostic, MP_QSTR_status,
        mp_obj_new_int(diagnostic_probe_copy.status));
    put(diagnostic, MP_QSTR_value,
        mp_obj_new_int(diagnostic_probe_copy.value));
    put(result, MP_QSTR_diagnostic_probe, diagnostic);
    mp_obj_t link_status = mp_obj_new_dict(0);
    put(link_status, MP_QSTR_capacity,
        mp_obj_new_int(COFFEE_SCALE_LINK_DIAG_CAPACITY));
    put(link_status, MP_QSTR_count, mp_obj_new_int(link_diag_count_copy));
    put(link_status, MP_QSTR_overwritten,
        mp_obj_new_int_from_uint(link_diag_overwritten_copy));
    put(link_status, MP_QSTR_next_sequence,
        mp_obj_new_int_from_uint(link_diag_next_sequence_copy));
    mp_obj_t pending_termination = mp_obj_new_dict(0);
    put(pending_termination, MP_QSTR_active,
        mp_obj_new_bool(link_diag_pending_active_copy));
    if (link_diag_pending_active_copy) {
        const char *origin = coffee_scale_link_diag_origin_name(
            link_diag_pending_origin_copy);
        put(pending_termination, MP_QSTR_origin,
            mp_obj_new_str(origin, strlen(origin)));
        put(pending_termination, MP_QSTR_requested_reason,
            mp_obj_new_int(link_diag_pending_reason_copy));
        put(pending_termination, MP_QSTR_conn_handle,
            mp_obj_new_int(link_diag_pending_handle_copy));
        put(pending_termination, MP_QSTR_generation,
            mp_obj_new_int_from_uint(link_diag_pending_generation_copy));
        put(pending_termination, MP_QSTR_sequence,
            mp_obj_new_int_from_uint(link_diag_pending_sequence_copy));
    }
    put(link_status, MP_QSTR_pending_termination, pending_termination);
    put(result, MP_QSTR_link_diagnostics, link_status);
#endif
    put(result, MP_QSTR_last_notification_connection_handle,
        mp_obj_new_int(last_notify_conn));
    put(result, MP_QSTR_last_notification_attribute_handle,
        mp_obj_new_int(last_notify_attr));
    put(result, MP_QSTR_last_notification_length,
        mp_obj_new_int(last_notify_length_copy));
    put(result, MP_QSTR_last_notification_reason,
        mp_obj_new_str(notify_reason_name(current_notify_reason),
                       strlen(notify_reason_name(current_notify_reason))));
    put(result, MP_QSTR_reconnect_attempts, mp_obj_new_int(retry_count));
    put(result, MP_QSTR_connection_generation,
        mp_obj_new_int_from_uint(current_connection_generation));
    put(result, MP_QSTR_scan_generation, mp_obj_new_int_from_uint(generation));
    mp_obj_t candidate_list = mp_obj_new_list(0, NULL);
    for (uint8_t index = 0; index < count; index++) {
        mp_obj_list_append(candidate_list,
                           candidate_object(&candidate_copy[index], index,
                                            generation));
    }
    put(result, MP_QSTR_candidates, candidate_list);
    put(result, MP_QSTR_selected_device, mp_const_none);
    if (selected) {
        char address[18];
        format_address(selected_address.val, address);
        mp_obj_t device = mp_obj_new_dict(0);
        put(device, MP_QSTR_address, mp_obj_new_str(address, 17));
        put(device, MP_QSTR_address_type, mp_obj_new_int(selected_address.type));
        put(result, MP_QSTR_selected_device, device);
    }
    put(result, MP_QSTR_sample_valid, mp_obj_new_bool(snapshot.valid));
    put(result, MP_QSTR_sample_fresh, mp_obj_new_bool(snapshot.valid &&
        age_ms <= COFFEE_BLE_SAMPLE_FRESH_MS));
    put(result, MP_QSTR_sample_age_ms, snapshot.valid ?
        mp_obj_new_int_from_ull(age_ms) : mp_const_none);
    put(result, MP_QSTR_sample_received_us, snapshot.valid ?
        mp_obj_new_int_from_ull(snapshot.received_us) : mp_const_none);
    put(result, MP_QSTR_sample_sequence, mp_obj_new_int_from_uint(snapshot.sequence));
    put(result, MP_QSTR_sample_generation, mp_obj_new_int_from_uint(snapshot.generation));
    put(result, MP_QSTR_weight_cg, snapshot.valid ?
        mp_obj_new_int(snapshot.decoded.weight_cg) : mp_const_none);
    put(result, MP_QSTR_filtered_weight_cg, snapshot.valid ?
        mp_obj_new_int(snapshot.filtered_weight_cg) : mp_const_none);
    put(result, MP_QSTR_reported_flow_cg_s, snapshot.valid ?
        mp_obj_new_int(snapshot.decoded.flow_cg_s) : mp_const_none);
    put(result, MP_QSTR_scale_timer_ms, snapshot.valid ?
        mp_obj_new_int_from_uint(snapshot.decoded.scale_timer_ms) : mp_const_none);
    put(result, MP_QSTR_display_unit_code, snapshot.valid ?
        mp_obj_new_int(snapshot.decoded.display_unit_code) : mp_const_none);
    put(result, MP_QSTR_battery_percent, snapshot.valid ?
        mp_obj_new_int(snapshot.decoded.battery_percent) : mp_const_none);
    put(result, MP_QSTR_smoothing, snapshot.valid ?
        mp_obj_new_int(snapshot.decoded.smoothing) : mp_const_none);
    put(result, MP_QSTR_raw_byte_18, snapshot.valid ?
        mp_obj_new_int(snapshot.decoded.raw_byte_18) : mp_const_none);
    put(result, MP_QSTR_invalid_frames, mp_obj_new_int_from_uint(snapshot.invalid_frames));
    put(result, MP_QSTR_stale_generation_frames,
        mp_obj_new_int_from_uint(snapshot.stale_generation_frames));
    put(result, MP_QSTR_lost_frames, mp_obj_new_int_from_uint(snapshot.lost_frames));
    put(result, MP_QSTR_callback_event_drops, mp_obj_new_int_from_uint(event_drops));
    put(result, MP_QSTR_advertisement_drops, mp_obj_new_int_from_uint(adv_drops));
    mp_obj_t tare_object = mp_obj_new_dict(0);
    put(tare_object, MP_QSTR_request_id, mp_obj_new_int_from_uint(current_tare_id));
    put(tare_object, MP_QSTR_state, mp_obj_new_str(tare_state_string(tare),
                                            strlen(tare_state_string(tare))));
    put(tare_object, MP_QSTR_acknowledged_request_id,
        mp_obj_new_int_from_uint(visible_tare_id));
    put(tare_object, MP_QSTR_transport_status, mp_obj_new_int(tare_status));
    put(tare_object, MP_QSTR_started_us, tare_started == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(tare_started));
    put(tare_object, MP_QSTR_completed_us, tare_completed == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(tare_completed));
    put(result, MP_QSTR_tare, tare_object);
    mp_obj_t brew_timer = mp_obj_new_dict(0);
    const char *brew_timer_state = coffee_bookoo_timer_state_name(
        brew_timer_status.state);
    const char *brew_timer_command = coffee_bookoo_timer_command_name(
        brew_timer_status.last_command);
    const char *brew_timer_physical =
        brew_timer_status.last_command == COFFEE_BOOKOO_TIMER_COMMAND_NONE ?
            "not_attempted" : "unconfirmed";
    put(brew_timer, MP_QSTR_state,
        mp_obj_new_str(brew_timer_state, strlen(brew_timer_state)));
    put(brew_timer, MP_QSTR_command,
        mp_obj_new_str(brew_timer_command, strlen(brew_timer_command)));
    put(brew_timer, MP_QSTR_reset_state, mp_obj_new_str(
        coffee_bookoo_timer_command_state_name(brew_timer_status.reset_state),
        strlen(coffee_bookoo_timer_command_state_name(
            brew_timer_status.reset_state))));
    put(brew_timer, MP_QSTR_start_state, mp_obj_new_str(
        coffee_bookoo_timer_command_state_name(brew_timer_status.start_state),
        strlen(coffee_bookoo_timer_command_state_name(
            brew_timer_status.start_state))));
    put(brew_timer, MP_QSTR_stop_state, mp_obj_new_str(
        coffee_bookoo_timer_command_state_name(brew_timer_status.stop_state),
        strlen(coffee_bookoo_timer_command_state_name(
            brew_timer_status.stop_state))));
    put(brew_timer, MP_QSTR_reason, mp_obj_new_str(
        coffee_bookoo_timer_reason_name(brew_timer_status.reason),
        strlen(coffee_bookoo_timer_reason_name(brew_timer_status.reason))));
    put(brew_timer, MP_QSTR_shot_id, brew_timer_status.shot_id[0] == '\0' ?
        mp_const_none : mp_obj_new_str(brew_timer_status.shot_id,
            strlen(brew_timer_status.shot_id)));
    put(brew_timer, MP_QSTR_lifecycle_epoch,
        mp_obj_new_int_from_uint(brew_timer_status.lifecycle_epoch));
    put(brew_timer, MP_QSTR_connection_generation,
        mp_obj_new_int_from_uint(brew_timer_status.connection_generation));
    put(brew_timer, MP_QSTR_request_id,
        mp_obj_new_int_from_uint(brew_timer_status.request_id));
    put(brew_timer, MP_QSTR_last_transport_status,
        mp_obj_new_int(brew_timer_status.transport_status));
    put(brew_timer, MP_QSTR_physical_confirmation,
        mp_obj_new_str(brew_timer_physical, strlen(brew_timer_physical)));
    put(brew_timer, MP_QSTR_phase_at_us,
        brew_timer_status.phase_at_us == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(brew_timer_status.phase_at_us));
    put(brew_timer, MP_QSTR_phase_boundary_us,
        brew_timer_status.phase_boundary_us == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(brew_timer_status.phase_boundary_us));
    put(brew_timer, MP_QSTR_machine_end_us,
        brew_timer_status.machine_end_us == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(brew_timer_status.machine_end_us));
    put(brew_timer, MP_QSTR_submitted_us,
        brew_timer_status.submitted_us == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(brew_timer_status.submitted_us));
    put(brew_timer, MP_QSTR_last_completed_us,
        brew_timer_status.completed_us == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(brew_timer_status.completed_us));
    put(brew_timer, MP_QSTR_connection_ready_at_us,
        gatt_ready_at_us_copy == 0 ? mp_const_none :
        mp_obj_new_int_from_ull(gatt_ready_at_us_copy));
    put(brew_timer, MP_QSTR_event_queue_drops,
        mp_obj_new_int_from_uint(brew_timer_event_drops));
    put(result, MP_QSTR_brew_timer, brew_timer);
    mp_obj_t resources = mp_obj_new_dict(0);
    put(resources, MP_QSTR_internal_free_bytes,
        mp_obj_new_int_from_uint(internal_free));
    put(resources, MP_QSTR_internal_largest_free_block,
        mp_obj_new_int_from_uint(internal_largest));
    put(resources, MP_QSTR_psram_free_bytes, mp_obj_new_int_from_uint(psram_free));
    put(resources, MP_QSTR_psram_largest_free_block,
        mp_obj_new_int_from_uint(psram_largest));
    put(resources, MP_QSTR_start_internal_free_bytes,
        mp_obj_new_int_from_uint(start_internal_free_copy));
    put(resources, MP_QSTR_start_internal_largest_free_block,
        mp_obj_new_int_from_uint(start_internal_largest_copy));
    put(resources, MP_QSTR_start_psram_free_bytes,
        mp_obj_new_int_from_uint(start_psram_free_copy));
    put(resources, MP_QSTR_start_psram_largest_free_block,
        mp_obj_new_int_from_uint(start_psram_largest_copy));
    bool init_checked = nimble_memory_copy.attempted || nimble_memory_copy.complete;
    bool init_returned = nimble_memory_copy.attempted && nimble_memory_copy.complete;
    put(resources, MP_QSTR_nimble_init_attempted,
        mp_obj_new_bool(nimble_memory_copy.attempted));
    put(resources, MP_QSTR_nimble_init_complete,
        mp_obj_new_bool(nimble_memory_copy.complete));
    put(resources, MP_QSTR_nimble_init_result, nimble_memory_copy.complete ?
        mp_obj_new_int(nimble_memory_copy.result) : mp_const_none);
    put(resources, MP_QSTR_nimble_init_dma_free_before_bytes, init_checked ?
        mp_obj_new_int_from_uint(nimble_memory_copy.before_free) : mp_const_none);
    put(resources, MP_QSTR_nimble_init_dma_largest_before_bytes, init_checked ?
        mp_obj_new_int_from_uint(nimble_memory_copy.before_largest) : mp_const_none);
    put(resources, MP_QSTR_nimble_init_dma_free_after_bytes, init_returned ?
        mp_obj_new_int_from_uint(nimble_memory_copy.after_free) : mp_const_none);
    put(resources, MP_QSTR_nimble_init_dma_largest_after_bytes, init_returned ?
        mp_obj_new_int_from_uint(nimble_memory_copy.after_largest) : mp_const_none);
    put(resources, MP_QSTR_host_task_stack_bytes,
        mp_obj_new_int(NIMBLE_HS_STACK_SIZE));
#if defined(CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL) && \
    CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL
    put(resources, MP_QSTR_host_allocator_external, mp_const_true);
#else
    put(resources, MP_QSTR_host_allocator_external, mp_const_false);
#endif
    put(result, MP_QSTR_resources, resources);
    return result;
}

static mp_obj_t coffee_ble_status(void) {
    return status_object();
}
