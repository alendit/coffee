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
#include "coffee_panic_record.h"
#include "usb_ota_poc.h"
#include "usb_ota_poc_nvs.h"
#include "sdmmc_cmd.h"

#define OTA_DIRECTORY "/sd/coffee-ota"
#define IMAGE_CHUNK_BYTES (16U * 1024U)

static const char *TAG = "coffee_recovery";
static const esp_partition_t *s_main_partition;

void coffee_boot_save(nvs_handle_t handle, const char *phase, const char *error) {
    esp_err_t result = nvs_set_blob(handle, "phase", phase, strlen(phase) + 1);
    if (result == ESP_OK) result = nvs_set_blob(handle, "error", error,
                                               strlen(error) + 1);
    if (result == ESP_OK) result = nvs_set_u32(handle, "stack_free",
                                              uxTaskGetStackHighWaterMark(NULL));
    if (result == ESP_OK) result = nvs_set_i32(handle, "errno", errno);
    if (result == ESP_OK) result = nvs_commit(handle);
    if (result != ESP_OK) ESP_LOGE(TAG, "diagnostic persistence failed: %s",
                                   esp_err_to_name(result));
}

uint32_t coffee_recover_phase(const char *phase) {
    UBaseType_t minimum_free = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGI(TAG, "phase=%s stack_min_free_bytes=%u",
             phase, (unsigned)minimum_free);
    return minimum_free;
}

void coffee_boot_warning(const char *phase, uint32_t reserve) {
    ESP_LOGW(TAG, "stack reserve below %u bytes at phase=%s",
             (unsigned)reserve, phase);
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

void coffee_boot_loaded(const coffee_usb_ota_poc_record_t *record) {
    ESP_LOGI(TAG, "USB POC generation=%lu state=%u good_slot=%u",
             (unsigned long)record->generation, record->state,
             record->good_slot);
}

#include "recovery_board.inc.h"

bool coffee_boot_console(void) {
    usb_serial_jtag_driver_config_t config =
        USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) return false;
    usb_serial_jtag_vfs_use_driver();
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

void coffee_boot_failure(const char *phase, const char *message) {
    UBaseType_t minimum_free = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGE(TAG,
             "recovery error phase=%s stack_min_free_bytes=%u: %s; recovery app remains selected",
             phase, (unsigned)minimum_free, message);
}

bool coffee_boot_startup(nvs_handle_t *handle) {
    coffee_panic_record_prepare_boot();
    // Preserve existing NVS on any initialization failure. Diagnostics survive
    // a USB repair and do not depend on SD mounting or a connected terminal.
    return nvs_flash_init() == ESP_OK &&
        nvs_open("coffee_recovery", NVS_READWRITE, handle) == ESP_OK;
}

int32_t coffee_boot_running(bool *recovery) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (!running || esp_ota_get_state_partition(running, &state) != ESP_OK)
        return -1;
    *recovery = running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1;
    return state == ESP_OTA_IMG_PENDING_VERIFY;
}

bool coffee_boot_confirm(void) {
    return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
}

uint32_t coffee_boot_layout(void) {
    s_main_partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *recovery = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    return s_main_partition && recovery ? s_main_partition->size : 0;
}

void coffee_boot_delay(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
void coffee_boot_flush(uint32_t ms) {
    (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(ms));
}
void coffee_boot_restart(void) { esp_restart(); }

extern void coffee_recovery_run(void);
void app_main(void) {
    coffee_recovery_run();
    // Returning means recovery remains selected. Do not retry flash writes.
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
