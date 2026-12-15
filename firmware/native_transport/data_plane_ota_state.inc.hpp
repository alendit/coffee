

bool valid_ota_id(const char *value) {
    if (value == nullptr || strnlen(value, COFFEE_OTA_ID_BYTES) != 64) {
        return false;
    }
    for (size_t i = 0; i < 64; ++i) {
        if (!((value[i] >= '0' && value[i] <= '9') ||
              (value[i] >= 'a' && value[i] <= 'f'))) {
            return false;
        }
    }
    return true;
}

void record_ota_rebooting_frame(const char *transaction_id) {
    if (!valid_ota_id(transaction_id)) return;
    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(s_display_ota_rebooting_ack, sizeof(s_display_ota_rebooting_ack),
        transaction_id);
    portEXIT_CRITICAL(&s_lock);
}

bool ota_rebooting_frame_presented(const char *transaction_id) {
    if (!valid_ota_id(transaction_id)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool presented = coffee_ota_display::handoff_ack_matches(
        s_display_ota_rebooting_ack, transaction_id);
    portEXIT_CRITICAL(&s_lock);
    return presented;
}

void wait_for_ota_rebooting_frame(const char *transaction_id) {
    const TickType_t started = xTaskGetTickCount();
    const TickType_t timeout =
        pdMS_TO_TICKS(coffee_ota_display::kHandoffAckTimeoutMs);
    TickType_t interval = pdMS_TO_TICKS(20);
    if (interval == 0) interval = 1;
    for (;;) {
        if (!coffee_ota_display::handoff_wait_needed(
                ota_rebooting_frame_presented(transaction_id),
                static_cast<uint32_t>(xTaskGetTickCount() - started),
                static_cast<uint32_t>(timeout))) return;
        vTaskDelay(interval);
    }
}

void set_ota_state(uint8_t state, const char *error = nullptr) {
    portENTER_CRITICAL(&s_lock);
    s_ota_upload.state = state;
    if (error != nullptr) {
        coffee_text_copy(s_ota_upload.error, sizeof(s_ota_upload.error), error);
    } else {
        s_ota_upload.error[0] = '\0';
    }
    portEXIT_CRITICAL(&s_lock);
}

void ota_job_failed(uint32_t job_id, const char *message) {
    set_ota_state(kOtaFailed, message);
    set_job(job_id, 3, message);
}

bool hash_file(const char *path, uint32_t expected_size, char output[65]) {
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    uint8_t *buffer = static_cast<uint8_t *>(heap_caps_malloc(
        kOtaDmaBufferBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                            MALLOC_CAP_8BIT));
    size_t buffer_bytes = kOtaDmaBufferBytes;
    if (buffer == nullptr) {
        buffer = static_cast<uint8_t *>(heap_caps_malloc(
            COFFEE_NETWORK_BLOCK_BYTES,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        buffer_bytes = COFFEE_NETWORK_BLOCK_BYTES;
    }
    if (!buffer) { fclose(file); return false; }
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool ok = mbedtls_sha256_starts(&hash, 0) == 0;
    uint32_t total = 0;
    uint32_t next_yield = kStorageYieldIntervalBytes;
    while (ok) {
        size_t count = fread(buffer, 1, buffer_bytes, file);
        if (count != 0) {
            if (count > expected_size || total > expected_size - count ||
                mbedtls_sha256_update(&hash, buffer, count) != 0) {
                ok = false;
                break;
            }
            total += static_cast<uint32_t>(count);
            if (total >= next_yield) {
                storage_sample_stack();
                vTaskDelay(1);
                next_yield = total + kStorageYieldIntervalBytes;
            }
        }
        if (count < buffer_bytes) {
            if (ferror(file)) ok = false;
            break;
        }
    }
    uint8_t digest[32];
    if (ok && (total != expected_size ||
               mbedtls_sha256_finish(&hash, digest) != 0)) {
        ok = false;
    }
    mbedtls_sha256_free(&hash);
    heap_caps_free(buffer);
    fclose(file);
    storage_sample_stack();
    if (!ok) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    output[64] = '\0';
    return true;
}

void ota_upload_integrity_reset() {
    if (s_ota_upload_integrity_active) {
        mbedtls_sha256_free(&s_ota_upload_hash);
    }
    memset(&s_ota_upload_hash, 0, sizeof(s_ota_upload_hash));
    coffee_ota_release_scanner_init(&s_ota_upload_release_scanner);
    s_ota_upload_integrity_active = false;
}

bool ota_upload_integrity_begin() {
    ota_upload_integrity_reset();
    mbedtls_sha256_init(&s_ota_upload_hash);
    if (mbedtls_sha256_starts(&s_ota_upload_hash, 0) != 0) {
        mbedtls_sha256_free(&s_ota_upload_hash);
        return false;
    }
    coffee_ota_release_scanner_init(&s_ota_upload_release_scanner);
    s_ota_upload_integrity_active = true;
    return true;
}

bool ota_upload_integrity_update(const uint8_t *bytes, size_t length) {
    return s_ota_upload_integrity_active &&
        coffee_ota_release_scanner_update(&s_ota_upload_release_scanner,
                                          bytes, length) &&
        mbedtls_sha256_update(&s_ota_upload_hash, bytes, length) == 0;
}

bool ota_upload_integrity_finish(char sha256[65], char release_id[65],
                                 bool *release_id_found) {
    if (!s_ota_upload_integrity_active || sha256 == nullptr ||
        release_id == nullptr || release_id_found == nullptr) return false;
    uint8_t digest[32];
    bool ok = mbedtls_sha256_finish(&s_ota_upload_hash, digest) == 0;
    *release_id_found = coffee_ota_release_scanner_finish(
        &s_ota_upload_release_scanner, release_id);
    mbedtls_sha256_free(&s_ota_upload_hash);
    s_ota_upload_integrity_active = false;
    if (!ok) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        sha256[i * 2] = hex[digest[i] >> 4];
        sha256[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    sha256[64] = '\0';
    return true;
}

struct OtaImageFileReader {
    FILE *file;
    uint32_t bytes_read;
    uint32_t next_yield;
};

size_t read_ota_image_file(void *context, uint8_t *destination,
                           size_t requested_bytes) {
    if (context == nullptr || destination == nullptr) return 0;
    OtaImageFileReader *reader = static_cast<OtaImageFileReader *>(context);
    size_t count = fread(destination, 1, requested_bytes, reader->file);
    reader->bytes_read += static_cast<uint32_t>(count);
    if (reader->bytes_read >= reader->next_yield) {
        storage_sample_stack();
        vTaskDelay(1);
        reader->next_yield = reader->bytes_read + kStorageYieldIntervalBytes;
    }
    return count;
}

bool ota_file_release_id(const char *path, uint32_t image_bytes,
                         char release_id[65], StorageFiles &files) {
    FILE *file = fopen(path, "rb");
    if (file == nullptr) return false;
    OtaImageFileReader reader = {file, 0, kStorageYieldIntervalBytes};
    bool found = coffee_ota_find_release_id(read_ota_image_file, &reader,
                                            image_bytes, release_id,
                                            files.bytes, sizeof(files.bytes));
    fclose(file);
    return found;
}

bool sync_file(FILE *file) {
    return file != nullptr && fflush(file) == 0 && fsync(fileno(file)) == 0;
}

void ota_image_path(char *path, size_t capacity,
                    const coffee_ota_record_t *record,
                    coffee_ota_image_t image) {
    const char *suffix = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        "candidate" : "backup";
    {
        coffee_text_t output_text = coffee_text_begin(path, capacity);
        coffee_text_append(&output_text, "/sd/coffee-ota/");
        coffee_text_append(&output_text, record->transaction_id);
        coffee_text_append(&output_text, ".");
        coffee_text_append(&output_text, suffix);
    }
}

bool load_ota_record(coffee_ota_journal_load_result_t *result) {
    if (result == nullptr) return false;
    coffee_ota_record_t selected = {};
    if (!coffee_ota_journal_load_detailed(
            "/sd/coffee-ota/journal.0", "/sd/coffee-ota/journal.1",
            &selected, result)) {
        s_have_ota_record = false;
        return false;
    }
    s_ota_record = selected;
    s_ota_journal_slot = result->selected_slot;
    s_have_ota_record = true;
    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(s_ota_upload.transaction_id, sizeof(s_ota_upload.transaction_id),
        selected.transaction_id);
    coffee_text_copy(s_ota_upload.sha256, sizeof(s_ota_upload.sha256),
        selected.candidate_sha256);
    coffee_text_copy(s_ota_upload.release_id, sizeof(s_ota_upload.release_id),
        selected.candidate_release_id);
    coffee_text_copy(s_ota_upload.previous_release_id,
        sizeof(s_ota_upload.previous_release_id), selected.previous_release_id);
    s_ota_upload.size_bytes = selected.candidate_bytes;
    s_ota_upload.received_bytes = selected.candidate_bytes;
    s_ota_upload.journal_phase = selected.phase;
    s_ota_upload.journal_generation = selected.generation;
    s_ota_upload.state =
        selected.phase == COFFEE_OTA_PHASE_MAIN_CONFIRMED ||
        selected.phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED ?
        kOtaConfirmed : kOtaStaged;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

bool load_ota_record() {
    coffee_ota_journal_load_result_t diagnostic = {};
    return load_ota_record(&diagnostic);
}

coffee_usb_ota_poc_lookup_t usb_ota_poc_lookup_snapshot() {
    portENTER_CRITICAL(&s_lock);
    coffee_usb_ota_poc_lookup_t lookup = s_usb_ota_poc_status_lookup;
    portEXIT_CRITICAL(&s_lock);
    return lookup;
}

bool usb_ota_poc_blocks_legacy_ota() {
    portENTER_CRITICAL(&s_lock);
    const bool operation_pending = s_usb_ota_poc_operation_pending;
    portEXIT_CRITICAL(&s_lock);
    return operation_pending || usb_ota_poc_lookup_snapshot() !=
        COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
}

void publish_usb_ota_poc(
    coffee_usb_ota_poc_lookup_t lookup,
    const coffee_usb_ota_poc_record_t *record) {
    if (lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT && record != nullptr) {
        s_usb_ota_poc_record = *record;
    } else {
        memset(&s_usb_ota_poc_record, 0, sizeof(s_usb_ota_poc_record));
    }
    s_usb_ota_poc_lookup = lookup;
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_status_lookup = lookup;
    if (lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT && record != nullptr) {
        s_usb_ota_poc_status_record = *record;
    } else {
        memset(&s_usb_ota_poc_status_record, 0,
               sizeof(s_usb_ota_poc_status_record));
    }
    portEXIT_CRITICAL(&s_lock);
}

void publish_usb_ota_poc_diagnostics(
    const coffee_usb_ota_poc_diagnostics_t *diagnostics) {
    if (diagnostics == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_diagnostics = *diagnostics;
    portEXIT_CRITICAL(&s_lock);
}

void refresh_usb_ota_poc_main_health_diagnostic(uint64_t elapsed_us) {
    (void)coffee_usb_ota_poc_nvs_diagnostic_write("main_health_us", elapsed_us);
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_diagnostics.main_health_us = elapsed_us;
    s_usb_ota_poc_diagnostics.present_mask |= (uint8_t)(1U << 4U);
    portEXIT_CRITICAL(&s_lock);
}

bool ota_journal_files_present() {
    const char *paths[] = {
        "/sd/coffee-ota/journal.0",
        "/sd/coffee-ota/journal.1",
    };
    for (const char *path : paths) {
        struct stat info;
        if (stat(path, &info) == 0 || errno != ENOENT) return true;
    }
    return false;
}

bool persist_ota_record(void *context, const coffee_ota_record_t *record) {
    (void)context;
    if (record == nullptr || !coffee_ota_record_valid(record)) return false;
    uint8_t slot = s_ota_journal_slot ^ 1U;
    char path[96];
    {
        coffee_text_t output_text = coffee_text_begin(path, sizeof(path));
        coffee_text_append(&output_text, "/sd/coffee-ota/journal.");
        coffee_text_unsigned(&output_text, slot, 10, 0, 0);
    }
    if (!coffee_ota_journal_write(path, record)) {
        ESP_LOGE(kStorageLogTag, "journal write failed: slot=%u generation=%lu phase=%u errno=%d",
                 slot, (unsigned long)record->generation, record->phase, errno);
        return false;
    }
    s_ota_record = *record;
    s_ota_journal_slot = slot;
    s_have_ota_record = true;
    portENTER_CRITICAL(&s_lock);
    s_ota_upload.journal_phase = record->phase;
    s_ota_upload.journal_generation = record->generation;
    coffee_text_copy(s_ota_upload.previous_release_id,
        sizeof(s_ota_upload.previous_release_id), record->previous_release_id);
    portEXIT_CRITICAL(&s_lock);
    return true;
}

bool verify_ota_file(void *context, coffee_ota_image_t image,
                     const coffee_ota_record_t *record) {
    (void)context;
    char path[160], digest[65];
    storage_set_operation(image == COFFEE_OTA_IMAGE_CANDIDATE ?
                          "ota-verify-candidate" : "ota-verify-backup", true);
    ota_image_path(path, sizeof(path), record, image);
    uint32_t bytes = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_bytes : record->backup_bytes;
    const char *expected = image == COFFEE_OTA_IMAGE_CANDIDATE ?
        record->candidate_sha256 : record->backup_sha256;
    return hash_file(path, bytes, digest) && strcmp(digest, expected) == 0;
}

bool mark_running_image_valid(void *context) {
    (void)context;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == nullptr ||
        esp_ota_get_state_partition(running, &state) != ESP_OK) return false;
    if (state == ESP_OTA_IMG_VALID) return true;
    return state == ESP_OTA_IMG_PENDING_VERIFY &&
        esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
}

const coffee_ota_ops_t kMainOtaOps = {
    .persist = persist_ota_record,
    .verify_file = verify_ota_file,
};

const coffee_ota_ops_t kConfirmOtaOps = {
    .persist = persist_ota_record,
    .mark_running_valid = mark_running_image_valid,
};

bool enqueue_ota(OtaCommand *command) {
    if (s_ota_queue == nullptr || command == nullptr) return false;
    command->job_id = new_job(
        command->kind == kOtaCommandCandidateRestore ? 3 : 4, 1);
    if (xQueueSend(s_ota_queue, command, 0) != pdTRUE) {
        set_job(command->job_id, 3, "native OTA queue is full");
        return false;
    }
    return true;
}

bool enqueue_usb_ota_poc(OtaCommand *command) {
    if (s_ota_queue == nullptr || command == nullptr) return false;
    command->job_id = new_job(4, 1);
    if (command->job_id == 0) return false;
    portENTER_CRITICAL(&s_lock);
    const bool available = s_usb_ota_poc_inflight_job_id == 0;
    if (available) {
        s_usb_ota_poc_inflight_job_id = command->job_id;
        s_usb_ota_poc_inflight_job_state = 0;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!available) {
        set_job(command->job_id, 3, "USB POC storage command is already in flight");
        return false;
    }
    if (xQueueSend(s_ota_queue, command, pdMS_TO_TICKS(5000)) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        if (s_usb_ota_poc_inflight_job_id == command->job_id) {
            s_usb_ota_poc_inflight_job_id = 0;
            s_usb_ota_poc_inflight_job_state = 0;
        }
        portEXIT_CRITICAL(&s_lock);
        set_job(command->job_id, 3, "USB POC storage queue timed out");
        return false;
    }
    return true;
}

void complete_usb_ota_poc_command(uint32_t job_id, uint8_t state,
                                  const char *error = nullptr) {
    if (error == nullptr) set_job(job_id, state);
    else set_job(job_id, state, error);
    portENTER_CRITICAL(&s_lock);
    if (s_usb_ota_poc_inflight_job_id == job_id) {
        s_usb_ota_poc_inflight_job_state = state;
    }
    portEXIT_CRITICAL(&s_lock);
}

bool wait_usb_ota_poc_command(uint32_t job_id, uint32_t timeout_ms,
                              uint8_t *terminal_state) {
    const uint64_t deadline_us = now_us() +
        static_cast<uint64_t>(timeout_ms) * 1000ULL;
    bool timed_out = false;
    for (;;) {
        portENTER_CRITICAL(&s_lock);
        const bool matched = s_usb_ota_poc_inflight_job_id == job_id;
        const uint8_t state = matched ? s_usb_ota_poc_inflight_job_state : 0;
        if (matched && state != 0) {
            s_usb_ota_poc_inflight_job_id = 0;
            s_usb_ota_poc_inflight_job_state = 0;
            portEXIT_CRITICAL(&s_lock);
            if (terminal_state != nullptr) *terminal_state = state;
            return state == 2 && !timed_out;
        }
        portEXIT_CRITICAL(&s_lock);
        if (now_us() >= deadline_us) timed_out = true;
        // Even after timeout, settle the storage owner before the caller can
        // reuse or free the shared DMA buffer.
        vTaskDelay(1);
    }
}

void clear_usb_ota_poc_receive_admission(uint32_t lease) {
    uint8_t *buffer = nullptr;
    portENTER_CRITICAL(&s_lock);
    if (lease != 0 && lease == s_usb_ota_poc_receive_lease &&
        s_usb_ota_poc_receive_begin_pending &&
        !s_usb_ota_poc_receive_active) {
        buffer = s_usb_ota_poc_receive_buffer;
        s_usb_ota_poc_receive_buffer = nullptr;
        s_usb_ota_poc_receive_lease = 0;
        s_usb_ota_poc_receive_begin_pending = false;
        s_usb_ota_poc_operation_pending = false;
    }
    portEXIT_CRITICAL(&s_lock);
    if (buffer != nullptr) heap_caps_free(buffer);
}