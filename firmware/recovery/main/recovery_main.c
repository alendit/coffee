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
#include "ota_image_identity.h"
#include "ota_journal.h"
#include "ota_transaction.h"
#include "recovery_image_verifier.h"
#include "recovery_platform.h"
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
static unsigned s_journal_slot;
// Recovery callbacks run serially on app_main; this workspace is never shared.
static uint8_t s_image_scratch[IMAGE_CHUNK_BYTES];
static const char *s_recovery_phase = "startup";
static const char *s_validation_failure;
static bool s_stack_reserve_warning_logged;
static bool s_console_ready;
static nvs_handle_t s_diagnostics;
static bool s_diagnostics_ready;
static uint64_t s_recovery_entry_us;
static uint64_t s_sd_mount_started_us;
static coffee_usb_ota_poc_recovery_profile_t s_usb_poc_recovery_profile;
static uint32_t s_usb_poc_recovery_source_generation;
static uint64_t s_recovery_profile_phase_started_us;
static uint64_t s_recovery_profile_copy_total_us;
static esp_err_t s_recovery_profile_operation_result;
static int s_recovery_profile_hash_result;
static size_t s_recovery_profile_expected_bytes;

static void save_usb_poc_recovery_profile(uint64_t copy_total_us) {
    s_usb_poc_recovery_profile.version = 1U;
    s_usb_poc_recovery_profile.record_bytes =
        sizeof(s_usb_poc_recovery_profile);
    s_usb_poc_recovery_profile.source_generation =
        s_usb_poc_recovery_source_generation;
    s_usb_poc_recovery_profile.copy_total_us = copy_total_us;
    s_usb_poc_recovery_profile.valid = 1U;
    (void)coffee_usb_ota_poc_nvs_recovery_profile_write(
        &s_usb_poc_recovery_profile);
}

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

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t aw9523;
    i2c_master_dev_handle_t axp2101;
} sd_power_i2c_t;

static sd_power_i2c_t s_sd_power_i2c;

typedef struct {
    uint8_t active_slot;
} recovery_context_t;

static recovery_context_t s_context;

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

static void image_path(char *path, size_t capacity,
                       const coffee_ota_record_t *record,
                       coffee_ota_image_t image) {
    const char *suffix = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        "candidate" : "backup";
    {
        coffee_text_t output_text = coffee_text_begin(path, capacity);
        coffee_text_append(&output_text, OTA_DIRECTORY "/");
        coffee_text_append(&output_text, record->transaction_id);
        coffee_text_append(&output_text, ".");
        coffee_text_append(&output_text, suffix);
    }
}

static bool read_record(const char *path, coffee_ota_record_t *record) {
    return coffee_ota_journal_read(path, record);
}

static bool load_record(coffee_ota_record_t *record) {
    coffee_ota_record_t slots[2] = {};
    bool valid[2] = {
        read_record(OTA_DIRECTORY "/journal.0", &slots[0]),
        read_record(OTA_DIRECTORY "/journal.1", &slots[1]),
    };
    if (!valid[0] && !valid[1]) return false;
    if (!coffee_ota_record_select(valid[0] ? &slots[0] : NULL,
                                  valid[1] ? &slots[1] : NULL,
                                  record, &s_journal_slot)) {
        return false;
    }
    s_context.active_slot = s_journal_slot;
    return true;
}

static bool persist_record(void *context,
                           const coffee_ota_record_t *record) {
    recovery_context_t *state = (recovery_context_t *)context;
    if (state == NULL || record == NULL ||
        !coffee_ota_record_valid(record)) return false;
    log_recovery_phase("persist-journal");
    uint8_t slot = state->active_slot ^ 1U;
    char path[96];
    {
        coffee_text_t output_text = coffee_text_begin(path, sizeof(path));
        coffee_text_append(&output_text, OTA_DIRECTORY "/journal.");
        coffee_text_unsigned(&output_text, slot, 10, 0, 0);
    }
    if (!coffee_ota_journal_write(path, record)) {
        ESP_LOGE(TAG, "journal write failed: slot=%u generation=%lu phase=%u errno=%d",
                 slot, (unsigned long)record->generation, record->phase, errno);
        return false;
    }
    state->active_slot = slot;
    s_journal_slot = slot;
    return true;
}

void coffee_recovery_yield_image(void) {
    vTaskDelay(1);
}

