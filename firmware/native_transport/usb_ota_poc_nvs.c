#include "usb_ota_poc_nvs.h"

#include <string.h>

#include "esp_err.h"
#include "nvs.h"

#define COFFEE_USB_OTA_POC_NVS_NAMESPACE "coffee_usb_poc"
#define COFFEE_USB_OTA_POC_NVS_KEY "slots"
#define COFFEE_USB_OTA_POC_DIAG_NAMESPACE "usb_poc_diag"
#define COFFEE_USB_OTA_POC_COPY_PROFILE_KEY "copy_profile"

static const char *kDiagnosticKeys[] = {
    "rec_entry_us", "rec_mount_us", "rec_copy_us", "rec_select_us",
    "main_health_us",
};

coffee_usb_ota_poc_lookup_t coffee_usb_ota_poc_nvs_load(
    coffee_usb_ota_poc_record_t *record) {
    if (record == NULL) return COFFEE_USB_OTA_POC_LOOKUP_ERROR;
    nvs_handle_t handle;
    esp_err_t result = nvs_open(COFFEE_USB_OTA_POC_NVS_NAMESPACE,
                                NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
    }
    if (result != ESP_OK) return COFFEE_USB_OTA_POC_LOOKUP_ERROR;

    size_t length = 0;
    result = nvs_get_blob(handle, COFFEE_USB_OTA_POC_NVS_KEY, NULL, &length);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
    }
    if (result != ESP_OK) {
        nvs_close(handle);
        return result == ESP_ERR_NVS_TYPE_MISMATCH ?
            COFFEE_USB_OTA_POC_LOOKUP_CORRUPT :
            COFFEE_USB_OTA_POC_LOOKUP_ERROR;
    }
    if (length != sizeof(*record)) {
        nvs_close(handle);
        return COFFEE_USB_OTA_POC_LOOKUP_CORRUPT;
    }
    size_t read_length = sizeof(*record);
    result = nvs_get_blob(handle, COFFEE_USB_OTA_POC_NVS_KEY,
                          record, &read_length);
    nvs_close(handle);
    if (result != ESP_OK) return COFFEE_USB_OTA_POC_LOOKUP_ERROR;
    if (read_length != sizeof(*record) ||
        !coffee_usb_ota_poc_record_valid(record)) {
        memset(record, 0, sizeof(*record));
        return COFFEE_USB_OTA_POC_LOOKUP_CORRUPT;
    }
    return COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
}

bool coffee_usb_ota_poc_nvs_persist(
    const coffee_usb_ota_poc_record_t *record) {
    if (!coffee_usb_ota_poc_record_valid(record)) return false;
    nvs_handle_t handle;
    if (nvs_open(COFFEE_USB_OTA_POC_NVS_NAMESPACE, NVS_READWRITE,
                 &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_blob(handle, COFFEE_USB_OTA_POC_NVS_KEY,
                                    record, sizeof(*record));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

bool coffee_usb_ota_poc_nvs_diagnostic_write(const char *key,
                                             uint64_t value) {
    if (key == NULL || strnlen(key, 16U) > 15U) return false;
    nvs_handle_t handle;
    if (nvs_open(COFFEE_USB_OTA_POC_DIAG_NAMESPACE, NVS_READWRITE,
                 &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_u64(handle, key, value);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

bool coffee_usb_ota_poc_nvs_recovery_profile_write(
    const coffee_usb_ota_poc_recovery_profile_t *profile) {
    if (profile == NULL || profile->version != 1U ||
        profile->record_bytes != sizeof(*profile) || profile->valid != 1U ||
        profile->reserved != 0U || profile->source_slot >=
            COFFEE_USB_OTA_POC_SLOT_COUNT) return false;
    nvs_handle_t handle;
    if (nvs_open(COFFEE_USB_OTA_POC_DIAG_NAMESPACE, NVS_READWRITE,
                 &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_blob(
        handle, COFFEE_USB_OTA_POC_COPY_PROFILE_KEY, profile,
        sizeof(*profile));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

void coffee_usb_ota_poc_nvs_diagnostics_read(
    coffee_usb_ota_poc_diagnostics_t *diagnostics) {
    if (diagnostics == NULL) return;
    memset(diagnostics, 0, sizeof(*diagnostics));
    nvs_handle_t handle;
    if (nvs_open(COFFEE_USB_OTA_POC_DIAG_NAMESPACE, NVS_READONLY,
                 &handle) != ESP_OK) return;
    uint64_t *values[] = {
        &diagnostics->recovery_entry_us,
        &diagnostics->recovery_mount_us,
        &diagnostics->recovery_copy_us,
        &diagnostics->recovery_select_us,
        &diagnostics->main_health_us,
    };
    for (size_t index = 0; index < sizeof(kDiagnosticKeys) /
                                    sizeof(kDiagnosticKeys[0]); ++index) {
        if (nvs_get_u64(handle, kDiagnosticKeys[index], values[index]) == ESP_OK) {
            diagnostics->present_mask |= (uint8_t)(1U << index);
        }
    }
    size_t profile_length = sizeof(diagnostics->recovery_profile);
    esp_err_t profile_result = nvs_get_blob(
        handle, COFFEE_USB_OTA_POC_COPY_PROFILE_KEY,
        &diagnostics->recovery_profile, &profile_length);
    if (profile_result != ESP_OK || profile_length !=
            sizeof(diagnostics->recovery_profile) ||
        diagnostics->recovery_profile.version != 1U ||
        diagnostics->recovery_profile.record_bytes !=
            sizeof(diagnostics->recovery_profile) ||
        diagnostics->recovery_profile.valid != 1U ||
        diagnostics->recovery_profile.reserved != 0U ||
        diagnostics->recovery_profile.source_slot >=
            COFFEE_USB_OTA_POC_SLOT_COUNT) {
        memset(&diagnostics->recovery_profile, 0,
               sizeof(diagnostics->recovery_profile));
    }
    nvs_close(handle);
}
