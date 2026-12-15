static void flow_debug_capture_settings_load(void) {
    if (flow_debug_capture_settings_loaded) return;
    nvs_handle_t handle;
    uint8_t enabled = 0;
    esp_err_t result = nvs_open(flow_debug_capture_namespace, NVS_READONLY,
                                &handle);
    if (result == ESP_OK) {
        result = nvs_get_u8(handle, "enabled", &enabled);
        nvs_close(handle);
    }
    if (result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
    if (result == ESP_OK && enabled > 1) result = ESP_ERR_INVALID_ARG;
    const bool requested = result == ESP_OK && enabled == 1;
    if (result == ESP_OK &&
        !coffee_data_plane_flow_debug_capture_configure(requested))
        result = ESP_ERR_NO_MEM;
    flow_debug_capture_enabled = requested && result == ESP_OK;
    flow_debug_capture_settings_error = result;
    flow_debug_capture_settings_loaded = true;
}

// Only raw diagnostic log admission is optional. Telemetry uses every record.
static bool uart_capture_enabled;
static bool uart_capture_settings_loaded;
static esp_err_t uart_capture_settings_error;

static void uart_capture_settings_load(void) {
    if (uart_capture_settings_loaded) return;
    nvs_handle_t handle;
    uint8_t enabled = 0;
    esp_err_t result = nvs_open("coffee_capture", NVS_READONLY, &handle);
    if (result == ESP_OK) {
        result = nvs_get_u8(handle, "enabled", &enabled);
        nvs_close(handle);
    }
    if (result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
    if (result == ESP_OK && enabled > 1) result = ESP_ERR_INVALID_ARG;
    capture_lock();
    uart_capture_enabled = result == ESP_OK && enabled == 1;
    capture_unlock();
    uart_capture_settings_error = result;
    uart_capture_settings_loaded = true;
}

static void publish_capture(coffee_capture_record_t *record) {
    capture_lock();
    coffee_uart.capture_sequence++;
    record->sequence = coffee_uart.capture_sequence;
    coffee_capture_ring_t *storage_records = coffee_uart.storage_records;
    if (uart_capture_enabled && storage_records != NULL &&
        coffee_capture_ring_push(storage_records, record) &&
        storage_records->count > coffee_uart.storage_queue_high_water) {
        coffee_uart.storage_queue_high_water = storage_records->count;
    }
    capture_unlock();
    coffee_data_plane_capture(record);
}

static void record_capture(
    unsigned direction, coffee_capture_origin_t origin, const uint8_t *bytes,
    size_t length, size_t tx_enqueued, uint64_t rx_read_us,
    uint64_t tx_enqueued_us, uint64_t tx_lock_wait_us,
    bool tx_lock_wait_measured, bool tx_enqueue_measured,
    coffee_capture_flags_t flags) {
    coffee_capture_record_t record = {0};
    if (length > sizeof(record.bytes) || tx_enqueued > length) return;
    record.direction = (uint8_t)direction;
    record.origin = (uint8_t)origin;
    record.flags = (uint8_t)flags;
    record.length = (uint16_t)length;
    record.tx_fifo_enqueued = (uint16_t)tx_enqueued;
    record.rx_read_us = rx_read_us;
    record.tx_fifo_enqueued_us = tx_enqueued_us;
    record.tx_lock_wait_us = tx_lock_wait_us;
    if (rx_read_us != 0) record.timing_flags |= COFFEE_TIMING_RX;
    if (tx_lock_wait_measured) {
        record.timing_flags |= COFFEE_TIMING_TX_LOCK_WAIT;
    }
    if (tx_enqueue_measured) {
        record.timing_flags |= COFFEE_TIMING_TX_ENQUEUE;
    }
    memcpy(record.bytes, bytes, length);

    publish_capture(&record);
}

static void record_control_capture(
    const coffee_control_event_t *event, size_t tx_enqueued,
    uint64_t tx_enqueued_us, coffee_capture_flags_t flags) {
    coffee_capture_record_t record = {0};
    if (tx_enqueued > event->output_length) return;
    record.flags = (uint8_t)flags;
    record.tx_fifo_enqueued = (uint16_t)tx_enqueued;
    record.tx_fifo_enqueued_us = tx_enqueued_us;
    if (coffee_capture_from_control(&record, event)) publish_capture(&record);
}

bool coffee_uart_storage_pop(coffee_capture_record_t *record) {
    if (record == NULL) {
        return false;
    }
    capture_lock();
    coffee_capture_ring_t *storage_records = coffee_uart.storage_records;
    bool found = storage_records != NULL &&
        coffee_capture_ring_pop(storage_records, record);
    capture_unlock();
    return found;
}

void coffee_uart_storage_queue_snapshot(uint32_t *depth, uint32_t *high_water,
                                        uint32_t *dropped) {
    capture_lock();
    coffee_capture_ring_t *storage_records = coffee_uart.storage_records;
    if (depth != NULL) *depth = storage_records == NULL ? 0 :
        storage_records->count;
    if (high_water != NULL) *high_water = coffee_uart.storage_queue_high_water;
    if (dropped != NULL) *dropped = storage_records == NULL ? 0 :
        storage_records->dropped;
    capture_unlock();
}
