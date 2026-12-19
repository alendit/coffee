// Map vendor-specific errors and open modes at the SDK boundary.
// Namespace selection, record layout and commit policy belong to Rust.
#include <stdbool.h>
#include <stdint.h>
#ifndef COFFEE_NVS_HOST
#include "esp_err.h"
#include "nvs.h"
#endif

int32_t coffee_kv_open(const char *name, bool write, nvs_handle_t *handle) {
    esp_err_t error = nvs_open(name, write ? NVS_READWRITE : NVS_READONLY, handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return 1;
    return error == ESP_OK ? 0 : -1;
}

int32_t coffee_kv_blob(nvs_handle_t handle, const char *key, void *out, size_t *length) {
    esp_err_t error = nvs_get_blob(handle, key, out, length);
    if (error == ESP_ERR_NVS_NOT_FOUND) return 1;
    if (error == ESP_ERR_NVS_TYPE_MISMATCH) return -2;
    return error == ESP_OK ? 0 : -1;
}