static bool verify_file(void *context, coffee_ota_image_t image,
                        const coffee_ota_record_t *record) {
    (void)context;
    char path[128];
    uint32_t bytes = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_bytes : record->backup_bytes;
    const char *expected_digest = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_sha256 : record->backup_sha256;
    const char *release_id = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_release_id : record->previous_release_id;
    log_recovery_phase(image == COFFEE_OTA_IMAGE_CANDIDATE ?
                       "verify-candidate-file" : "verify-backup-file");
    image_path(path, sizeof(path), record, image);
    bool verified = coffee_recovery_verify_image_file(
        path, bytes, expected_digest, release_id, s_image_scratch,
        sizeof(s_image_scratch), &s_validation_failure);
    log_recovery_phase(image == COFFEE_OTA_IMAGE_CANDIDATE ?
                       "verify-candidate-file-done" : "verify-backup-file-done");
    return verified;
}

static bool copy_file_to_main(void *context, coffee_ota_image_t image,
                              const coffee_ota_record_t *record) {
    (void)context;
    log_recovery_phase(image == COFFEE_OTA_IMAGE_CANDIDATE ?
                       "copy-candidate-main" : "copy-backup-main");
    char path[128];
    image_path(path, sizeof(path), record, image);
    uint32_t bytes = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_bytes : record->backup_bytes;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    esp_ota_handle_t handle = 0;
    if (esp_ota_begin(s_main_partition, bytes, &handle) != ESP_OK) {
        fclose(file);
        return false;
    }
    uint32_t remaining = bytes;
    uint32_t processed_bytes = 0;
    uint32_t next_yield_bytes = COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
    bool ok = true;
    while (remaining != 0) {
        size_t want = remaining < sizeof(s_image_scratch) ? remaining :
                      sizeof(s_image_scratch);
        size_t count = fread(s_image_scratch, 1, want, file);
        if (count != want ||
            esp_ota_write(handle, s_image_scratch, count) != ESP_OK) {
            ok = false;
            break;
        }
        remaining -= (uint32_t)count;
        processed_bytes += (uint32_t)count;
        if (coffee_recovery_progress_due(processed_bytes,
                                         &next_yield_bytes)) {
            vTaskDelay(1);
        }
    }
    fclose(file);
    if (!ok) {
        esp_ota_abort(handle);
        return false;
    }
    bool completed = esp_ota_end(handle) == ESP_OK;
    log_recovery_phase(image == COFFEE_OTA_IMAGE_CANDIDATE ?
                       "copy-candidate-main-done" : "copy-backup-main-done");
    return completed;
}

static bool partition_sha256(const esp_partition_t *partition,
                             uint32_t image_bytes, char output[65]) {
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool ok = mbedtls_sha256_starts(&context, 0) == 0;
    uint32_t offset = 0;
    uint32_t next_yield_bytes = COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
    while (ok && offset < image_bytes) {
        size_t count = image_bytes - offset < sizeof(s_image_scratch) ?
            image_bytes - offset : sizeof(s_image_scratch);
        if (esp_partition_read(partition, offset, s_image_scratch, count) != ESP_OK ||
            mbedtls_sha256_update(&context, s_image_scratch, count) != 0) {
            ok = false;
            break;
        }
        offset += (uint32_t)count;
        if (coffee_recovery_progress_due(offset, &next_yield_bytes)) {
            vTaskDelay(1);
        }
    }
    uint8_t digest[32];
    if (ok) ok = mbedtls_sha256_finish(&context, digest) == 0;
    mbedtls_sha256_free(&context);
    if (!ok) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        output[2 * i] = hex[digest[i] >> 4];
        output[2 * i + 1] = hex[digest[i] & 0x0f];
    }
    output[64] = '\0';
    return true;
}

typedef struct {
    const esp_partition_t *partition;
    uint32_t offset;
    uint32_t bytes_read;
    uint32_t next_yield_bytes;
} partition_reader_t;

static size_t read_partition_chunk(void *context, uint8_t *destination,
                                   size_t requested_bytes) {
    partition_reader_t *reader = (partition_reader_t *)context;
    if (reader == NULL || reader->partition == NULL ||
        reader->offset > reader->partition->size ||
        requested_bytes > reader->partition->size - reader->offset ||
        esp_partition_read(reader->partition, reader->offset, destination,
                           requested_bytes) != ESP_OK) {
        return 0;
    }
    reader->offset += (uint32_t)requested_bytes;
    reader->bytes_read += (uint32_t)requested_bytes;
    if (coffee_recovery_progress_due(reader->bytes_read,
                                     &reader->next_yield_bytes)) {
        vTaskDelay(1);
    }
    return requested_bytes;
}

