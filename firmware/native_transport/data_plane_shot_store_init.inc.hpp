// Platform adapters. Rust owns the only live mounted card.
extern "C" int coffee_sd_bus(bool *in_use) {
    const auto host_id = static_cast<spi_host_device_t>(SDSPI_DEFAULT_HOST);
    spi_bus_config_t bus = {};
    bus.miso_io_num = 35;
    bus.mosi_io_num = 37;
    bus.sclk_io_num = 36;
    bus.quadwp_io_num = GPIO_NUM_NC;
    bus.quadhd_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = 4000;
    bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_SCLK |
                SPICOMMON_BUSFLAG_MISO | SPICOMMON_BUSFLAG_MOSI;
    esp_err_t result = spi_bus_initialize(host_id, &bus, SPI_DMA_CH_AUTO);
    *in_use = result == ESP_ERR_INVALID_STATE;
    return result;
}

// IDF copies the read-only configuration when it substitutes the
// runtime device slot. The callback table is bound in the linked image.
static const sdmmc_host_t kStorageSdHost = [] {
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.max_freq_khz = 10000;
    return host;
}();

extern "C" int coffee_sd_mount(void **out) {
    auto host_id = static_cast<spi_host_device_t>(kStorageSdHost.slot);
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = host_id;
    slot.gpio_cs = GPIO_NUM_4;
    esp_vfs_fat_mount_config_t mount = {};
    mount.format_if_mount_failed = false;
    mount.max_files = 8;
    mount.allocation_unit_size = 16 * 1024;
    sdmmc_card_t *card = nullptr;
    esp_err_t result = esp_vfs_fat_sdspi_mount("/sd", &kStorageSdHost, &slot, &mount, &card);
    *out = card;
    return result;
}

extern "C" int coffee_sd_info(int *saved_errno) {
    uint64_t total = 0, available = 0;
    esp_err_t result = esp_vfs_fat_info("/sd", &total, &available);
    *saved_errno = errno;
    return result;
}

extern "C" bool coffee_sd_logs() {
    return mkdir(kLogDirectory, 0775) == 0 || errno == EEXIST;
}

extern "C" int coffee_storage_directory() {
    return mkdir(kShotDataDirectory, 0775) == 0 || errno == EEXIST ? 0 : errno;
}

extern "C" void coffee_sd_ready() {
    portENTER_CRITICAL(&s_lock);
    s_storage_state = 1;
    s_storage_error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
}

extern "C" void coffee_sd_failure(const char *stage, int code, int saved_errno, int status) {
    storage_stage_error(stage, code, saved_errno, status);
}
extern "C" void coffee_sd_bus_error(int code) { status_error(esp_err_to_name(code)); }
extern "C" void coffee_sd_error(const char *message) { status_error(message); }
extern "C" void coffee_log_refresh() { refresh_catalog(); }
extern "C" uint64_t coffee_log_bytes() { return s_total_log_bytes; }
extern "C" bool coffee_log_prune() { return remove_oldest_log_file(); }
extern "C" bool coffee_log_open() { return open_current_log(); }
