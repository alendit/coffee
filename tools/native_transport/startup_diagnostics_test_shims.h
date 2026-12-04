#ifndef COFFEE_STARTUP_DIAGNOSTICS_TEST_SHIMS_H
#define COFFEE_STARTUP_DIAGNOSTICS_TEST_SHIMS_H

#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
typedef int nvs_handle_t;
typedef uint32_t TickType_t;
typedef void *SemaphoreHandle_t;

#define ESP_OK 0
#define ESP_FAIL 0x101
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NVS_INVALID_LENGTH 0x110c
#define NVS_READWRITE 1
#define MALLOC_CAP_INTERNAL 0x01U
#define MALLOC_CAP_SPIRAM 0x02U
#define MALLOC_CAP_8BIT 0x04U
#define pdTRUE 1
#define pdMS_TO_TICKS(value) ((TickType_t)(value))

extern "C" {
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t wait);
int xSemaphoreGive(SemaphoreHandle_t mutex);
uint32_t uxTaskGetStackHighWaterMark(void *task);
uint32_t heap_caps_get_free_size(uint32_t capabilities);
uint32_t heap_caps_get_minimum_free_size(uint32_t capabilities);
uint32_t heap_caps_get_largest_free_block(uint32_t capabilities);
uint32_t esp_reset_reason(void);
uint64_t esp_timer_get_time(void);
bool coffee_ota_watchdog_trial_active(void);
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle);
esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value);
esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key,
                       void *value, size_t *length);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key,
                       const void *value, size_t length);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);
}

#endif
