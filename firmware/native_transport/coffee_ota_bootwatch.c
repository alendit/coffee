#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "coffee_ota_bootwatch.h"
#include "coffee_panic_record.h"
#include "usb_ota_poc_nvs.h"

#define COFFEE_OTA_VERIFY_TIMEOUT_MS 150000
#define COFFEE_OTA_WATCHDOG_STACK 3072

static const char *TAG = "coffee_ota";
static uint64_t s_main_boot_started_us;
static coffee_usb_ota_poc_record_t s_test_record;
static bool s_pending_verify;
static bool s_poc_trial_active;

extern const char coffee_release_payload_id[];

static void pending_verify_watchdog(void *argument) {
    const TickType_t deadline = xTaskGetTickCount() +
        pdMS_TO_TICKS(COFFEE_OTA_VERIFY_TIMEOUT_MS);
    (void)argument;
    for (;;) {
        esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
        const esp_partition_t *running = esp_ota_get_running_partition();
        if (running == NULL ||
            esp_ota_get_state_partition(running, &state) != ESP_OK ||
            state != ESP_OTA_IMG_PENDING_VERIFY) {
            vTaskDelete(NULL);
            return;
        }
        if ((int32_t)(deadline - xTaskGetTickCount()) <= 0) {
            ESP_LOGE(TAG, "pending image missed its native health deadline");
            const uint64_t elapsed_us =
                coffee_usb_ota_poc_main_boot_elapsed_us();
            const uint64_t elapsed_ms = elapsed_us / 1000ULL;
            (void)coffee_panic_record_boot_timeout(
                elapsed_ms > UINT32_MAX ? UINT32_MAX :
                    (uint32_t)elapsed_ms,
                COFFEE_OTA_VERIFY_TIMEOUT_MS);
            esp_restart();
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

void coffee_ota_watchdog_start(void) {
    s_main_boot_started_us = (uint64_t)esp_timer_get_time();
    s_pending_verify = false;
    s_poc_trial_active = false;
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL ||
        esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }
    s_pending_verify = true;
    if (xTaskCreate(pending_verify_watchdog, "coffee_ota_verify",
                    COFFEE_OTA_WATCHDOG_STACK, NULL, tskIDLE_PRIORITY + 2,
                    NULL) != pdPASS) {
        ESP_LOGE(TAG, "could not start native pending-image deadline");
        esp_restart();
    }
}

void coffee_usb_ota_poc_test_hold_if_requested(void) {
    coffee_usb_ota_poc_lookup_t lookup =
        coffee_usb_ota_poc_nvs_load(&s_test_record);
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const bool pending = running != NULL &&
        esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY;
    const bool main_slot = running != NULL &&
        running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0;
    s_poc_trial_active = false;
    if (lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT && main_slot &&
        s_test_record.state == COFFEE_USB_OTA_POC_PENDING &&
        s_test_record.good_slot < COFFEE_USB_OTA_POC_SLOT_COUNT) {
        const uint8_t candidate_slot = s_test_record.good_slot ^ 1U;
        const coffee_usb_ota_poc_slot_t *candidate =
            &s_test_record.slots[candidate_slot];
        if (coffee_usb_ota_poc_runtime_release_matches(
                candidate->release_id, coffee_release_payload_id)) {
            s_poc_trial_active = coffee_panic_record_set_candidate_trial(
                candidate->sha256, candidate->release_id,
                s_test_record.generation, candidate_slot);
        }
    }
    if (lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        !coffee_usb_ota_poc_should_hold_candidate_boot(
            &s_test_record, main_slot, pending)) return;

    ESP_LOGE(TAG, "deliberate USB OTA POC candidate startup failure");
    // The watchdog starts in coffee_ota_watchdog_start immediately before
    // this hook. Holding before MicroPython launches exercises its rollback.
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

bool coffee_ota_watchdog_trial_active(void) {
    return s_pending_verify || s_poc_trial_active;
}

uint64_t coffee_usb_ota_poc_main_boot_elapsed_us(void) {
    const uint64_t now = (uint64_t)esp_timer_get_time();
    return s_main_boot_started_us == 0 || now < s_main_boot_started_us ? 0 :
        now - s_main_boot_started_us;
}
