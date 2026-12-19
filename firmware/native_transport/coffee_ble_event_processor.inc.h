static void detach_link_event(const callback_event_t *event, uint8_t kind,
                              coffee_radio_turn_t *turn) {
    coffee_radio_link_t *link = &turn->link;
    link->kind = kind;
    link->observed_us = 0;
    link->request_id = 0;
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
}

#ifdef COFFEE_BLE_ATT_RX_DIAG
static bool diagnostic_probe_event_matches(
        const callback_event_t *event,
        coffee_scale_diag_probe_kind_t expected_kind) {
    bool current;
    portENTER_CRITICAL(&owner_mux);
    current = coffee_scale_probe_matches_locked(expected_kind, event->request_id,
        event->conn_handle, event->connection_generation);
    portEXIT_CRITICAL(&owner_mux);
    return current;
}

static void process_diagnostic_mtu_event(const callback_event_t *event) {
    portENTER_CRITICAL(&owner_mux);
    if (coffee_scale_probe_matches_locked(COFFEE_SCALE_DIAG_PROBE_MTU,
            event->request_id, event->conn_handle, event->connection_generation)) {
        (void)coffee_scale_probe_finish_locked(event->request_id, event->conn_handle,
            event->connection_generation, event->status, event->probe_value);
    }
    portEXIT_CRITICAL(&owner_mux);
}

static void publish_probe_result(const coffee_radio_turn_t *turn) {
    const coffee_radio_link_t *link = &turn->link;
    portENTER_CRITICAL(&owner_mux);
    if (link->kind == COFFEE_RADIO_PROBE_DESCRIPTOR && !turn->result) {
        coffee_scale_probe_descriptor_locked(link->request_id, link->connection,
            link->generation, turn->handles.command_cccd);
    } else {
        (void)coffee_scale_probe_finish_locked(link->request_id,
            link->connection, link->generation, turn->result,
            turn->handles.command_cccd);
    }
    portEXIT_CRITICAL(&owner_mux);
}
#endif

static void detach_callback(const callback_event_t *event,
                            coffee_radio_turn_t *turn) {
    detach_link_event(event, 0, turn);
    coffee_radio_source_t *source = &turn->source;
    *source = (coffee_radio_source_t){
        .kind = event->kind, .subkind = event->subkind,
        .channel = event->channel_id,
    };
    if (event->kind == EVENT_PEER_MTU_COMPLETE)
        turn->now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    const coffee_scale_link_view_t radio = coffee_scale_link_locked();
    source->generation = radio.generation;
    source->connection = radio.handle;
    source->connected = radio.connected;
    source->disconnecting = radio.disconnecting;
    if (event->kind == EVENT_PEER_MTU_COMPLETE) {
        source->peer_mtu = coffee_scale_peer_mtu_locked(event->conn_handle,
            event->connection_generation, BLE_L2CAP_CID_ATT, &turn->link.observed_us);
    }
    portEXIT_CRITICAL(&owner_mux);
#ifdef COFFEE_BLE_ATT_RX_DIAG
    if ((event->kind == EVENT_DESCRIPTOR && event->subkind == DESCRIPTOR_COMMAND_PROBE) ||
        (event->kind == EVENT_WRITE_COMPLETE && event->subkind == WRITE_DIAG_COMMAND_SUBSCRIBE))
        source->probe = diagnostic_probe_event_matches(event,
            COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS);
#endif
}

static void start_discovery_action(uint8_t action, coffee_radio_turn_t *turn,
                                   const ble_addr_t *target) {
    if (action == SCALE_SCAN) begin_scan();
    if (action == SCALE_CONNECT) request_connection(turn, target);
}

static void process_disconnect(const callback_event_t *event,
                               coffee_radio_turn_t *turn) {
    portENTER_CRITICAL(&owner_mux);
    bool current = coffee_scale_disconnected_locked(event->conn_handle,
        event->connection_generation, event->status);
#ifdef COFFEE_BLE_ATT_RX_DIAG
    if (current) {
        coffee_scale_link_diag_record_disconnect(event->received_us, event->conn_handle,
            event->connection_generation, event->status);
    }
#endif
    portEXIT_CRITICAL(&owner_mux);
    if (!current) return;
    detach_link_event(event, COFFEE_RADIO_LINK_DISCONNECT, turn);
    turn->address_type = event->address_type;
    memcpy(turn->address, event->address, sizeof(turn->address));
}

static void process_event(const callback_event_t *event,
                          coffee_radio_turn_t *turn) {
    expire_startup_at_deadline();
    portENTER_CRITICAL(&owner_mux);
    bool unavailable = coffee_scale_lifecycle_state_locked() == COFFEE_SCALE_FAILED;
    portEXIT_CRITICAL(&owner_mux);
    if (unavailable) return;
    switch (event->kind) {
        case EVENT_SYNC:
            turn->link.kind = COFFEE_RADIO_LINK_SYNC;
            break;
        case EVENT_HOST_RESET:
            turn->link.kind = COFFEE_RADIO_LINK_HOST_RESET;
            turn->link.status = event->status;
            turn->link.received_us = event->received_us;
            break;
        case EVENT_ADVERTISEMENT:
            add_candidate(event);
            break;
        case EVENT_SCAN_COMPLETE:
            turn->link.kind = COFFEE_RADIO_LINK_SCAN_COMPLETE;
            turn->link.generation = event->scan_generation;
            turn->link.status = event->status;
            break;
        case EVENT_CONNECT:
            detach_link_event(event, COFFEE_RADIO_LINK_BEGIN, turn);
            break;
        case EVENT_DISCONNECT:
            process_disconnect(event, turn);
            break;
#ifdef COFFEE_BLE_ATT_RX_DIAG
        case EVENT_DIAG_TERM_FAILURE:
            portENTER_CRITICAL(&owner_mux);
            if (coffee_scale_link_diag_current_locked(event->conn_handle,
                    event->connection_generation, false)) {
                coffee_scale_link_diag_record_termination_failure(
                    event->received_us, event->conn_handle,
                    event->connection_generation, event->status);
            }
            portEXIT_CRITICAL(&owner_mux);
            break;
#endif
        case EVENT_SETUP_MTU_COMPLETE:
        case EVENT_PEER_MTU_COMPLETE:
        case EVENT_SERVICE:
        case EVENT_CHARACTERISTIC:
        case EVENT_DESCRIPTOR:
        case EVENT_WRITE_COMPLETE:
            detach_callback(event, turn);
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
