static void mark_tare_unknown(int status) {
    bool changed = false;
    uint32_t request_id = 0;
    uint32_t generation = 0;
    uint32_t sequence = 0;
    uint8_t address_type = 0;
    uint8_t address[6] = { 0 };
    portENTER_CRITICAL(&owner_mux);
    if (coffee_scale_tare_disposition_unknown_on_disconnect(tare_state)) {
        tare_state = TARE_UNKNOWN;
        tare_transport_status = status;
        changed = true;
        request_id = tare_id;
        generation = tare_generation;
        sequence = tare_sequence_at_transport;
        address_type = tare_address_type;
        memcpy(address, tare_address, sizeof(address));
    }
    portEXIT_CRITICAL(&owner_mux);
    if (changed) submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN,
        (uint64_t)esp_timer_get_time(), generation, sequence, address_type,
        address, 1, request_id, status);
}

static bool callback_connection_is_current(const callback_event_t *event) {
    bool current;
    portENTER_CRITICAL(&owner_mux);
    current = live.connected && !disconnect_pending &&
        event->conn_handle == connection_handle &&
        event->connection_generation == live.generation;
    portEXIT_CRITICAL(&owner_mux);
    return current;
}

static bool peer_mtu_evidence_snapshot(uint16_t connection,
        uint32_t generation, coffee_scale_gatt_mtu_evidence_t *snapshot) {
    portENTER_CRITICAL(&owner_mux);
    bool matches = coffee_scale_gatt_mtu_evidence_matches(
        &peer_mtu_evidence, connection, generation, BLE_L2CAP_CID_ATT, 23);
    if (matches && snapshot != NULL) *snapshot = peer_mtu_evidence;
    portEXIT_CRITICAL(&owner_mux);
    return matches;
}

static void detach_link_event(const callback_event_t *event, uint8_t kind,
                              coffee_radio_turn_t *turn) {
    coffee_radio_link_t *link = &turn->link;
    link->kind = kind;
    link->received_us = event->received_us;
    link->generation = event->connection_generation;
    link->connection = event->conn_handle;
    link->status = event->status;
    link->mtu = event->negotiated_mtu;
    link->uuid = event->uuid16;
    link->start = event->start_handle;
    link->end = event->end_handle;
    link->definition = event->definition_handle;
    link->value = event->value_handle;
    link->source = event->source_value_handle;
    link->properties = event->properties;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    link->request_id = event->request_id;
#endif
    if (kind == COFFEE_RADIO_LINK_BEGIN || kind == COFFEE_RADIO_LINK_PEER) {
        turn->now_us = (uint64_t)esp_timer_get_time();
        coffee_scale_gatt_mtu_evidence_t evidence = { 0 };
        bool seen = peer_mtu_evidence_snapshot(event->conn_handle,
            event->connection_generation, &evidence);
        if (kind == COFFEE_RADIO_LINK_PEER &&
            (!seen || event->status != 0 || event->channel_id != BLE_L2CAP_CID_ATT ||
             evidence.mtu != event->negotiated_mtu)) {
            link->kind = 0;
            return;
        }
        link->mtu = seen ? evidence.mtu : 0;
        link->observed_us = evidence.observed_us;
    }
}

static void publish_link_handles(const coffee_radio_handles_t *handles) {
    portENTER_CRITICAL(&owner_mux);
    gatt_service_start_handle = handles->service_start;
    gatt_service_end_handle = handles->service_end;
    notify_callback_handle = handles->notify;
    command_value_handle = handles->command;
    gatt_notify_definition_handle = handles->notify_definition;
    gatt_notify_end_handle = handles->notify_end;
    gatt_cccd_handle = handles->cccd;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    if (handles->mtu) diagnostic_att_mtu = handles->mtu;
#endif
    portEXIT_CRITICAL(&owner_mux);
}

#ifdef COFFEE_BLE_ATT_RX_DIAG
static bool diagnostic_probe_event_matches(
        const callback_event_t *event,
        coffee_scale_diag_probe_kind_t expected_kind) {
    bool current;
    portENTER_CRITICAL(&owner_mux);
    current = lifecycle.state == COFFEE_SCALE_READY && live.connected &&
        !disconnect_pending && diagnostic_probe.kind == expected_kind &&
        diagnostic_probe.request_id == event->request_id &&
        event->connection_generation == live.generation &&
        coffee_scale_diag_probe_matches(&diagnostic_probe,
            event->request_id, event->conn_handle,
            event->connection_generation);
    portEXIT_CRITICAL(&owner_mux);
    return current;
}

