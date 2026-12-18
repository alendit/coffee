// Called with no lock held. The Rust owner reserves the lease and job
// before delivery, so an immediately scheduled worker may finish first.
bool enqueue_usb_ota_poc(OtaCommand *command, uint8_t *block = nullptr) {
    if (s_ota_queue == nullptr) return false;
    command->job_id = new_job(4, 1);
    if (command->job_id == 0) return false;
    portENTER_CRITICAL(&s_lock);
    const bool admitted = coffee_receive_claim(command, block);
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
        const uint8_t state = coffee_receive_poll(&command, now - started, stats, record);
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

extern "C" const esp_partition_t *coffee_slot_main(uint8_t *code) {
    const auto *running = esp_ota_get_running_partition();
    const auto *main = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == nullptr || main == nullptr || running->address != main->address)
        return nullptr;
    if (esp_ota_get_state_partition(running, &state) != ESP_OK) *code = 0;
    else if (state == ESP_OTA_IMG_VALID) *code = 1;
    else if (state == ESP_OTA_IMG_PENDING_VERIFY) *code = 2;
    else *code = 3;
    return running;
}

extern "C" void coffee_slot_health() {
    refresh_usb_ota_poc_main_health_diagnostic(coffee_usb_ota_poc_main_boot_elapsed_us());
}
extern "C" bool coffee_slot_mark_valid() {
    return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
}
extern "C" const char *coffee_slot_release_id() { return coffee_release_payload_id; }
extern "C" bool coffee_stage_directory() {
    return mkdir("/sd/coffee-ota", 0775) == 0 || errno == EEXIST;
}
extern "C" int32_t coffee_stage_size(const char *path, uint32_t *size) {
    struct stat info;
    if (stat(path, &info) != 0) return errno == ENOENT ? 0 : -1;
    *size = static_cast<uint64_t>(info.st_size) <= UINT32_MAX ?
        static_cast<uint32_t>(info.st_size) : UINT32_MAX;
    return 1;
}
extern "C" FILE *coffee_stage_reader(const char *path) { return fopen(path, "rb"); }
extern "C" int32_t coffee_stage_read(FILE *file, uint8_t *data, uint32_t length) {
    const auto count = fread(data, 1, length, file);
    if (count < length && ferror(file)) return -1;
    return static_cast<int32_t>(count);
}
extern "C" FILE *coffee_stage_open(const char *path) { return fopen(path, "wb"); }
extern "C" void coffee_stage_discard(const char *path) { (void)remove(path); }
extern "C" bool coffee_stage_rename(const char *path, const char *target) {
    return rename(path, target) == 0;
}
extern "C" void *coffee_stage_dma(uint32_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
}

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

extern "C" void coffee_slot_operation(const char *name, bool active) {
    storage_set_operation(name, active);
}

// The C reader returns a validated slot index. The Rust worker keeps both
// records in the same exclusive arena through readback and publication.
static_assert(sizeof(coffee_ota_journal_load_result_t) == 32 &&
              offsetof(coffee_ota_journal_load_result_t, selected_slot) == 28 &&
              alignof(coffee_ota_journal_load_result_t) == 4, "journal diagnostic layout");
static_assert(sizeof(coffee_ota_journal_slots_t) == 714, "journal wire records");

extern "C" bool coffee_stage_load(const char *first, const char *second,
        coffee_ota_journal_slots_t *slots, coffee_ota_journal_load_result_t *diag) {
    return coffee_ota_journal_load_detailed(first, second, slots, diag);
}
extern "C" bool coffee_stage_save(const char *path, const coffee_ota_record_t *record) {
    return coffee_ota_journal_write(path, record);
}
extern "C" void coffee_stage_describe(const coffee_ota_journal_load_result_t *diag,
                                      char *message) {
    const auto minimum = storage_sample_stack();
    const auto heap = internal_heap_sample();
    coffee_ota_journal_format_load_error(diag, minimum, heap.free_bytes,
                                        heap.largest_block, message, 96);
}
extern "C" void coffee_stage_panic(const char *transaction, const char *release) {
    coffee_panic_record_set_candidate(transaction, release);
}
extern "C" uint64_t coffee_stage_activity() {
    portENTER_CRITICAL(&s_lock);
    const auto activity = s_last_uart_activity_us;
    portEXIT_CRITICAL(&s_lock);
    return activity;
}
extern "C" void coffee_stage_log(bool open) {
    if (open) open_current_log();
    else if (s_log_file != nullptr) {
        flush_log();
        fclose(s_log_file);
        s_log_file = nullptr;
    }
}
extern "C" const esp_partition_t *coffee_stage_running() {
    return esp_ota_get_running_partition();
}
extern "C" const esp_partition_t *coffee_stage_layout() {
    const auto *running = esp_ota_get_running_partition();
    const auto *main = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    const auto *recovery = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
    return running && main && recovery && running->address == main->address &&
           main->size == COFFEE_OTA_MAIN_SLOT_BYTES ? running : nullptr;
}
extern "C" uint32_t coffee_stage_verify(const esp_partition_t *running,
                                         uint32_t *scratch) {
    static_assert(sizeof(esp_image_metadata_t) <= 96 * sizeof(uint32_t) &&
                  alignof(esp_image_metadata_t) <= alignof(uint32_t), "image metadata");
    esp_partition_pos_t position = {};
    position.offset = running->address;
    position.size = running->size;
    auto *metadata = new (scratch) esp_image_metadata_t{};
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, metadata) != ESP_OK ||
        metadata->image_len > running->size) return 0;
    return metadata->image_len;
}
extern "C" uint8_t coffee_stage_state(const esp_partition_t *running) {
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const auto result = esp_ota_get_state_partition(running, &state);
    if (result == ESP_ERR_NOT_FOUND) return 4;
    if (result != ESP_OK) return 0;
    if (state == ESP_OTA_IMG_VALID) return 1;
    return state == ESP_OTA_IMG_PENDING_VERIFY ? 2 : 3;
}
extern "C" void coffee_stage_wait(uint32_t ms) {
    auto ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks ? ticks : 1);
}
