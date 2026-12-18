#include "coffee_text.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_err.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ota_journal.h"
#include "ota_transaction.h"
#include "recovery_image_verifier.h"
#include "recovery_commands.h"
#include "coffee_panic_record.h"
#include "usb_ota_poc.h"
#include "usb_ota_poc_nvs.h"
#include "sdmmc_cmd.h"

#define OTA_DIRECTORY "/sd/coffee-ota"
#define IMAGE_CHUNK_BYTES (16U * 1024U)
#define RECOVERY_STACK_RESERVE_BYTES 2048

static const char *TAG = "coffee_recovery";
static const esp_partition_t *s_main_partition;
// The recovery task lends this workspace to one authority at a time.
static uint8_t s_image_scratch[IMAGE_CHUNK_BYTES];
static const char *s_recovery_phase = "startup";
static bool s_stack_reserve_warning_logged;
static bool s_console_ready;
static nvs_handle_t s_diagnostics;
static bool s_diagnostics_ready;
static uint64_t s_recovery_entry_us;
static uint64_t s_sd_mount_started_us;
static void __attribute__((noreturn)) recovery_error(const char *message);

static void save_usb_poc_diagnostic(const char *key, uint64_t elapsed_us) {
    (void)coffee_usb_ota_poc_nvs_diagnostic_write(key, elapsed_us);
}

static void save_recovery_diagnostic(const char *phase, const char *error) {
    if (!s_diagnostics_ready) return;
    esp_err_t result = nvs_set_blob(s_diagnostics, "phase", phase, strlen(phase) + 1);
    if (result == ESP_OK) result = nvs_set_blob(s_diagnostics, "error", error,
                                               strlen(error) + 1);
    if (result == ESP_OK) result = nvs_set_u32(s_diagnostics, "stack_free",
                                              uxTaskGetStackHighWaterMark(NULL));
    if (result == ESP_OK) result = nvs_set_i32(s_diagnostics, "errno", errno);
    if (result == ESP_OK) result = nvs_commit(s_diagnostics);
    if (result != ESP_OK) ESP_LOGE(TAG, "diagnostic persistence failed: %s",
                                   esp_err_to_name(result));
}

static void log_recovery_phase(const char *phase) {
    s_recovery_phase = phase;
    save_recovery_diagnostic(phase, "");
    UBaseType_t minimum_free = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGI(TAG, "phase=%s stack_min_free_bytes=%u",
             phase, (unsigned)minimum_free);
    if (minimum_free < RECOVERY_STACK_RESERVE_BYTES &&
        !s_stack_reserve_warning_logged) {
        s_stack_reserve_warning_logged = true;
        ESP_LOGW(TAG, "stack reserve below %u bytes at phase=%s",
                 RECOVERY_STACK_RESERVE_BYTES, phase);
    }
}

void coffee_recovery_yield_image(void) { vTaskDelay(1); }

#include "recovery_sd_io.inc.h"

static bool select_main(void) {
    return esp_ota_set_boot_partition(s_main_partition) == ESP_OK;
}

static const char *usb_poc_slot_path(uint8_t slot) {
    return slot == 0 ? COFFEE_USB_OTA_POC_SLOT0_PATH :
        slot == 1 ? COFFEE_USB_OTA_POC_SLOT1_PATH : NULL;
}

#include "recovery_slot_io.inc.h"

static void __attribute__((noreturn)) run_usb_poc_recovery(
    coffee_usb_ota_poc_record_t *record) {
    _Static_assert(sizeof(s_image_scratch) == 16384, "recovery block size");
    ESP_LOGI(TAG, "USB POC generation=%lu state=%u good_slot=%u",
             (unsigned long)record->generation, record->state,
             record->good_slot);
    log_recovery_phase("usb-poc-recovery-step");
    coffee_usb_ota_poc_recovery_result_t result =
        coffee_recover_slots(record, s_image_scratch, s_main_partition->size);
    if (result == COFFEE_USB_OTA_POC_RECOVERY_ERROR) {
        recovery_error("USB POC recovery failed; recovery remains selected");
    }
    log_recovery_phase(result == COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN ?
                       "usb-poc-main-selected" :
                       "usb-poc-good-main-selected");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

#include "recovery_board.inc.h"

static bool init_recovery_usb_console(void) {
    usb_serial_jtag_driver_config_t config =
        USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) return false;
    usb_serial_jtag_vfs_use_driver();
    // Give the host a bounded enumeration window. Recovery never waits for a
    // terminal; any final error flush below is also bounded.
    vTaskDelay(pdMS_TO_TICKS(500));
    s_console_ready = true;
    return true;
}

bool mount_sd(sdmmc_card_t **card) {
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.max_freq_khz = 10000;
    spi_bus_config_t bus = {};
    bus.miso_io_num = 35;
    bus.mosi_io_num = 37;
    bus.sclk_io_num = 36;
    bus.quadwp_io_num = GPIO_NUM_NC;
    bus.quadhd_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = 4000;
    bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_SCLK |
        SPICOMMON_BUSFLAG_MISO | SPICOMMON_BUSFLAG_MOSI;
    spi_host_device_t host_id = (spi_host_device_t)host.slot;
    esp_err_t result = spi_bus_initialize(host_id, &bus, SPI_DMA_CH_AUTO);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return false;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = host_id;
    slot.gpio_cs = GPIO_NUM_4;
    esp_vfs_fat_mount_config_t config = {};
    config.format_if_mount_failed = false;
    config.max_files = 4;
    config.allocation_unit_size = 16 * 1024;
    return esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &config, card) == ESP_OK;
}