static void process_diagnostic_mtu_event(const callback_event_t *event) {
    if (!diagnostic_probe_event_matches(event,
            COFFEE_SCALE_DIAG_PROBE_MTU)) return;
    portENTER_CRITICAL(&owner_mux);
    (void)coffee_scale_diag_probe_finish(&diagnostic_probe, event->request_id,
        event->conn_handle, event->connection_generation, event->status,
        event->probe_value);
    portEXIT_CRITICAL(&owner_mux);
}

static void publish_probe_result(const coffee_radio_turn_t *turn) {
    const coffee_radio_link_t *link = &turn->link;
    portENTER_CRITICAL(&owner_mux);
    if (link->kind == COFFEE_RADIO_PROBE_DESCRIPTOR && !turn->result) {
        diagnostic_command_cccd = turn->handles.command_cccd;
    } else {
        (void)coffee_scale_diag_probe_finish(&diagnostic_probe, link->request_id,
            link->connection, link->generation, turn->result,
            turn->handles.command_cccd);
    }
    portEXIT_CRITICAL(&owner_mux);
}
#endif

static void update_tare_from_snapshot(const coffee_scale_snapshot_t *snapshot,
                                      uint64_t now_us) {
    bool verified = false;
    bool unknown = false;
    uint32_t request_id = 0;
    uint32_t generation = snapshot->generation;
    uint32_t sequence = snapshot->sequence;
    uint8_t address_type = 0;
    uint8_t address[6] = { 0 };
    if (snapshot->valid) {
        portENTER_CRITICAL(&owner_mux);
        if (coffee_scale_tare_verify_candidate(tare_state,
                snapshot->generation, snapshot->sequence, snapshot->received_us,
                snapshot->decoded.weight_cg, tare_generation,
                tare_sequence_at_transport, tare_completed_us)) {
            tare_state = TARE_VERIFIED;
            verified = true;
            request_id = tare_id;
            generation = tare_generation;
            sequence = tare_sequence_at_transport;
            address_type = tare_address_type;
            memcpy(address, tare_address, sizeof(address));
        }
        portEXIT_CRITICAL(&owner_mux);
    }
    portENTER_CRITICAL(&owner_mux);
    if (tare_state == TARE_TRANSPORT_COMPLETE && tare_completed_us != 0 &&
        now_us - tare_completed_us >= COFFEE_BLE_TARE_VERIFY_MS * 1000ULL) {
        tare_state = TARE_UNKNOWN;
        tare_transport_status = BLE_HS_ETIMEOUT;
        unknown = true;
        request_id = tare_id;
        generation = tare_generation;
        sequence = tare_sequence_at_transport;
        address_type = tare_address_type;
        memcpy(address, tare_address, sizeof(address));
    }
    portEXIT_CRITICAL(&owner_mux);
    if (verified) submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED,
        snapshot->received_us, generation, sequence, address_type, address,
        1, request_id, 0);
    if (unknown) submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN,
        now_us, generation, sequence, address_type, address, 1, request_id,
        BLE_HS_ETIMEOUT);
}

static void publish_stream_ready(const coffee_radio_link_t *link) {
    if (lifecycle_transition(COFFEE_SCALE_READY,
                             COFFEE_SCALE_STAGE_SUBSCRIBE)) {
        uint32_t generation;
        uint32_t sequence;
        uint8_t address_type = 0;
        uint8_t address[6] = { 0 };
#ifdef COFFEE_BLE_ATT_RX_DIAG
        uint16_t cccd_for_readback = 0;
#endif
        portENTER_CRITICAL(&owner_mux);
        generation = live.generation;
        sequence = live.sample.sequence;
        if (connected_device_set) {
            address_type = connected_device.type;
            memcpy(address, connected_device.val, sizeof(address));
        }
        gatt_phase = GATT_READY;
        gatt_ready_at_us = link->received_us;
#ifdef COFFEE_BLE_ATT_RX_DIAG
        cccd_for_readback = gatt_cccd_handle;
#endif
        portEXIT_CRITICAL(&owner_mux);
        submit_scale_quality(COFFEE_SHOT_SCALE_REASON_STREAM_READY,
            (uint64_t)esp_timer_get_time(), generation, sequence,
            address_type, address, 1, 0, 0);
#ifdef COFFEE_BLE_ATT_RX_DIAG
        start_cccd_readback(link->connection, cccd_for_readback);
#endif
    }
}