static bool partition_release_id(const esp_partition_t *partition,
                                 uint32_t image_bytes, char output[65]) {
    partition_reader_t reader = {
        .partition = partition,
        .offset = 0,
        .bytes_read = 0,
        .next_yield_bytes = COFFEE_RECOVERY_YIELD_INTERVAL_BYTES,
    };
    return coffee_ota_find_release_id(read_partition_chunk, &reader,
                                      image_bytes, output, s_image_scratch,
                                      sizeof(s_image_scratch));
}

static bool verify_main(void *context, coffee_ota_image_t image,
                        const coffee_ota_record_t *record) {
    (void)context;
    log_recovery_phase(image == COFFEE_OTA_IMAGE_CANDIDATE ?
                       "verify-candidate-main" : "verify-backup-main");
    esp_partition_pos_t position = {
        .offset = s_main_partition->address,
        .size = s_main_partition->size,
    };
    esp_image_metadata_t metadata = {};
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata) != ESP_OK) {
        return false;
    }
    uint32_t expected_size = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_bytes : record->backup_bytes;
    const char *expected_digest = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_sha256 : record->backup_sha256;
    const char *expected_release = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_release_id : record->previous_release_id;
    char digest[65], release_id[65];
    return metadata.image_len == expected_size &&
        partition_sha256(s_main_partition, metadata.image_len, digest) &&
        strcmp(digest, expected_digest) == 0 &&
        partition_release_id(s_main_partition, metadata.image_len, release_id) &&
        strcmp(release_id, expected_release) == 0;
}

static bool select_main(void *context) {
    (void)context;
    return esp_ota_set_boot_partition(s_main_partition) == ESP_OK;
}

static const char *usb_poc_slot_path(uint8_t slot) {
    return slot == 0 ? COFFEE_USB_OTA_POC_SLOT0_PATH :
        slot == 1 ? COFFEE_USB_OTA_POC_SLOT1_PATH : NULL;
}