static void __attribute__((noreturn)) recovery_error(const char *message) {
    save_recovery_diagnostic(s_recovery_phase, message);
    UBaseType_t minimum_free = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGE(TAG,
             "recovery error phase=%s stack_min_free_bytes=%u: %s; recovery app remains selected",
             s_recovery_phase, (unsigned)minimum_free, message);
    if (s_console_ready) {
        (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(200));
    }
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

static void __attribute__((noreturn)) transaction_error(
    int32_t error, const char *detail) {
    char message[64];
    {
        coffee_text_t output_text = coffee_text_begin(message, sizeof(message));
        coffee_text_append(&output_text, "transaction step failed (");
        coffee_text_unsigned(&output_text, (unsigned)error, 10, 0, 0);
        coffee_text_append(&output_text, ")");
        coffee_text_append(&output_text, detail ? ": " : "");
        coffee_text_append(&output_text, detail ? detail : "");
    }
    recovery_error(message);
}

void app_main(void) {
    s_recovery_entry_us = (uint64_t)esp_timer_get_time();
    coffee_panic_record_prepare_boot();
    // Preserve existing NVS on any initialization failure. Diagnostics survive
    // a USB repair and do not depend on SD mounting or a connected terminal.
    if (nvs_flash_init() == ESP_OK &&
        nvs_open("coffee_recovery", NVS_READWRITE, &s_diagnostics) == ESP_OK) {
        s_diagnostics_ready = true;
    }
    save_recovery_diagnostic("startup", "");

    // Boot lends the image workspace to just one authority. SD and USB operations
    // are serialized. Only the selected authority may touch the main partition.
    static coffee_usb_ota_poc_record_t usb_poc_record;
    const esp_partition_t *running = NULL;
    const char *detail = NULL;
    int32_t error = 0;
    coffee_recovery_boot_t boot = {0};
    const char *failure = NULL;
    int32_t receipt = 0;
    for (;;) {
        const uint8_t action = coffee_recovery_step(&boot, receipt);
        receipt = 0;
        switch (action) {
            case COFFEE_RECOVERY_CONSOLE: {
                s_recovery_phase = "usb-console-init";
                if (!init_recovery_usb_console()) {
                    failure = "USB Serial/JTAG driver initialization failed";
                } else {
                    log_recovery_phase("usb-console-ready");
                    log_recovery_phase("recovery-start");
                }
                break;
            }
            case COFFEE_RECOVERY_INSPECT_SELF: {
                running = esp_ota_get_running_partition();
                esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
                if (!running || esp_ota_get_state_partition(running, &state) != ESP_OK) {
                    failure = "cannot inspect recovery boot state";
                } else {
                    receipt = state == ESP_OTA_IMG_PENDING_VERIFY;
                }
                break;
            }
            case COFFEE_RECOVERY_CONFIRM_SELF: {
                if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
                    failure = "cannot confirm recovery app before writes";
                }
                break;
            }
            case COFFEE_RECOVERY_CHECK_LAYOUT: {
                log_recovery_phase("recovery-confirmed");

                s_main_partition = esp_partition_find_first(
                    ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
                const esp_partition_t *recovery_partition = esp_partition_find_first(
                    ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
                if (s_main_partition == NULL || recovery_partition == NULL ||
                    !running || running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1) {
                    failure = "partition layout does not contain ota_0 and ota_1 recovery apps";
                }
                break;
            }
            case COFFEE_RECOVERY_MOUNT: {
                failure = coffee_recovery_mount(&s_sd_mount_started_us);
                break;
            }
            case COFFEE_RECOVERY_AUTHORITY: {
                receipt = coffee_usb_ota_poc_nvs_load(&usb_poc_record);
                break;
            }
            case COFFEE_RECOVERY_USB: {
                const uint64_t mounted_us = (uint64_t)esp_timer_get_time();
                save_usb_poc_diagnostic("rec_entry_us", mounted_us - s_recovery_entry_us);
                save_usb_poc_diagnostic("rec_mount_us", mounted_us - s_sd_mount_started_us);
                run_usb_poc_recovery(&usb_poc_record);
            }
            case COFFEE_RECOVERY_BAD_AUTHORITY: {
                recovery_error("USB POC authority is corrupt or unavailable");
            }
            case COFFEE_RECOVERY_TRANSACTION: {
                receipt = coffee_recover_sd(s_image_scratch, &error, &detail);
                break;
            }
            case COFFEE_RECOVERY_REBOOT: {
                log_recovery_phase("main-selected-for-reboot");
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
            }
            case COFFEE_RECOVERY_ALREADY_DONE: {
                recovery_error("recovery is no longer needed but remains selected");
            }
            case COFFEE_RECOVERY_MAIN_PENDING: {
                recovery_error("main slot is pending verification; unexpected recovery boot");
            }
            case COFFEE_RECOVERY_TRANSACTION_ERROR: {
                transaction_error(error, detail);
            }
            case COFFEE_RECOVERY_HALT:
            default:
                if (detail) recovery_error(detail);
                recovery_error(failure ? failure : "invalid recovery state");
        }
        if (failure) receipt = -1;
    }
}