static void process_write_event(const callback_event_t *event,
                                coffee_radio_turn_t *turn) {
    if (!callback_connection_is_current(event)) return;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    if (event->subkind == WRITE_DIAG_COMMAND_SUBSCRIBE) {
        if (diagnostic_probe_event_matches(event,
                COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS))
            detach_link_event(event, COFFEE_RADIO_PROBE_SUBSCRIBE, turn);
        return;
    }
#endif
    if (event->subkind == WRITE_SUBSCRIBE) {
        detach_link_event(event, COFFEE_RADIO_LINK_SUBSCRIBE, turn);
        return;
    }
    if (event->subkind == WRITE_BREW_TIMER) {
        portENTER_CRITICAL(&owner_mux);
        if (connected_device_set && event->conn_handle == connection_handle)
            (void)coffee_timer_receipt(&brew_timer_owner,
                event->connection_generation, connected_device.type,
                connected_device.val, COFFEE_BOOKOO_TIMER_COMMAND_NONE,
                event->status, event->received_us);
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    if (event->subkind == WRITE_TARE) {
        bool completed = false;
        bool unknown = false;
        uint32_t request_id = 0;
        uint32_t generation = 0;
        uint32_t sequence = 0;
        uint8_t address_type = 0;
        uint8_t address[6] = { 0 };
        portENTER_CRITICAL(&owner_mux);
        if (tare_state == TARE_SUBMITTED) {
            request_id = tare_id;
            generation = tare_generation;
            sequence = tare_sequence_at_transport;
            address_type = tare_address_type;
            memcpy(address, tare_address, sizeof(address));
            if (event->status == 0) {
                tare_state = TARE_TRANSPORT_COMPLETE;
                tare_completed_us = event->received_us;
                tare_transport_status = 0;
                tare_sequence_at_transport = live.sample.sequence;
                tare_generation = live.sample.generation;
                sequence = tare_sequence_at_transport;
                generation = tare_generation;
                completed = true;
            } else {
                tare_state = TARE_UNKNOWN;
                tare_transport_status = event->status;
                unknown = true;
            }
        }
        portEXIT_CRITICAL(&owner_mux);
        if (completed) submit_scale_quality(
            COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE,
            event->received_us, generation, sequence, address_type, address,
            1, request_id, 0);
        if (unknown) submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN,
            event->received_us, generation, sequence, address_type, address,
            1, request_id, event->status);
    }
}

