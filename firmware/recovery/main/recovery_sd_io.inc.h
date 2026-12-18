// Synchronous ESP-IDF and journal operations used by the SD owner.
// There is one caller on the recovery main task.
extern int32_t coffee_recover_sd(uint8_t scratch[16384], int32_t *error,
                                 const char **detail);
_Static_assert(IMAGE_CHUNK_BYTES == 16384, "SD transfer size");
_Static_assert(sizeof(coffee_ota_journal_slots_t) == 714, "journal workspace");
_Static_assert(sizeof(esp_ota_handle_t) == sizeof(uint32_t), "OTA handle");

bool coffee_sd_directory(void) {
    return mkdir(OTA_DIRECTORY, 0775) == 0 || errno == EEXIST;
}

int32_t coffee_sd_load(coffee_ota_journal_slots_t *slots) {
    coffee_ota_journal_load_result_t info;
    if (!coffee_ota_journal_load_detailed(OTA_DIRECTORY "/journal.0",
                                          OTA_DIRECTORY "/journal.1",
                                          slots, &info)) return -1;
    return info.selected_slot;
}

void coffee_sd_loaded(const coffee_ota_record_t *record) {
    ESP_LOGI(TAG, "journal generation=%lu phase=%u transaction=%s",
             (unsigned long)record->generation, record->phase, record->transaction_id);
}

bool coffee_sd_persist(uint8_t slot, const coffee_ota_record_t *record) {
    const char *path = slot == 0 ? OTA_DIRECTORY "/journal.0" :
                                   OTA_DIRECTORY "/journal.1";
    if (slot <= 1 && coffee_ota_journal_write(path, record)) return true;
    ESP_LOGE(TAG, "journal write failed: slot=%u generation=%lu phase=%u errno=%d",
             slot, (unsigned long)record->generation, record->phase, errno);
    return false;
}

int32_t coffee_sd_state(void) {
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(s_main_partition, &state) != ESP_OK)
        return COFFEE_OTA_SLOT_UNKNOWN;
    switch (state) {
        case ESP_OTA_IMG_NEW: return COFFEE_OTA_SLOT_NEW;
        case ESP_OTA_IMG_PENDING_VERIFY: return COFFEE_OTA_SLOT_PENDING_VERIFY;
        case ESP_OTA_IMG_VALID: return COFFEE_OTA_SLOT_VALID;
        case ESP_OTA_IMG_INVALID: return COFFEE_OTA_SLOT_INVALID;
        case ESP_OTA_IMG_ABORTED: return COFFEE_OTA_SLOT_ABORTED;
        default: return COFFEE_OTA_SLOT_UNKNOWN;
    }
}

uint32_t coffee_sd_verified_size(void) {
    esp_partition_pos_t position = {
        .offset = s_main_partition->address,
        .size = s_main_partition->size,
    };
    esp_image_metadata_t metadata = {};
    return esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata) == ESP_OK ?
        metadata.image_len : 0;
}

bool coffee_sd_read(uint32_t offset, uint8_t *out, uint32_t size) {
    return esp_partition_read(s_main_partition, offset, out, size) == ESP_OK;
}

bool coffee_sd_begin(uint32_t size, esp_ota_handle_t *handle) {
    return esp_ota_begin(s_main_partition, size, handle) == ESP_OK;
}
bool coffee_sd_write(esp_ota_handle_t handle, const uint8_t *bytes, uint32_t size) {
    return esp_ota_write(handle, bytes, size) == ESP_OK;
}
void coffee_sd_abort(esp_ota_handle_t handle) { (void)esp_ota_abort(handle); }
bool coffee_sd_end(esp_ota_handle_t handle) { return esp_ota_end(handle) == ESP_OK; }
