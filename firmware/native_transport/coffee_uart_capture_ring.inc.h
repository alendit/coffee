_Static_assert(NVS_NS_NAME_MAX_SIZE >= 16, "capture preference namespaces");
_Static_assert(ESP_ERR_NVS_NOT_FOUND == 0x1102 && ESP_ERR_INVALID_ARG == 0x102 &&
               ESP_ERR_NO_MEM == 0x101, "capture driver status codes");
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

int32_t coffee_capture_read_pref(const char *space, uint8_t *enabled) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open(space, NVS_READONLY, &handle);
    if (result == ESP_OK) {
        result = nvs_get_u8(handle, "enabled", enabled);
        nvs_close(handle);
    }
    return result;
}

int32_t coffee_capture_write_pref(const char *space, uint8_t enabled) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open(space, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "enabled", enabled);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    return result;
}
