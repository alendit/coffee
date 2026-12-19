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

static void detach_callback(const callback_event_t *event,
                            coffee_radio_turn_t *turn) {
    detach_link_event(event, 0, turn);
    coffee_radio_source_t *source = &turn->source;
    *source = (coffee_radio_source_t){
        .kind = event->kind, .subkind = event->subkind,
        .channel = event->channel_id,
    };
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
        case EVENT_ADVERTISEMENT: {
            _Static_assert(sizeof(turn->advertisement) == sizeof(event->data), "BLE report size");
            turn->link.kind = COFFEE_RADIO_LINK_ADVERTISEMENT;
            turn->link.generation = event->scan_generation;
            turn->address_type = event->address_type;
            memcpy(turn->address, event->address, sizeof(turn->address));
            turn->rssi = event->rssi;
            turn->length = event->data_length;
            memcpy(turn->advertisement, event->data, sizeof(turn->advertisement));
            break;
        }
        case EVENT_SCAN_COMPLETE:
            turn->link.kind = COFFEE_RADIO_LINK_SCAN_COMPLETE;
            turn->link.generation = event->scan_generation;
            turn->link.status = event->status;
            break;
        case EVENT_CONNECT:
            detach_link_event(event, COFFEE_RADIO_LINK_BEGIN, turn);
            break;
        case EVENT_DISCONNECT:
            detach_link_event(event, COFFEE_RADIO_LINK_DISCONNECT, turn);
            turn->address_type = event->address_type;
            memcpy(turn->address, event->address, sizeof(turn->address));
            break;
#ifdef COFFEE_BLE_ATT_RX_DIAG
        case EVENT_DIAG_TERM_FAILURE:
            detach_link_event(event, COFFEE_RADIO_LINK_TERM_FAILURE, turn);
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
            detach_link_event(event, COFFEE_RADIO_PROBE_MTU_COMPLETE, turn);
            turn->link.value = event->probe_value;
            break;
#endif
        default:
            lifecycle_fail(COFFEE_SCALE_STAGE_HOST_SYNC, ESP_ERR_INVALID_ARG);
            break;
    }
}
