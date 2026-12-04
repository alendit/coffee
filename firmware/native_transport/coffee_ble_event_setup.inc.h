static void reset_gatt_link_status_locked(void) {
    notify_callback_handle = 0;
    command_value_handle = 0;
    gatt_phase = GATT_NONE;
    gatt_service_start_handle = 0;
    gatt_service_end_handle = 0;
    gatt_notify_definition_handle = 0;
    gatt_notify_end_handle = 0;
    gatt_cccd_handle = 0;
    gatt_ready_at_us = 0;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    cccd_readback_status = COFFEE_BLE_DIAG_NOT_STARTED;
    cccd_readback_copy_status = 0;
    cccd_readback_length = 0;
    cccd_readback_conn_handle = 0;
    cccd_readback_attr_handle = 0;
    cccd_readback_expected_handle = 0;
    cccd_readback_generation = 0;
    memset(cccd_readback_value, 0, sizeof(cccd_readback_value));
    cccd_readback_started = false;
    cccd_readback_result_seen = false;
    diagnostic_att_mtu = 0;
    diagnostic_command_cccd = 0;
#endif
}

#ifdef COFFEE_BLE_ATT_RX_DIAG
/* Called by the opt-in NimBLE source patches on the host task.  Counters stay
 * cumulative for this boot so a disconnect cannot erase receive evidence. */
void coffee_ble_diag_att_dispatch(uint16_t conn_handle, uint8_t opcode) {
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_att_rx_diag_dispatch(&att_rx_diag, conn_handle, opcode);
    portEXIT_CRITICAL(&owner_mux);
}

void coffee_ble_diag_att_notify_pullup_failed(uint16_t conn_handle,
                                               int result) {
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_att_rx_diag_notify_pullup_failure(&att_rx_diag,
                                                   conn_handle, result);
    portEXIT_CRITICAL(&owner_mux);
}

/* Called after the notify request base has been pulled up and before security
 * and GAP filtering. */
void coffee_ble_diag_att_notify_rx(uint16_t conn_handle,
                                   uint16_t attr_handle) {
    portENTER_CRITICAL(&owner_mux);
    if (conn_handle == connection_handle) {
        if (att_notify_ingress_count != UINT32_MAX) {
            att_notify_ingress_count++;
        }
        att_notify_ingress_conn_handle = conn_handle;
        att_notify_ingress_attr_handle = attr_handle;
    }
    portEXIT_CRITICAL(&owner_mux);
}

static int coffee_ble_diag_copy_mbuf(void *context, size_t length,
                                     uint8_t *destination) {
    const struct os_mbuf *mbuf = context;
    return os_mbuf_copydata(mbuf, 0, (int)length, destination);
}

static uint32_t coffee_ble_diag_trace_generation_locked(uint16_t conn_handle) {
    return att_trace.connection_handle == conn_handle ?
        att_trace.connection_generation : 0;
}

void coffee_ble_diag_att_trace_connection_birth(uint16_t conn_handle,
                                                uint32_t generation) {
    uint64_t inserted_at_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    if (conn_handle != BLE_HS_CONN_HANDLE_NONE && generation != 0 &&
        generation == pending_connection_generation) {
        (void)coffee_scale_att_trace_bind_birth(&att_trace, conn_handle,
                                                generation, inserted_at_us);
    }
    portEXIT_CRITICAL(&owner_mux);
}

uint64_t coffee_ble_diag_att_trace_rx(uint16_t conn_handle, uint16_t cid,
                                      const struct os_mbuf *mbuf) {
    if (mbuf == NULL) return 0;
    uint64_t time_us = (uint64_t)esp_timer_get_time();
    size_t length = (size_t)OS_MBUF_PKTLEN(mbuf);
    uint8_t *destination = NULL;
    uint16_t copy_length = 0;
    portENTER_CRITICAL(&owner_mux);
    uint32_t generation = coffee_ble_diag_trace_generation_locked(conn_handle);
    uint64_t cookie = coffee_scale_att_trace_reserve_packet(
        &att_trace, time_us, COFFEE_SCALE_ATT_TRACE_RX, conn_handle,
        generation, cid, length, &destination, &copy_length);
    portEXIT_CRITICAL(&owner_mux);
    if (copy_length != 0) {
        bool copied = coffee_ble_diag_copy_mbuf((void *)mbuf, copy_length,
                                                destination) == 0;
        portENTER_CRITICAL(&owner_mux);
        (void)coffee_scale_att_trace_complete_copy(&att_trace, cookie, copied);
        portEXIT_CRITICAL(&owner_mux);
    }
    return cookie;
}

