// Platform substitutions for the machine replay. The real worker
// owns the retry clock, SD handle, update lookup and SQLite connection.
#pragma once
#include "sensor_ingress.hpp"
typedef int esp_err_t;
typedef int spi_host_device_t;
struct sdmmc_host_t { int slot; int max_freq_khz; };
struct spi_bus_config_t {
    int miso_io_num, mosi_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num;
    int max_transfer_sz, flags;
};
struct sdspi_device_config_t { int host_id, gpio_cs; };
struct esp_vfs_fat_mount_config_t {
    bool format_if_mount_failed;
    int max_files;
    int allocation_unit_size;
};
struct sdmmc_card_t { int unused; };

#define ESP_OK 0
#define ESP_FAIL 5
#define ESP_ERR_INVALID_STATE 6
#define GPIO_NUM_NC -1
#define GPIO_NUM_4 4
#define SPI_DMA_CH_AUTO 1
#define SPICOMMON_BUSFLAG_MASTER 1
#define SPICOMMON_BUSFLAG_SCLK 2
#define SPICOMMON_BUSFLAG_MISO 4
#define SPICOMMON_BUSFLAG_MOSI 8
#define SDSPI_HOST_DEFAULT() (sdmmc_host_t{1, 0})
#define SDSPI_DEVICE_CONFIG_DEFAULT() (sdspi_device_config_t{})

#define SDSPI_DEFAULT_HOST 1
static bool cold_start;
static sdmmc_card_t test_card;
static unsigned mount_attempts, storage_turns, idle_waits;
static unsigned bus_attempts, releases, journal_opens;
static unsigned stack_warnings, stack_samples;
static uint32_t free_stack = 2048;
extern "C" uint32_t coffee_storage_stack_free() {
    ++stack_samples;
    return free_stack;
}
extern "C" void coffee_storage_warning(uint32_t reserve) {
    assert(reserve==2048 && free_stack<reserve);
    ++stack_warnings;
}
static coffee_data_plane_status_t storage_status() {
    coffee_data_plane_status_t status = {};
    assert(coffee_data_plane_status(&status));
    return status;
}
extern "C" void coffee_storage_transition(const char *name) {
    assert(!strcmp(storage_status().storage_operation,name));
}
static uint32_t s_telemetry_dropped;
static SensorIngress s_scale_input, s_pressure_input;
static bool s_touch_task_ready;
static coffee_touch_event_ring_t s_touch_event_ring;
static uint64_t s_last_uart_activity_us;
static constexpr uint32_t kCaptureQueueDepth = 8U;
static constexpr char kLogDirectory[] = "/sd/coffee-logs";
static bool display_ui_stale_at(bool, uint64_t, uint64_t) { return false; }
extern "C" void coffee_uart_storage_queue_snapshot(uint32_t *depth, uint32_t *high, uint32_t *dropped) {
    *depth = *high = *dropped = 0;
}
static const char *esp_err_to_name(int code) {
    return code == ESP_OK ? "ESP_OK" : "ESP_FAIL";
}
static int spi_bus_initialize(int, spi_bus_config_t *, int) {
    return ++bus_attempts == 1 ? ESP_OK : ESP_ERR_INVALID_STATE;
}
static int esp_vfs_fat_sdspi_mount(const char *path, const sdmmc_host_t *host, sdspi_device_config_t *,
        esp_vfs_fat_mount_config_t *options, sdmmc_card_t **out) {
    assert(!strcmp(path, "/sd") && host->max_freq_khz == 10000 &&
           !options->format_if_mount_failed && options->max_files == 8);
    if (++mount_attempts == 1 && !cold_start) return ESP_FAIL;
    *out = &test_card;
    return ESP_OK;
}
static int esp_vfs_fat_info(const char *, uint64_t *, uint64_t *) {
    if (mount_attempts == 2) {
        g_now_us += 1000;
        errno = EIO;
        return ESP_FAIL;
    }
    return ESP_OK;
}
extern "C" int sdmmc_get_status(sdmmc_card_t *card) {
    assert(card == &test_card);
    errno = EINVAL;
    return ESP_OK;
}
extern "C" int esp_vfs_fat_sdcard_unmount(const char *path, sdmmc_card_t *card) {
    assert(!strcmp(path,"/sd") && card == &test_card && ++releases == 1);
    return ESP_OK;
}
static int test_directory(const char *name, mode_t mode) {
    return strcmp(name, kLogDirectory) ? mkdir(name, mode) : 0;
}
extern "C" const char *coffee_sd_test_database() { return kShotDatabasePath; }
extern "C" int coffee_kv_open(const char *, bool write, uint32_t *) {
    assert(!write);
    return 1; // No NVS namespace on first boot.
}
extern "C" int coffee_kv_blob(uint32_t, const char *, void *, size_t *) { abort(); }
extern "C" void nvs_close(uint32_t) { abort(); }
extern "C" int nvs_get_u64(uint32_t, const char *, uint64_t *) { abort(); }
extern "C" const char *coffee_host_journal_path(const char *, bool write) {
    assert(!write);
    ++journal_opens;
    return cold_start ? kShotDatabasePath : kShotDataDirectory;
}