static void process_scan_complete(const callback_event_t *event,
                                  coffee_radio_turn_t *turn) {
    portENTER_CRITICAL(&owner_mux);
    if (!scan_active || event->scan_generation != scan_generation) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    scan_active = false;
    bool manual = scan_is_manual;
    bool reconnect = lifecycle.state == COFFEE_SCALE_RECONNECTING;
    portEXIT_CRITICAL(&owner_mux);
    if (event->status != 0) {
        set_runtime_error(COFFEE_SCALE_STAGE_SCAN, event->status);
        if (reconnect) {
            uint64_t now_us = (uint64_t)esp_timer_get_time();
            portENTER_CRITICAL(&owner_mux);
            schedule_reconnect_retry_locked(now_us);
            portEXIT_CRITICAL(&owner_mux);
        } else {
            (void)lifecycle_transition(COFFEE_SCALE_SELECTABLE,
                                       COFFEE_SCALE_STAGE_SCAN);
        }
        return;
    }
    ble_addr_t exact_target;
    bool found = !manual && find_remembered_candidate(&exact_target);
    if (reconnect) {
        if (found) {
            portENTER_CRITICAL(&owner_mux);
            reconnect_deadline_valid = false;
            portEXIT_CRITICAL(&owner_mux);
            if (lifecycle_transition(COFFEE_SCALE_CONNECTING,
                                    COFFEE_SCALE_STAGE_CONNECT)) {
                request_connection(turn, &exact_target);
            }
            return;
        }
        uint64_t now_us = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        schedule_reconnect_retry_locked(now_us);
        last_runtime_error = event->status;
        last_runtime_stage = COFFEE_SCALE_STAGE_SCAN;
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    if (found) {
        if (lifecycle_transition(COFFEE_SCALE_CONNECTING,
                                 COFFEE_SCALE_STAGE_CONNECT)) {
            request_connection(turn, &exact_target);
        }
        return;
    }
    (void)lifecycle_transition(COFFEE_SCALE_SELECTABLE,
                               COFFEE_SCALE_STAGE_SCAN);
}

static void process_disconnect(const callback_event_t *event,
                               coffee_radio_turn_t *turn) {
    portENTER_CRITICAL(&owner_mux);
    bool current = (live.connected || disconnect_pending || termination_pending) &&
        event->conn_handle == connection_handle &&
        event->connection_generation == live.generation;
    bool manual_scan = pending_manual_scan;
    bool select_pending = pending_selection;
    ble_addr_t target = pending_device;
    if (current) {
#ifdef COFFEE_BLE_ATT_RX_DIAG
        coffee_scale_link_diag_record_disconnect(&link_diag,
            event->received_us, event->conn_handle,
            event->connection_generation, event->status);
        (void)coffee_scale_diag_probe_disconnect(&diagnostic_probe,
            event->conn_handle, event->connection_generation, event->status);
#endif
        coffee_bookoo_timer_connection_lost(&brew_timer_owner,
            event->connection_generation, event->status);
        coffee_scale_live_disconnect(&live);
        coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
        connected_device_set = false;
        memset(&connected_device, 0, sizeof(connected_device));
        disconnect_pending = false;
        termination_pending = false;
        reset_gatt_link_status_locked();
        pending_manual_scan = false;
        pending_selection = false;
    }
    portEXIT_CRITICAL(&owner_mux);
    if (!current) return;
    turn->link.kind = COFFEE_RADIO_LINK_DISCONNECT;
    submit_scale_quality(COFFEE_SHOT_SCALE_REASON_DISCONNECT,
        event->received_us, event->connection_generation,
        turn->sequence, event->address_type, event->address,
        1, 0, event->status);
    mark_tare_unknown(event->status);
    begin_reconnect_with_policy(event->status,
        !select_pending && !manual_scan);
    if (select_pending) {
        portENTER_CRITICAL(&owner_mux);
        reconnect_deadline_valid = false;
        portEXIT_CRITICAL(&owner_mux);
        if (lifecycle_transition(COFFEE_SCALE_CONNECTING,
                                 COFFEE_SCALE_STAGE_CONNECT)) {
            request_connection(turn, &target);
        }
    } else if (manual_scan) {
        portENTER_CRITICAL(&owner_mux);
        reconnect_deadline_valid = false;
        portEXIT_CRITICAL(&owner_mux);
        if (lifecycle_transition(COFFEE_SCALE_SCANNING,
                                 COFFEE_SCALE_STAGE_SCAN)) {
            begin_scan(true);
        }
    }
}

static void process_connection(const callback_event_t *event,
                               coffee_radio_turn_t *turn) {
    portENTER_CRITICAL(&owner_mux);
    bool current_attempt = coffee_scale_lifecycle_take_connection_attempt(
        &pending_connection_generation, event->connection_generation);
    if (current_attempt) {
        if (event->status != 0) {
            coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
            connecting_device_set = false;
            memset(&connecting_device, 0, sizeof(connecting_device));
        } else {
            coffee_scale_live_connect(&live, event->connection_generation);
            disconnect_pending = false;
            termination_pending = false;
            connection_handle = event->conn_handle;
            if (connecting_device_set) {
                connected_device = connecting_device;
                connected_device_set = true;
            }
            connecting_device_set = false;
            memset(&connecting_device, 0, sizeof(connecting_device));
            reset_gatt_link_status_locked();
            gatt_phase = GATT_MTU;
            reconnect_deadline_valid = false;
        }
    }
    portEXIT_CRITICAL(&owner_mux);
    if (!current_attempt) return;
    if (event->status != 0) {
        begin_reconnect(event->status);
        set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_EVENT, event->status);
        return;
    }
    if (!lifecycle_transition(COFFEE_SCALE_DISCOVERING,
                              COFFEE_SCALE_STAGE_MTU_EXCHANGE)) return;
    detach_link_event(event, COFFEE_RADIO_LINK_BEGIN, turn);
}