uint64_t coffee_ble_diag_att_trace_rx_fault(uint16_t conn_handle,
                                            uint16_t cid, int result) {
    uint64_t time_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    uint32_t generation = coffee_ble_diag_trace_generation_locked(conn_handle);
    uint64_t cookie = coffee_scale_att_trace_receive_fault(
        &att_trace, time_us, conn_handle, generation, cid, result);
    portEXIT_CRITICAL(&owner_mux);
    return cookie;
}

uint64_t coffee_ble_diag_att_trace_tx(uint16_t conn_handle, uint16_t cid,
                                      const struct os_mbuf *mbuf) {
    if (mbuf == NULL) return 0;
    uint64_t time_us = (uint64_t)esp_timer_get_time();
    size_t length = (size_t)OS_MBUF_PKTLEN(mbuf);
    uint8_t *destination = NULL;
    uint16_t copy_length = 0;
    portENTER_CRITICAL(&owner_mux);
    uint32_t generation = coffee_ble_diag_trace_generation_locked(conn_handle);
    uint64_t cookie = coffee_scale_att_trace_reserve_packet(
        &att_trace, time_us, COFFEE_SCALE_ATT_TRACE_TX, conn_handle,
        generation, cid, length, &destination, &copy_length);
    portEXIT_CRITICAL(&owner_mux);
    if (copy_length != 0) {
        bool copied = coffee_ble_diag_copy_mbuf((void *)mbuf, copy_length,
                                                destination) == 0;
        portENTER_CRITICAL(&owner_mux);
        (void)coffee_scale_att_trace_complete_copy(&att_trace, cookie, copied);
        portEXIT_CRITICAL(&owner_mux);
    }
    return cookie;
}

void coffee_ble_diag_att_trace_complete(uint64_t cookie, int result) {
    if (cookie == 0) return;
    portENTER_CRITICAL(&owner_mux);
    (void)coffee_scale_att_trace_finish_packet(&att_trace, cookie, result);
    portEXIT_CRITICAL(&owner_mux);
}

int coffee_ble_diag_gattc_terminate(uint16_t conn_handle, uint16_t cid,
                                    uint8_t opcode, int timeout_status,
                                    uint8_t requested_reason) {
    uint64_t time_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    uint32_t generation = coffee_ble_diag_trace_generation_locked(conn_handle);
    portEXIT_CRITICAL(&owner_mux);

    int terminate_result = ble_gap_terminate(conn_handle, requested_reason);
    if (generation != 0) {
        portENTER_CRITICAL(&owner_mux);
        (void)coffee_scale_att_trace_record_gattc_timeout(
            &att_trace, time_us, conn_handle, cid, opcode, generation,
            timeout_status, requested_reason, terminate_result);
        portEXIT_CRITICAL(&owner_mux);
    }
    return terminate_result;
}
#endif

static void hold_unavailable_until_reboot(void) {
    for (;;) (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

static void ensure_initialized(void) {
    portENTER_CRITICAL(&owner_mux);
    if (!initialized) {
        coffee_scale_lifecycle_init(&lifecycle);
        coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
        coffee_scale_handoff_init(&handoff);
        coffee_scale_processor_init(&processor);
        coffee_scale_live_init(&live);
        coffee_bookoo_timer_event_queue_init(&brew_timer_events);
#ifdef COFFEE_BLE_ATT_RX_DIAG
        coffee_scale_att_trace_init(&att_trace);
        coffee_scale_link_diag_init(&link_diag);
        coffee_scale_diag_probe_init(&diagnostic_probe);
        diagnostic_att_mtu = 0;
#endif
        initialized = true;
    }
    portEXIT_CRITICAL(&owner_mux);
}

static void wake_manager(void) {
    TaskHandle_t task;
    portENTER_CRITICAL(&owner_mux);
    task = manager_task_handle;
    portEXIT_CRITICAL(&owner_mux);
    if (task != NULL) xTaskNotifyGive(task);
}
