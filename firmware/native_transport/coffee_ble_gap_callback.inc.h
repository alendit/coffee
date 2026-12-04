static int gap_event(struct ble_gap_event *event, void *argument) {
    if (event == NULL) return 0;
    callback_event_t copy = { 0 };
    copy.received_us = (uint64_t)esp_timer_get_time();
    switch (event->type) {
        case BLE_GAP_EVENT_DISC: {
            copy.kind = EVENT_ADVERTISEMENT;
            copy.address_type = event->disc.addr.type;
            memcpy(copy.address, event->disc.addr.val, sizeof(copy.address));
            copy.rssi = event->disc.rssi;
            copy.received_us = (uint64_t)esp_timer_get_time();
            portENTER_CRITICAL(&owner_mux);
            copy.scan_generation = scan_generation;
            portEXIT_CRITICAL(&owner_mux);
            size_t data_length = event->disc.length_data;
            if (data_length > sizeof(copy.data)) data_length = sizeof(copy.data);
            copy.data_length = (uint8_t)data_length;
            if (data_length != 0 && event->disc.data != NULL) {
                memcpy(copy.data, event->disc.data, data_length);
            }
            queue_callback_event(&copy, true);
            break;
        }
        case BLE_GAP_EVENT_DISC_COMPLETE:
            copy.kind = EVENT_SCAN_COMPLETE;
            copy.status = event->disc_complete.reason;
            portENTER_CRITICAL(&owner_mux);
            copy.scan_generation = scan_generation;
            portEXIT_CRITICAL(&owner_mux);
            queue_callback_event(&copy, false);
            break;
        case BLE_GAP_EVENT_CONNECT:
            copy.kind = EVENT_CONNECT;
            copy.status = event->connect.status;
            copy.conn_handle = event->connect.conn_handle;
            copy.connection_generation = (uint32_t)(uintptr_t)argument;
#ifdef COFFEE_BLE_ATT_RX_DIAG
            if (copy.status == 0) {
                portENTER_CRITICAL(&owner_mux);
                if (copy.conn_handle != BLE_HS_CONN_HANDLE_NONE &&
                    copy.connection_generation != 0 &&
                    copy.connection_generation == pending_connection_generation) {
                    (void)coffee_scale_att_trace_connected(&att_trace,
                        copy.conn_handle, copy.connection_generation,
                        copy.received_us);
                }
                portEXIT_CRITICAL(&owner_mux);
            }
            link_diag_record_connect(copy.conn_handle,
                copy.connection_generation, copy.status, copy.received_us);
#endif
            queue_callback_event(&copy, false);
            break;
        case BLE_GAP_EVENT_MTU: {
            uint32_t generation = (uint32_t)(uintptr_t)argument;
            copy.kind = EVENT_PEER_MTU_COMPLETE;
            copy.conn_handle = event->mtu.conn_handle;
            copy.connection_generation = generation;
            copy.channel_id = event->mtu.channel_id;
            copy.negotiated_mtu = event->mtu.value;
            portENTER_CRITICAL(&owner_mux);
            uint32_t current_generation = 0;
            if (generation != 0 &&
                pending_connection_generation == generation) {
                current_generation = pending_connection_generation;
            } else if (generation != 0 && live.connected &&
                       !disconnect_pending && !termination_pending &&
                       connection_handle == event->mtu.conn_handle &&
                       live.generation == generation) {
                current_generation = live.generation;
            }
            bool recorded = coffee_scale_gatt_mtu_evidence_record(
                &peer_mtu_evidence, event->mtu.conn_handle, generation,
                current_generation, event->mtu.channel_id,
                BLE_L2CAP_CID_ATT, 0, event->mtu.value, 23,
                copy.received_us);
            portEXIT_CRITICAL(&owner_mux);
            if (recorded) queue_callback_event(&copy, false);
            break;
        }
        case BLE_GAP_EVENT_DISCONNECT:
            copy.kind = EVENT_DISCONNECT;
            copy.status = event->disconnect.reason;
            copy.conn_handle = event->disconnect.conn.conn_handle;
            copy.connection_generation = (uint32_t)(uintptr_t)argument;
            copy.received_us = (uint64_t)esp_timer_get_time();
            portENTER_CRITICAL(&owner_mux);
#ifdef COFFEE_BLE_ATT_RX_DIAG
            (void)coffee_scale_att_trace_disconnected(&att_trace,
                copy.received_us, copy.conn_handle,
                copy.connection_generation, (uint16_t)copy.status);
#endif
            if (live.connected &&
                event->disconnect.conn.conn_handle == connection_handle &&
                copy.connection_generation == live.generation) {
                disconnect_pending = true;
                coffee_scale_live_invalidate(&live);
                coffee_scale_gatt_mtu_evidence_reset(&peer_mtu_evidence);
                if (connected_device_set) {
                    copy.address_type = connected_device.type;
                    memcpy(copy.address, connected_device.val,
                           sizeof(copy.address));
                }
            }
            portEXIT_CRITICAL(&owner_mux);
            queue_callback_event(&copy, false);
            break;
#ifdef COFFEE_BLE_ATT_RX_DIAG
        case BLE_GAP_EVENT_CONN_UPDATE_REQ:
            link_diag_record_update_request(
                COFFEE_SCALE_LINK_DIAG_CONN_UPDATE_REQUEST,
                event->conn_update_req.conn_handle,
                (uint32_t)(uintptr_t)argument, copy.received_us,
                event->conn_update_req.peer_params,
                event->conn_update_req.self_params);
            break;
        case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:
            link_diag_record_update_request(
                COFFEE_SCALE_LINK_DIAG_L2CAP_UPDATE_REQUEST,
                event->conn_update_req.conn_handle,
                (uint32_t)(uintptr_t)argument, copy.received_us,
                event->conn_update_req.peer_params,
                event->conn_update_req.self_params);
            break;
        case BLE_GAP_EVENT_CONN_UPDATE:
            link_diag_record_actual_event(COFFEE_SCALE_LINK_DIAG_CONN_UPDATE,
                event->conn_update.conn_handle,
                (uint32_t)(uintptr_t)argument,
                event->conn_update.status, copy.received_us);
            break;
        case BLE_GAP_EVENT_ENC_CHANGE:
            link_diag_record_actual_event(
                COFFEE_SCALE_LINK_DIAG_ENCRYPTION_CHANGE,
                event->enc_change.conn_handle,
                (uint32_t)(uintptr_t)argument,
                event->enc_change.status, copy.received_us);
            break;
        case BLE_GAP_EVENT_TERM_FAILURE:
            copy.kind = EVENT_DIAG_TERM_FAILURE;
            copy.status = event->term_failure.status;
            copy.conn_handle = event->term_failure.conn_handle;
            copy.connection_generation = (uint32_t)(uintptr_t)argument;
            queue_callback_event(&copy, false);
            break;
#endif
        case BLE_GAP_EVENT_NOTIFY_RX: {
            uint32_t generation = (uint32_t)(uintptr_t)argument;
            uint8_t address_type = 0;
            uint8_t address[6] = { 0 };
            size_t length = event->notify_rx.om == NULL ? 0 :
                OS_MBUF_PKTLEN(event->notify_rx.om);
            coffee_scale_gatt_t notification_route = { 0 };
            coffee_scale_gatt_notify_route_t route;
            bool accept = false;
            notify_reason_t reason = NOTIFY_REASON_NONE;
            portENTER_CRITICAL(&owner_mux);
            notify_callback_count++;
            last_notify_conn_handle = event->notify_rx.conn_handle;
            last_notify_attr_handle = event->notify_rx.attr_handle;
            last_notify_length = length > UINT16_MAX ? UINT16_MAX :
                (uint16_t)length;
            notification_route.phase =
                lifecycle.state == COFFEE_SCALE_READY && live.connected &&
                !disconnect_pending && generation == live.generation ?
                    COFFEE_SCALE_GATT_READY :
                                      COFFEE_SCALE_GATT_IDLE;
            notification_route.connection = connection_handle;
            notification_route.notify_value = notify_callback_handle;
            route = coffee_scale_gatt_notification_route(&notification_route,
                event->notify_rx.conn_handle, event->notify_rx.attr_handle,
                event->notify_rx.om != NULL);
            switch (route) {
                case COFFEE_SCALE_GATT_NOTIFY_ACCEPTED:
                    accept = true;
                    notify_route_match_count++;
                    break;
                case COFFEE_SCALE_GATT_NOTIFY_NOT_READY:
                    reason = NOTIFY_REASON_NOT_READY;
                    break;
                case COFFEE_SCALE_GATT_NOTIFY_WRONG_CONNECTION:
                    reason = NOTIFY_REASON_CONNECTION;
                    break;
                case COFFEE_SCALE_GATT_NOTIFY_WRONG_ATTRIBUTE:
                    reason = NOTIFY_REASON_ATTRIBUTE;
                    break;
                case COFFEE_SCALE_GATT_NOTIFY_NO_MBUF:
                    reason = NOTIFY_REASON_NULL_MBUF;
                    break;
            }
            last_notify_reason = reason;
            if (reason != NOTIFY_REASON_NONE) notify_route_reject_count++;
            if (connected_device_set) {
                address_type = connected_device.type;
                memcpy(address, connected_device.val, sizeof(address));
            }
            portEXIT_CRITICAL(&owner_mux);
            if (accept) {
                uint8_t bytes[COFFEE_SCALE_FRAME_BYTES] = { 0 };
                size_t copy_length = length;
                if (copy_length > sizeof(bytes)) copy_length = sizeof(bytes);
                if (copy_length == 0 || os_mbuf_copydata(event->notify_rx.om, 0,
                        copy_length, bytes) == 0) {
                    uint64_t received_us = (uint64_t)esp_timer_get_time();
                    bool pushed;
                    portENTER_CRITICAL(&pipeline_mux);
                    pushed = coffee_scale_handoff_push(&handoff, bytes, length,
                        received_us, generation, address_type, address);
                    portEXIT_CRITICAL(&pipeline_mux);
                    if (pushed) {
                        wake_manager();
                    } else {
                        portENTER_CRITICAL(&owner_mux);
                        notify_handoff_failure_count++;
                        last_notify_reason = NOTIFY_REASON_HANDOFF_FULL;
                        portEXIT_CRITICAL(&owner_mux);
                    }
                } else {
                    portENTER_CRITICAL(&owner_mux);
                    notify_copy_failure_count++;
                    last_notify_reason = NOTIFY_REASON_COPY_FAILURE;
                    portEXIT_CRITICAL(&owner_mux);
                }
            }
            break;
        }
        default:
            break;
    }
    return 0;
}
