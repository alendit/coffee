#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "coffee_ota_bootwatch.h"
#include "coffee_panic_record.h"

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("no-jump-tables")
#endif

static const char *TAG = "coffee_ota";
extern const char coffee_release_payload_id[];

static bool image_pending(const esp_partition_t *running) {
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY;
}

uint64_t coffee_watch_io(uint8_t op, uint32_t value, uint32_t limit) {
    switch (op) {
    case COFFEE_WATCH_CLOCK: return (uint64_t)esp_timer_get_time();
    case COFFEE_WATCH_PENDING: return image_pending(esp_ota_get_running_partition());
    case COFFEE_WATCH_CREATE:
        // Keep the IDF main task's stack size for partition-state errors.
        // On unbuffered stdout, newlib can enter the formatter twice.
        return xTaskCreate(coffee_watch_task, "coffee_ota_verify", 4096,
                           NULL, tskIDLE_PRIORITY + 2, NULL) == pdPASS;
    case COFFEE_WATCH_DELETE: vTaskDelete(NULL); break;
    case COFFEE_WATCH_WAIT: vTaskDelay(pdMS_TO_TICKS(value)); break;
    case COFFEE_WATCH_RECORD: return coffee_panic_record_boot_timeout(value, limit);
    case COFFEE_WATCH_REFUSE:
        ESP_LOGE(TAG, "could not start native pending-image deadline");
        esp_restart();
        break;
    case COFFEE_WATCH_RESTART:
        ESP_LOGE(TAG, "pending image missed its native health deadline");
        esp_restart();
        break;
    }
    return 0;
}

bool coffee_watch_running(bool *pending) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    *pending = image_pending(running);
    return running && running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0;
}

const char *coffee_watch_release(void) { return coffee_release_payload_id; }

void coffee_watch_announce(void) {
    ESP_LOGE(TAG, "deliberate USB OTA POC candidate startup failure");
}

uint64_t coffee_usb_ota_poc_main_boot_elapsed_us(void) {
    return coffee_watch_elapsed((uint64_t)esp_timer_get_time());
}
