#pragma once

// The Wi-Fi API posts a request to its own task, but can log the error
// synchronously on the display stack. Both this and radio_starting are
// single-writer markers. Calls from interrupts or other tasks still log.
static TaskHandle_t display_reading;

#ifdef __cplusplus
extern "C" {
#endif

bool IRAM_ATTR coffee_display_querying_here(void) {
    TaskHandle_t task = __atomic_load_n(&display_reading, __ATOMIC_ACQUIRE);
    return task && !xPortInIsrContext() && task == xTaskGetCurrentTaskHandle();
}

__attribute__((noinline)) bool coffee_display_wifi(wifi_ap_record_t *record) {
    __atomic_store_n(&display_reading, xTaskGetCurrentTaskHandle(), __ATOMIC_RELEASE);
    const bool connected = esp_wifi_sta_get_ap_info(record) == ESP_OK;
    __atomic_store_n(&display_reading, NULL, __ATOMIC_RELEASE);
    return connected;
}

#ifdef __cplusplus
}
#endif
