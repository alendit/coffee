

void release_storage_mount() {
    if (s_sd_card == nullptr) {
        return;
    }
    sdmmc_card_t *card = s_sd_card;
    s_sd_card = nullptr;
    esp_vfs_fat_sdcard_unmount("/sd", card);
}

void set_job(uint32_t id, uint8_t state, const char *error = nullptr) {
    portENTER_CRITICAL(&s_lock);
    coffee_job_status(id, state, error);
    portEXIT_CRITICAL(&s_lock);
}

bool complete_job_payload(uint32_t id, uint8_t *payload, size_t length,
                          uint32_t next_offset, bool eof,
                          uint32_t storage_queue_us = 0,
                          uint32_t sqlite_us = 0,
                          uint32_t c_json_us = 0,
                          uint32_t payload_copy_us = 0) {
    if (length > UINT32_MAX) return false;
    const coffee_job_delivery_t delivery = {
        static_cast<uint32_t>(length), next_offset, storage_queue_us, sqlite_us,
        c_json_us, payload_copy_us, static_cast<uint8_t>(eof),
    };
    uint8_t *retired = nullptr;
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_complete(id, &delivery, payload, &retired);
    portEXIT_CRITICAL(&s_lock);
    if (retired != nullptr) heap_caps_free(retired);
    return found;
}

uint32_t new_job(uint8_t kind, uint8_t initial_state) {
    uint8_t *retired_payload = nullptr;
    portENTER_CRITICAL(&s_lock);
    const uint32_t id = coffee_job_begin(kind, initial_state, &retired_payload);
    portEXIT_CRITICAL(&s_lock);
    if (retired_payload != nullptr) heap_caps_free(retired_payload);
    return id;
}

void set_job_file(uint32_t id, const char *name) {
    portENTER_CRITICAL(&s_lock);
    coffee_job_file(id, name);
    portEXIT_CRITICAL(&s_lock);
}