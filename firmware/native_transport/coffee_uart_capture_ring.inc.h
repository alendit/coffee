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

_Static_assert(ESP_ERR_NVS_NOT_FOUND == 0x1102 && ESP_ERR_INVALID_ARG == 0x102 &&
               ESP_ERR_NO_MEM == 0x101, "history driver status codes");
_Static_assert(COFFEE_TIMING_RX == 1 && COFFEE_TIMING_TX_LOCK_WAIT == 8 &&
               COFFEE_TIMING_TX_ENQUEUE == 16, "capture timing flags");

void coffee_history_lock(bool enter) {
    if (enter) capture_lock();
    else capture_unlock();
}

void *coffee_history_allocate(size_t size) {
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void coffee_history_free(void *block) {
    heap_caps_free(block);
}

int32_t coffee_history_read(uint8_t *enabled) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open("coffee_capture", NVS_READONLY, &handle);
    if (result == ESP_OK) {
        result = nvs_get_u8(handle, "enabled", enabled);
        nvs_close(handle);
    }
    return result;
}

int32_t coffee_history_write(uint8_t enabled) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open("coffee_capture", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "enabled", enabled);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    return result;
}
