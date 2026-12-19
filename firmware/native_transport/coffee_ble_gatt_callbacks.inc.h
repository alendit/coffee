static int setup_mtu_callback(uint16_t connection,
        const struct ble_gatt_error *error, uint16_t mtu, void *argument) {
    callback_event_t event = {
        .kind = EVENT_SETUP_MTU_COMPLETE,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = connection,
        .connection_generation = (uint32_t)(uintptr_t)argument,
        .negotiated_mtu = mtu,
        .received_us = (uint64_t)esp_timer_get_time(),
    };
    queue_callback_event(&event, false);
    return 0;
}

static int service_discovery_callback(uint16_t handle,
        const struct ble_gatt_error *error, const struct ble_gatt_svc *service,
        void *argument) {
    callback_event_t event = { .kind = EVENT_SERVICE,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = handle,
        .connection_generation = (uint32_t)(uintptr_t)argument };
    if (service != NULL) {
        event.start_handle = service->start_handle;
        event.end_handle = service->end_handle;
        event.uuid16 = uuid16_value(&service->uuid);
    }
    queue_callback_event(&event, false);
    return 0;
}

static int characteristic_discovery_callback(uint16_t handle,
        const struct ble_gatt_error *error, const struct ble_gatt_chr *characteristic,
        void *argument) {
    callback_event_t event = { .kind = EVENT_CHARACTERISTIC,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = handle,
        .connection_generation = (uint32_t)(uintptr_t)argument };
    if (characteristic != NULL) {
        event.definition_handle = characteristic->def_handle;
        event.value_handle = characteristic->val_handle;
        event.uuid16 = uuid16_value(&characteristic->uuid);
        event.properties = characteristic->properties;
    }
    queue_callback_event(&event, false);
    return 0;
}

static int queue_descriptor_discovery_event(uint16_t handle,
        const struct ble_gatt_error *error, uint16_t characteristic_handle,
        const struct ble_gatt_dsc *descriptor, uint32_t generation,
        uint32_t request_id, bool command_probe) {
    callback_event_t event = { .kind = EVENT_DESCRIPTOR,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = handle,
        .connection_generation = generation,
        .source_value_handle = characteristic_handle };
#ifdef COFFEE_BLE_ATT_RX_DIAG
    event.request_id = request_id;
    if (command_probe) event.subkind = DESCRIPTOR_COMMAND_PROBE;
#else
    (void)request_id;
    (void)command_probe;
#endif
    if (descriptor != NULL) {
        event.value_handle = descriptor->handle;
        event.uuid16 = uuid16_value(&descriptor->uuid);
    }
    queue_callback_event(&event, false);
    return 0;
}

#ifdef COFFEE_BLE_ATT_RX_DIAG
static uint32_t diagnostic_callback_connection_generation(
        uint16_t connection, uint32_t request_id) {
    uint32_t generation = 0;
    portENTER_CRITICAL(&owner_mux);
    generation = coffee_scale_probe_generation_locked(request_id, connection);
    portEXIT_CRITICAL(&owner_mux);
    return generation;
}
#endif

static int descriptor_discovery_callback(uint16_t handle,
        const struct ble_gatt_error *error, uint16_t characteristic_handle,
        const struct ble_gatt_dsc *descriptor, void *argument) {
    return queue_descriptor_discovery_event(handle, error,
        characteristic_handle, descriptor,
        (uint32_t)(uintptr_t)argument, 0, false);
}

#ifdef COFFEE_BLE_ATT_RX_DIAG
static int diagnostic_command_descriptor_callback(uint16_t handle,
        const struct ble_gatt_error *error, uint16_t characteristic_handle,
        const struct ble_gatt_dsc *descriptor, void *argument) {
    uint32_t request_id = (uint32_t)(uintptr_t)argument;
    return queue_descriptor_discovery_event(handle, error,
        characteristic_handle, descriptor,
        diagnostic_callback_connection_generation(handle, request_id),
        request_id, true);
}
#endif

static int queue_write_complete_event(uint16_t handle,
        const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
        uint32_t generation, write_kind_t kind) {
    (void)attribute;
    callback_event_t event = { .kind = EVENT_WRITE_COMPLETE,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = handle,
        .connection_generation = generation,
        .received_us = (uint64_t)esp_timer_get_time(),
        .subkind = (uint8_t)kind };
    queue_callback_event(&event, false);
    return 0;
}

static int write_complete_callback(uint16_t handle,
        const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
        void *argument) {
    return queue_write_complete_event(handle, error, attribute,
        (uint32_t)(uintptr_t)argument, WRITE_SUBSCRIBE);
}

static int tare_write_complete_callback(uint16_t handle,
        const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
        void *argument) {
    return queue_write_complete_event(handle, error, attribute,
        (uint32_t)(uintptr_t)argument, WRITE_TARE);
}

static int brew_timer_write_complete_callback(uint16_t handle,
        const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
        void *argument) {
    return queue_write_complete_event(handle, error, attribute,
        (uint32_t)(uintptr_t)argument, WRITE_BREW_TIMER);
}