static bool usb_poc_write_main_from_slot(
    void *context, uint8_t slot,
    const coffee_usb_ota_poc_slot_t *identity) {
    (void)context;
    const char *path = usb_poc_slot_path(slot);
    if (path == NULL || identity == NULL || identity->size_bytes == 0 ||
        identity->size_bytes > s_main_partition->size) return false;
    struct stat info;
    if (stat(path, &info) != 0 || info.st_size < 0 ||
        (uint64_t)info.st_size != identity->size_bytes) return false;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;

    log_recovery_phase(slot == 0 ? "usb-poc-copy-slot0" :
                       "usb-poc-copy-slot1");
    const uint64_t copy_started_us = (uint64_t)esp_timer_get_time();
    memset(&s_usb_poc_recovery_profile, 0,
           sizeof(s_usb_poc_recovery_profile));
    s_usb_poc_recovery_profile.version = 1U;
    s_usb_poc_recovery_profile.record_bytes =
        sizeof(s_usb_poc_recovery_profile);
    s_usb_poc_recovery_profile.source_generation =
        s_usb_poc_recovery_source_generation;
    s_usb_poc_recovery_profile.source_slot = slot;
    uint32_t erase_bytes = (identity->size_bytes + 4095U) & ~4095U;
    s_recovery_profile_phase_started_us =
        (uint64_t)esp_timer_get_time();
    s_recovery_profile_operation_result = erase_bytes > s_main_partition->size ?
        ESP_ERR_INVALID_SIZE :
        esp_partition_erase_range(s_main_partition, 0, erase_bytes);
    s_usb_poc_recovery_profile.erase_us +=
        (uint64_t)esp_timer_get_time() - s_recovery_profile_phase_started_us;
    if (s_recovery_profile_operation_result != ESP_OK) {
        fclose(file);
        s_recovery_profile_copy_total_us =
            (uint64_t)esp_timer_get_time() - copy_started_us;
        save_usb_poc_diagnostic("rec_copy_us",
            s_recovery_profile_copy_total_us);
        save_usb_poc_recovery_profile(s_recovery_profile_copy_total_us);
        return false;
    }
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool ok = mbedtls_sha256_starts(&hash, 0) == 0;
    uint32_t offset = 0;
    uint32_t next_yield = COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
    while (ok && offset < identity->size_bytes) {
        size_t count = identity->size_bytes - offset < sizeof(s_image_scratch) ?
            identity->size_bytes - offset : sizeof(s_image_scratch);
        s_recovery_profile_expected_bytes = count;
        s_recovery_profile_phase_started_us =
            (uint64_t)esp_timer_get_time();
        count = fread(s_image_scratch, 1, count, file);
        s_usb_poc_recovery_profile.sd_read_us +=
            (uint64_t)esp_timer_get_time() - s_recovery_profile_phase_started_us;
        s_usb_poc_recovery_profile.bytes_read += (uint32_t)count;
        if (count != s_recovery_profile_expected_bytes) {
            ok = false;
            break;
        }
        s_recovery_profile_phase_started_us =
            (uint64_t)esp_timer_get_time();
        s_recovery_profile_hash_result = mbedtls_sha256_update(
            &hash, s_image_scratch, count);
        s_usb_poc_recovery_profile.sha_update_us +=
            (uint64_t)esp_timer_get_time() - s_recovery_profile_phase_started_us;
        if (s_recovery_profile_hash_result != 0) {
            ok = false;
            break;
        }
        size_t write_bytes = (count + 3U) & ~3U;
        if (write_bytes != count) {
            memset(s_image_scratch + count, 0xff, write_bytes - count);
        }
        s_recovery_profile_phase_started_us =
            (uint64_t)esp_timer_get_time();
        s_recovery_profile_operation_result = esp_partition_write(
            s_main_partition, offset, s_image_scratch, write_bytes);
        s_usb_poc_recovery_profile.flash_write_us +=
            (uint64_t)esp_timer_get_time() - s_recovery_profile_phase_started_us;
        if (s_recovery_profile_operation_result != ESP_OK) {
            ok = false;
            break;
        }
        offset += (uint32_t)count;
        s_usb_poc_recovery_profile.bytes_written += (uint32_t)write_bytes;
        ++s_usb_poc_recovery_profile.chunk_count;
        if (offset >= next_yield) {
            s_recovery_profile_phase_started_us =
                (uint64_t)esp_timer_get_time();
            vTaskDelay(1);
            s_usb_poc_recovery_profile.yield_us +=
                (uint64_t)esp_timer_get_time() -
                s_recovery_profile_phase_started_us;
            ++s_usb_poc_recovery_profile.yield_count;
            next_yield = offset + COFFEE_RECOVERY_YIELD_INTERVAL_BYTES;
        }
    }
    uint8_t digest[32] = {};
    char actual_sha256[65] = {};
    static const char hex[] = "0123456789abcdef";
    if (ok && mbedtls_sha256_finish(&hash, digest) != 0) ok = false;
    mbedtls_sha256_free(&hash);
    if (ok) {
        for (size_t i = 0; i < sizeof(digest); ++i) {
            actual_sha256[i * 2U] = hex[digest[i] >> 4U];
            actual_sha256[i * 2U + 1U] = hex[digest[i] & 0x0fU];
        }
        actual_sha256[64] = '\0';
        ok = strcmp(actual_sha256, identity->sha256) == 0;
    }
    if (fclose(file) != 0) ok = false;
    s_recovery_profile_copy_total_us =
        (uint64_t)esp_timer_get_time() - copy_started_us;
    save_usb_poc_diagnostic("rec_copy_us", s_recovery_profile_copy_total_us);
    save_usb_poc_recovery_profile(s_recovery_profile_copy_total_us);
    if (ok) log_recovery_phase("usb-poc-copy-verified");
    return ok;
}

static bool usb_poc_persist(void *context,
                            const coffee_usb_ota_poc_record_t *record) {
    (void)context;
    return coffee_usb_ota_poc_nvs_persist(record);
}

static bool usb_poc_select_main(void *context) {
    (void)context;
    const uint64_t started_us = (uint64_t)esp_timer_get_time();
    bool selected = select_main(NULL);
    save_usb_poc_diagnostic("rec_select_us",
        (uint64_t)esp_timer_get_time() - started_us);
    return selected;
}

static void __attribute__((noreturn)) run_usb_poc_recovery(
    coffee_usb_ota_poc_record_t *record) {
    s_usb_poc_recovery_source_generation = record->generation;
    static const coffee_usb_ota_poc_recovery_ops_t usb_recovery_ops = {
        .persist = usb_poc_persist,
        .write_main_from_slot = usb_poc_write_main_from_slot,
        .select_main = usb_poc_select_main,
    };
    ESP_LOGI(TAG, "USB POC generation=%lu state=%u good_slot=%u",
             (unsigned long)record->generation, record->state,
             record->good_slot);
    log_recovery_phase("usb-poc-recovery-step");
    coffee_usb_ota_poc_recovery_result_t result =
        coffee_usb_ota_poc_recovery_step(record, &usb_recovery_ops, NULL);
    if (result == COFFEE_USB_OTA_POC_RECOVERY_ERROR) {
        recovery_error("USB POC recovery failed; recovery remains selected");
    }
    log_recovery_phase(result == COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN ?
                       "usb-poc-main-selected" :
                       "usb-poc-good-main-selected");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

static bool mark_running_valid(void *context) {
    (void)context;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == NULL || esp_ota_get_state_partition(running, &state) != ESP_OK) {
        return false;
    }
    if (state == ESP_OTA_IMG_VALID) return true;
    return state == ESP_OTA_IMG_PENDING_VERIFY &&
        esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
}