static void process_event(const callback_event_t *event,
                          coffee_radio_turn_t *turn) {
    expire_startup_at_deadline();
    portENTER_CRITICAL(&owner_mux);
    bool unavailable = lifecycle.state == COFFEE_SCALE_FAILED;
    portEXIT_CRITICAL(&owner_mux);
    if (unavailable) return;
    switch (event->kind) {
        case EVENT_SYNC: {
            uint64_t now_us = (uint64_t)esp_timer_get_time();
            portENTER_CRITICAL(&owner_mux);
            bool sync = coffee_scale_lifecycle_on_sync(&lifecycle);
            bool selected = remembered_device_set;
            if (sync) stage_started_us = now_us;
            portEXIT_CRITICAL(&owner_mux);
            if (!sync) {
                lifecycle_fail(COFFEE_SCALE_STAGE_HOST_SYNC, ESP_ERR_INVALID_STATE);
                return;
            }
            if (selected && !lifecycle_transition(COFFEE_SCALE_RECONNECTING,
                    COFFEE_SCALE_STAGE_SCAN)) {
                lifecycle_fail(COFFEE_SCALE_STAGE_SCAN, ESP_ERR_INVALID_STATE);
                return;
            }
            begin_scan(!selected);
            break;
        }
        case EVENT_HOST_RESET: {
            uint32_t generation;
            uint8_t address_type = 0;
            uint8_t address[6] = { 0 };
            portENTER_CRITICAL(&owner_mux);
            generation = live.generation;
#ifdef COFFEE_BLE_ATT_RX_DIAG
            (void)coffee_scale_diag_probe_disconnect(&diagnostic_probe,
                connection_handle, generation, event->status);
            diagnostic_att_mtu = 0;
#endif
            if (connected_device_set) {
                address_type = connected_device.type;
                memcpy(address, connected_device.val, sizeof(address));
            }
            portEXIT_CRITICAL(&owner_mux);
            submit_scale_quality(COFFEE_SHOT_SCALE_REASON_HOST_FAILURE,
                event->received_us != 0 ? event->received_us :
                    (uint64_t)esp_timer_get_time(), generation,
                turn->sequence, address_type, address, 1, 0,
                event->status);
            mark_tare_unknown(event->status);
            lifecycle_fail(COFFEE_SCALE_STAGE_HOST_SYNC, event->status);
            break;
        }
        case EVENT_ADVERTISEMENT:
            add_candidate(event);
            break;
        case EVENT_SCAN_COMPLETE:
            process_scan_complete(event, turn);
            break;
        case EVENT_CONNECT:
            process_connection(event, turn);
            break;
        case EVENT_DISCONNECT:
            process_disconnect(event, turn);
            break;
#ifdef COFFEE_BLE_ATT_RX_DIAG
        case EVENT_DIAG_TERM_FAILURE:
            portENTER_CRITICAL(&owner_mux);
            if (link_diag_current_locked(event->conn_handle,
                    event->connection_generation, false)) {
                coffee_scale_link_diag_record_termination_failure(&link_diag,
                    event->received_us, event->conn_handle,
                    event->connection_generation, event->status);
            }
            portEXIT_CRITICAL(&owner_mux);
            break;
#endif
        case EVENT_SETUP_MTU_COMPLETE:
            if (callback_connection_is_current(event))
                detach_link_event(event, COFFEE_RADIO_LINK_MTU, turn);
            break;
        case EVENT_PEER_MTU_COMPLETE:
            if (callback_connection_is_current(event))
                detach_link_event(event, COFFEE_RADIO_LINK_PEER, turn);
            break;
        case EVENT_SERVICE:
            if (callback_connection_is_current(event))
                detach_link_event(event, COFFEE_RADIO_LINK_SERVICE, turn);
            break;
        case EVENT_CHARACTERISTIC:
            if (callback_connection_is_current(event))
                detach_link_event(event, COFFEE_RADIO_LINK_CHARACTERISTIC, turn);
            break;
        case EVENT_DESCRIPTOR:
#ifdef COFFEE_BLE_ATT_RX_DIAG
            if (event->subkind == DESCRIPTOR_COMMAND_PROBE) {
                if (diagnostic_probe_event_matches(event,
                        COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS))
                    detach_link_event(event, COFFEE_RADIO_PROBE_DESCRIPTOR, turn);
                break;
            }
#endif
            if (callback_connection_is_current(event))
                detach_link_event(event, COFFEE_RADIO_LINK_DESCRIPTOR, turn);
            break;
        case EVENT_WRITE_COMPLETE:
            process_write_event(event, turn);
            break;
#ifdef COFFEE_BLE_ATT_RX_DIAG
        case EVENT_DIAG_MTU_COMPLETE:
            process_diagnostic_mtu_event(event);
            break;
#endif
        default:
            lifecycle_fail(COFFEE_SCALE_STAGE_HOST_SYNC, ESP_ERR_INVALID_ARG);
            break;
    }
}
