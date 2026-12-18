// Synchronous recovery drivers. The sole caller is app_main. The file
// and digest lifetimes belong to the Rust transfer, including on failure.
static mbedtls_sha256_context recovery_hash;

uint64_t coffee_recover_clock(void) { return (uint64_t)esp_timer_get_time(); }
void coffee_recover_phase(const char *phase) { log_recovery_phase(phase); }

uint32_t coffee_recover_stat(uint8_t slot) {
    const char *path = usb_poc_slot_path(slot);
    struct stat info;
    if (path == NULL || stat(path, &info) != 0 ||
        info.st_size < 0 || (uint64_t)info.st_size > UINT32_MAX) return 0;
    return (uint32_t)info.st_size;
}
FILE *coffee_recover_open(uint8_t slot) {
    const char *path = usb_poc_slot_path(slot);
    return path != NULL ? fopen(path, "rb") : NULL;
}
uint32_t coffee_recover_read(FILE *file, uint8_t *out, uint32_t count) {
    return (uint32_t)fread(out, 1, count, file);
}
bool coffee_recover_close(FILE *file) { return fclose(file) == 0; }

bool coffee_recover_erase(uint32_t count) {
    return esp_partition_erase_range(s_main_partition, 0, count) == ESP_OK;
}
bool coffee_recover_write(uint32_t offset, const uint8_t *bytes, uint32_t count) {
    return esp_partition_write(s_main_partition, offset, bytes, count) == ESP_OK;
}
bool coffee_recover_select(void) { return select_main(NULL); }

bool coffee_recover_hash_start(void) {
    mbedtls_sha256_init(&recovery_hash);
    return mbedtls_sha256_starts(&recovery_hash, 0) == 0;
}
bool coffee_recover_hash_update(const uint8_t *bytes, uint32_t count) {
    return mbedtls_sha256_update(&recovery_hash, bytes, count) == 0;
}
bool coffee_recover_hash_end(uint8_t *digest) {
    return mbedtls_sha256_finish(&recovery_hash, digest) == 0;
}
void coffee_recover_hash_free(void) { mbedtls_sha256_free(&recovery_hash); }