static const coffee_ota_ops_t s_ops = {
    .persist = persist_record,
    .verify_file = verify_file,
    .copy_file_to_main = copy_file_to_main,
    .verify_main = verify_main,
    .select_main = select_main,
    .mark_running_valid = mark_running_valid,
};

static i2c_master_dev_handle_t sd_power_device(sd_power_i2c_t *state,
                                               uint8_t address) {
    if (state == NULL) return NULL;
    if (address == 0x58) return state->aw9523;
    if (address == 0x34) return state->axp2101;
    return NULL;
}

static bool sd_power_read_register(void *context, uint8_t address,
                                   uint8_t reg, uint8_t *value) {
    i2c_master_dev_handle_t device =
        sd_power_device((sd_power_i2c_t *)context, address);
    return device != NULL && value != NULL &&
        i2c_master_transmit_receive(device, &reg, sizeof(reg), value, 1, 100) ==
            ESP_OK;
}

static bool sd_power_write_register(void *context, uint8_t address,
                                    uint8_t reg, uint8_t value) {
    i2c_master_dev_handle_t device =
        sd_power_device((sd_power_i2c_t *)context, address);
    uint8_t bytes[2] = {reg, value};
    return device != NULL &&
        i2c_master_transmit(device, bytes, sizeof(bytes), 100) == ESP_OK;
}

static const char *enable_core_s3_sd_power(void) {
    i2c_master_bus_config_t bus_config = {};
    bus_config.i2c_port = I2C_NUM_1;
    bus_config.sda_io_num = GPIO_NUM_12;
    bus_config.scl_io_num = GPIO_NUM_11;
    bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_config.glitch_ignore_cnt = 7;
    bus_config.intr_priority = 1;
    bus_config.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&bus_config, &s_sd_power_i2c.bus) != ESP_OK) {
        return "CoreS3 internal I2C bus init failed";
    }

    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x58,
        .scl_speed_hz = 400000,
    };
    if (i2c_master_bus_add_device(s_sd_power_i2c.bus, &device_config,
                                  &s_sd_power_i2c.aw9523) != ESP_OK) {
        return "CoreS3 AW9523 I2C device setup failed";
    }
    i2c_device_config_t axp_config = device_config;
    axp_config.device_address = 0x34;
    if (i2c_master_bus_add_device(s_sd_power_i2c.bus, &axp_config,
                                  &s_sd_power_i2c.axp2101) != ESP_OK) {
        return "CoreS3 AXP2101 I2C device setup failed";
    }

    static const coffee_recovery_register_io_t power_io = {
        .context = &s_sd_power_i2c,
        .read_register = sd_power_read_register,
        .write_register = sd_power_write_register,
    };
    coffee_recovery_power_result_t result =
        coffee_recovery_enable_core_s3_sd_power(&power_io);
    return result == COFFEE_RECOVERY_POWER_OK ? NULL :
        coffee_recovery_power_error_name(result);
}

static bool deassert_shared_lcd_cs(void) {
    // GPIO3 is the LCD CS on CoreS3; GPIO4 is SD CS. Both devices share SPI2.
    // Preload high before enabling the pad as an output, then verify it.
    if (gpio_set_level(GPIO_NUM_3, 1) != ESP_OK) return false;
    gpio_config_t config = {};
    config.pin_bit_mask = 1ULL << GPIO_NUM_3;
    config.mode = GPIO_MODE_INPUT_OUTPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    config.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&config) != ESP_OK ||
        gpio_set_level(GPIO_NUM_3, 1) != ESP_OK) {
        return false;
    }
    return gpio_get_level(GPIO_NUM_3) == 1;
}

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

