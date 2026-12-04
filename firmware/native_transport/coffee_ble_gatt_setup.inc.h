static int gatt_exchange_mtu(void *context, uint16_t handle,
                             uint32_t connection_generation) {
    (void)context;
    return ble_gattc_exchange_mtu(handle, setup_mtu_callback,
        (void *)(uintptr_t)connection_generation);
}

static int gatt_discover_service(void *context, uint16_t handle,
                                 uint32_t connection_generation) {
    (void)context;
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    gatt_phase = GATT_SERVICE;
    lifecycle.stage = COFFEE_SCALE_STAGE_SERVICE_DISCOVERY;
    stage_started_us = now_us;
    portEXIT_CRITICAL(&owner_mux);
    return ble_gattc_disc_svc_by_uuid(handle,
        (const ble_uuid_t *)&BOOKOO_SERVICE_UUID.u,
        service_discovery_callback,
        (void *)(uintptr_t)connection_generation);
}

static int gatt_discover_characteristics(void *context, uint16_t handle,
                                         uint32_t connection_generation,
                                         uint16_t start, uint16_t end) {
    (void)context;
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&owner_mux);
    gatt_phase = GATT_ALL_CHARACTERISTICS;
    lifecycle.stage = COFFEE_SCALE_STAGE_CHARACTERISTIC_DISCOVERY;
    stage_started_us = now_us;
    portEXIT_CRITICAL(&owner_mux);
    return ble_gattc_disc_all_chrs(handle, start, end,
        characteristic_discovery_callback,
        (void *)(uintptr_t)connection_generation);
}

static int gatt_discover_descriptors(void *context, uint16_t handle,
                                    uint32_t connection_generation,
                                    uint16_t start, uint16_t end,
                                    uint32_t request_id) {
    (void)context;
    void *callback_argument = (void *)(uintptr_t)connection_generation;
    ble_gatt_dsc_fn *callback = descriptor_discovery_callback;
#ifdef COFFEE_BLE_ATT_RX_DIAG
    bool update_lifecycle = request_id == 0;
    if (request_id != 0) {
        callback = diagnostic_command_descriptor_callback;
        callback_argument = (void *)(uintptr_t)request_id;
    }
#else
    bool update_lifecycle = true;
    (void)request_id;
#endif
    if (update_lifecycle) {
        uint64_t now_us = (uint64_t)esp_timer_get_time();
        portENTER_CRITICAL(&owner_mux);
        gatt_phase = GATT_CCCD;
        lifecycle.stage = COFFEE_SCALE_STAGE_CCCD_DISCOVERY;
        stage_started_us = now_us;
        portEXIT_CRITICAL(&owner_mux);
    }
    return ble_gattc_disc_all_dscs(handle, start, end,
        callback, callback_argument);
}

static int gatt_write_cccd(void *context, uint16_t handle,
                           uint32_t connection_generation,
                           uint16_t descriptor, uint32_t request_id) {
    (void)context;
    const uint8_t enable_notifications[] = { 0x01, 0x00 };
#ifdef COFFEE_BLE_ATT_RX_DIAG
    if (request_id != 0) {
        return ble_gattc_write_flat(handle, descriptor,
            enable_notifications, sizeof(enable_notifications),
            diagnostic_command_write_callback,
            (void *)(uintptr_t)request_id);
    }
#else
    (void)request_id;
#endif
    if (!lifecycle_transition(COFFEE_SCALE_SUBSCRIBING,
                              COFFEE_SCALE_STAGE_SUBSCRIBE)) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&owner_mux);
    gatt_phase = GATT_SUBSCRIBE;
    portEXIT_CRITICAL(&owner_mux);
    return ble_gattc_write_flat(handle, descriptor,
        enable_notifications, sizeof(enable_notifications),
        write_complete_callback,
        (void *)(uintptr_t)connection_generation);
}
