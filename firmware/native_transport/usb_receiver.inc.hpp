// Called with no lock held. The Rust owner reserves the lease and job
// before delivery, so an immediately scheduled worker may finish first.
bool enqueue_usb_ota_poc(OtaCommand *command, uint8_t *block = nullptr) {
    if (s_ota_queue == nullptr) return false;
    command->job_id = new_job(4, 1);
    if (command->job_id == 0) return false;
    portENTER_CRITICAL(&s_lock);
    const bool admitted = coffee_receive_claim(command, block,
        s_usb_ota_poc_status_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT
            ? &s_usb_ota_poc_status_record : nullptr);
    portEXIT_CRITICAL(&s_lock);
    if (!admitted) {
        set_job(command->job_id, 3, "USB POC storage command is unavailable");
        return false;
    }
    if (xQueueSend(s_ota_queue, command, pdMS_TO_TICKS(5000)) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        coffee_receive_refused(command);
        portEXIT_CRITICAL(&s_lock);
        set_job(command->job_id, 3, "USB POC storage queue timed out");
        return false;
    }
    return true;
}

bool wait_usb_ota_poc_command(OtaCommand &command, uint32_t timeout_ms,
    uint64_t started = 0, coffee_usb_ota_poc_receive_stats_t *stats = nullptr,
    coffee_usb_ota_poc_record_t *record = nullptr) {
    const uint64_t deadline = now_us() + static_cast<uint64_t>(timeout_ms) * 1000ULL;
    bool timed_out = false;
    for (;;) {
        const auto now = now_us();
        portENTER_CRITICAL(&s_lock);
        const uint8_t state = coffee_receive_poll(&command, now - started, stats);
        if (state == 2) {
            command.expected_generation = s_usb_ota_poc_status_record.generation;
            if (record != nullptr) *record = s_usb_ota_poc_status_record;
        }
        portEXIT_CRITICAL(&s_lock);
        if (state != 0) return state == 2 && !timed_out;
        // A timeout never returns a live writer's block to the sender.
        if (now >= deadline) timed_out = true;
        vTaskDelay(1);
    }
}

const char *usb_ota_poc_receive_path(uint8_t slot) {
    if (slot == 0) return COFFEE_USB_OTA_POC_SLOT0_PATH;
    if (slot == 1) return COFFEE_USB_OTA_POC_SLOT1_PATH;
    return nullptr;
}

// The storage task is the sole caller of these platform operations.
// Each handle remains with the Rust worker through every failure path.
extern "C" void coffee_slot_lock(bool enter) {
    if (enter) { portENTER_CRITICAL(&s_lock); }
    else { portEXIT_CRITICAL(&s_lock); }
}

extern "C" uint64_t coffee_slot_clock() { return now_us(); }

extern "C" bool coffee_slot_storage(bool reserve) {
    if (reserve) return usb_ota_poc_reserve_storage();
    usb_ota_poc_release_storage();
    return true;
}

extern "C" bool coffee_slot_current(coffee_usb_ota_poc_record_t *record) {
    if (s_usb_ota_poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT) return false;
    *record = s_usb_ota_poc_record;
    return true;
}

extern "C" void coffee_slot_publish(const coffee_usb_ota_poc_record_t *record) {
    publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, record);
}

extern "C" void coffee_slot_free(uint8_t *block) { heap_caps_free(block); }

extern "C" void coffee_slot_remove(uint8_t slot) {
    const char *path = usb_ota_poc_receive_path(slot);
    if (path != nullptr) (void)remove(path);
}

extern "C" FILE *coffee_slot_open(uint8_t slot) {
    const char *path = usb_ota_poc_receive_path(slot);
    return path == nullptr ? nullptr : fopen(path, "wb");
}

extern "C" bool coffee_slot_unbuffered(FILE *file) {
    return setvbuf(file, nullptr, _IONBF, 0) == 0;
}

extern "C" bool coffee_slot_write(FILE *file, const uint8_t *data, uint32_t length) {
    return fwrite(data, 1, length, file) == length;
}

extern "C" bool coffee_slot_sync(FILE *file) { return sync_file(file); }
extern "C" bool coffee_slot_close(FILE *file) { return fclose(file) == 0; }

extern "C" bool coffee_slot_hash_begin() {
    mbedtls_sha256_init(&s_usb_ota_poc_receive_hash);
    return mbedtls_sha256_starts(&s_usb_ota_poc_receive_hash, 0) == 0;
}

extern "C" bool coffee_slot_hash_update(const uint8_t *data, uint32_t length) {
    return mbedtls_sha256_update(&s_usb_ota_poc_receive_hash, data, length) == 0;
}

extern "C" bool coffee_slot_hash_end(uint8_t *digest) {
    return mbedtls_sha256_finish(&s_usb_ota_poc_receive_hash, digest) == 0;
}

extern "C" void coffee_slot_hash_free() {
    mbedtls_sha256_free(&s_usb_ota_poc_receive_hash);
}

extern "C" void coffee_slot_job(uint32_t job, uint8_t state, const char *error) {
    set_job(job, state, error);
}

extern "C" void coffee_slot_receiving() {
    storage_set_operation("ota-poc-http-stream", false);
}

extern "C" const uint8_t *coffee_slot_prefix() { return s_ota_batch_buffer; }

extern "C" const esp_partition_t *coffee_slot_main(bool *valid) {
    const auto *running = esp_ota_get_running_partition();
    const auto *main = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == nullptr || main == nullptr || running->address != main->address ||
        esp_ota_get_state_partition(running, &state) != ESP_OK) return nullptr;
    *valid = state == ESP_OTA_IMG_VALID;
    return running;
}

extern "C" const char *coffee_slot_release_id() { return coffee_release_payload_id; }
extern "C" bool coffee_slot_absent() {
    return s_usb_ota_poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
}
extern "C" bool coffee_slot_legacy_open() { return s_ota_upload_file != nullptr; }
extern "C" void *coffee_slot_alloc(uint32_t length) {
    return heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" bool coffee_slot_read(const esp_partition_t *image, uint32_t offset,
                                 uint8_t *block, uint32_t length) {
    return esp_partition_read(image, offset, block, length) == ESP_OK;
}

extern "C" bool coffee_slot_select_recovery() {
    const auto *recovery = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
    return recovery != nullptr && esp_ota_set_boot_partition(recovery) == ESP_OK;
}

extern "C" void coffee_slot_restart(uint32_t delay_ms) {
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    esp_restart();
}

extern "C" void coffee_slot_yield() {
    storage_sample_stack();
    vTaskDelay(1);
}

extern "C" void coffee_slot_operation(const char *name) {
    storage_set_operation(name, true);
}