#ifdef COFFEE_BLE_ATT_RX_DIAG
static int diagnostic_mtu_callback(uint16_t connection,
        const struct ble_gatt_error *error, uint16_t mtu, void *argument) {
    uint32_t request_id = (uint32_t)(uintptr_t)argument;
    callback_event_t event = {
        .kind = EVENT_DIAG_MTU_COMPLETE,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = connection,
        .connection_generation =
            diagnostic_callback_connection_generation(connection, request_id),
        .request_id = request_id,
        .probe_value = mtu,
        .received_us = (uint64_t)esp_timer_get_time(),
    };
    queue_callback_event(&event, false);
    return 0;
}

static int diagnostic_command_write_callback(uint16_t connection,
        const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
        void *argument) {
    (void)attribute;
    uint32_t request_id = (uint32_t)(uintptr_t)argument;
    callback_event_t event = {
        .kind = EVENT_WRITE_COMPLETE,
        .subkind = WRITE_DIAG_COMMAND_SUBSCRIBE,
        .status = error == NULL ? -1 : error->status,
        .conn_handle = connection,
        .connection_generation =
            diagnostic_callback_connection_generation(connection, request_id),
        .request_id = request_id,
        .received_us = (uint64_t)esp_timer_get_time(),
    };
    queue_callback_event(&event, false);
    return 0;
}

static int cccd_readback_callback(uint16_t connection,
        const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
        void *argument) {
    uint32_t generation = (uint32_t)(uintptr_t)argument;
    if (error == NULL) return 0;

    coffee_scale_readback_t result = { .status = error->status, .connection = connection };
    if (attribute != NULL) {
        result.attribute = attribute->handle;
        size_t length = attribute->om == NULL ? 0 : OS_MBUF_PKTLEN(attribute->om);
        result.length = length > UINT16_MAX ? UINT16_MAX : (uint16_t)length;
        if (length > sizeof(result.value)) length = sizeof(result.value);
        if (length) result.copy_status = os_mbuf_copydata(attribute->om, 0, length, result.value);
    }
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_readback_result_locked(generation, &result, attribute != NULL, false);
    portEXIT_CRITICAL(&owner_mux);
    return 0;
}

static void start_cccd_readback(uint16_t connection, uint16_t descriptor) {
    portENTER_CRITICAL(&owner_mux);
    uint32_t generation = coffee_scale_readback_begin_locked(connection, descriptor);
    portEXIT_CRITICAL(&owner_mux);
    if (!generation) return;

    int status = ble_gattc_read(connection, descriptor,
        cccd_readback_callback, (void *)(uintptr_t)generation);
    if (status != 0) {
        const coffee_scale_readback_t result = { .status = status, .connection = connection };
        portENTER_CRITICAL(&owner_mux);
        coffee_scale_readback_result_locked(generation, &result, false, true);
        portEXIT_CRITICAL(&owner_mux);
    }
}
#endif

// Wi-Fi can synchronously log a failed coexistence request on this task
// even though it runs the successful request on its own worker. Do not
// install a process-wide log hook or silence a concurrent Wi-Fi task.
static TaskHandle_t radio_starting;

bool IRAM_ATTR coffee_radio_starting_here(void) {
    TaskHandle_t task = __atomic_load_n(&radio_starting, __ATOMIC_ACQUIRE);
    return task && !xPortInIsrContext() && task == xTaskGetCurrentTaskHandle();
}

static int start_nimble(void) {
    // The S3 controller's ROM asserts after an internal DMA allocation fails,
    // before nimble_port_init can return an error. The measured startup uses
    // about 31 KiB; require 40 KiB and a 16 KiB block before entering that path.
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    nimble_init_memory_t measured = {
        .before_free = heap_caps_get_free_size(caps),
        .before_largest = heap_caps_get_largest_free_block(caps),
    };
    if (measured.before_free < 40U * 1024U ||
        measured.before_largest < 16U * 1024U) {
        measured.result = ESP_ERR_NO_MEM;
        measured.complete = true;
        portENTER_CRITICAL(&owner_mux);
        nimble_init_memory = measured;
        portEXIT_CRITICAL(&owner_mux);
        return ESP_ERR_NO_MEM;
    }
    measured.attempted = true;
    portENTER_CRITICAL(&owner_mux);
    nimble_init_memory = measured;
    portEXIT_CRITICAL(&owner_mux);
    __atomic_store_n(&radio_starting, xTaskGetCurrentTaskHandle(), __ATOMIC_RELEASE);
    measured.result = (int)nimble_port_init();
    __atomic_store_n(&radio_starting, NULL, __ATOMIC_RELEASE);
    measured.after_free = heap_caps_get_free_size(caps);
    measured.after_largest = heap_caps_get_largest_free_block(caps);
    measured.complete = true;
    portENTER_CRITICAL(&owner_mux);
    nimble_init_memory = measured;
    portEXIT_CRITICAL(&owner_mux);
    return measured.result;
}

static void nimble_host_task(void *argument) {
    (void)argument;
    nimble_port_run();
    callback_event_t event = { .kind = EVENT_HOST_RESET, .status = ESP_FAIL };
    queue_callback_event(&event, false);
    hold_unavailable_until_reboot();
    return;
}

static int start_nimble_host_task(void) {
    BaseType_t result = xTaskCreatePinnedToCoreWithCaps(
        nimble_host_task, "nimble_host", NIMBLE_HS_STACK_SIZE, NULL,
        COFFEE_BLE_HOST_PRIORITY, &host_task_handle, NIMBLE_CORE,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return result == pdPASS ? 0 : ESP_ERR_NO_MEM;
}