static bool mount_sd(sdmmc_card_t **card) {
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

static void __attribute__((noreturn)) transaction_error(coffee_ota_error_t error) {
    char message[64];
    {
        coffee_text_t output_text = coffee_text_begin(message, sizeof(message));
        coffee_text_append(&output_text, "transaction step failed (");
        coffee_text_unsigned(&output_text, (unsigned)error, 10, 0, 0);
        coffee_text_append(&output_text, ")");
        coffee_text_append(&output_text, s_validation_failure ? ": " : "");
        coffee_text_append(&output_text, s_validation_failure ? s_validation_failure : "");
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

    // Boot owns these wire buffers for its lifetime. Main and USB operations
    // are serialized. Only the selected authority may touch the main partition.
    static coffee_usb_ota_poc_record_t usb_poc_record;
    static coffee_ota_record_t record;
    static char main_release[65];
    const char *main_release_pointer = NULL;
    const esp_partition_t *running = NULL;
    coffee_ota_slot_state_t main_state = COFFEE_OTA_SLOT_UNKNOWN;
    coffee_ota_error_t error = COFFEE_OTA_ERROR_NONE;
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
            case COFFEE_RECOVERY_POWER: {
                log_recovery_phase("core-s3-sd-power");
                failure = enable_core_s3_sd_power();
                if (!failure) log_recovery_phase("core-s3-sd-powered");
                break;
            }
            case COFFEE_RECOVERY_RELEASE_LCD: {
                log_recovery_phase("shared-lcd-cs-idle");
                if (!deassert_shared_lcd_cs()) {
                    failure = "cannot deassert CoreS3 LCD CS before SD SPI mount";
                } else {
                    log_recovery_phase("shared-lcd-cs-ready");
                }
                break;
            }
            case COFFEE_RECOVERY_MOUNT: {
                sdmmc_card_t *card = NULL;
                log_recovery_phase("sd-mount");
                s_sd_mount_started_us = (uint64_t)esp_timer_get_time();
                if (!mount_sd(&card)) {
                    failure = "SD card is absent or could not be mounted";
                } else {
                    log_recovery_phase("sd-mounted");
                }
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
            case COFFEE_RECOVERY_JOURNAL: {
                if (mkdir(OTA_DIRECTORY, 0775) != 0 && errno != EEXIST) {
                    failure = "cannot create SD transaction directory";
                    break;
                }
                log_recovery_phase("journal-load");
                if (!load_record(&record)) {
                    failure = "no valid durable OTA journal; cannot claim rollback";
                    break;
                }
                log_recovery_phase("journal-loaded");
                ESP_LOGI(TAG, "journal generation=%lu phase=%u transaction=%s",
                         (unsigned long)record.generation, record.phase, record.transaction_id);
                break;
            }
            case COFFEE_RECOVERY_INSPECT_MAIN: {
                esp_ota_img_states_t image_state = ESP_OTA_IMG_UNDEFINED;
                if (esp_ota_get_state_partition(s_main_partition, &image_state) == ESP_OK) {
                    switch (image_state) {
                        case ESP_OTA_IMG_NEW: main_state = COFFEE_OTA_SLOT_NEW; break;
                        case ESP_OTA_IMG_PENDING_VERIFY: main_state = COFFEE_OTA_SLOT_PENDING_VERIFY; break;
                        case ESP_OTA_IMG_VALID: main_state = COFFEE_OTA_SLOT_VALID; break;
                        case ESP_OTA_IMG_INVALID: main_state = COFFEE_OTA_SLOT_INVALID; break;
                        case ESP_OTA_IMG_ABORTED: main_state = COFFEE_OTA_SLOT_ABORTED; break;
                        default: break;
                    }
                }
                esp_partition_pos_t main_position = {
                    .offset = s_main_partition->address,
                    .size = s_main_partition->size,
                };
                esp_image_metadata_t main_metadata = {};
                log_recovery_phase("main-inspection");
                if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &main_position,
                                     &main_metadata) == ESP_OK &&
                    partition_release_id(s_main_partition, main_metadata.image_len,
                                         main_release)) {
                    main_release_pointer = main_release;
                }
                log_recovery_phase("main-inspected");
                break;
            }
            case COFFEE_RECOVERY_TRANSACTION: {
                log_recovery_phase("transaction-step");
                receipt = coffee_ota_recovery_step(
                    &record, main_state, main_release_pointer, &s_ops, &s_context, &error);
                log_recovery_phase("transaction-step-result");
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
                transaction_error(error);
            }
            case COFFEE_RECOVERY_HALT:
            default:
                recovery_error(failure ? failure : "invalid recovery state");
        }
        if (failure) receipt = -1;
    }
}
