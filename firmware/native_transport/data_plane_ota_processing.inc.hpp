bool activation_uart_idle(uint64_t *last_activity) {
    if (last_activity == nullptr) return false;
    uint64_t last = 0;
    portENTER_CRITICAL(&s_lock);
    last = s_last_uart_activity_us;
    portEXIT_CRITICAL(&s_lock);
    uint64_t now = now_us();
    if (now < last || now - last < 30000000ULL) return false;
    *last_activity = last;
    return true;
}

bool activation_uart_unchanged(uint64_t expected) {
    portENTER_CRITICAL(&s_lock);
    uint64_t actual = s_last_uart_activity_us;
    portEXIT_CRITICAL(&s_lock);
    return actual == expected;
}

__attribute__((noinline))
bool copy_active_main_to_backup(const esp_partition_t *running,
                                uint32_t image_bytes, uint64_t idle_since,
                                FILE *backup, char backup_digest[65],
                                char error[64]) {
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
    if (buffer == nullptr) {
        coffee_text_copy(error, 64, "cannot allocate SD backup copy buffer");
        return false;
    }

    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool copied = mbedtls_sha256_starts(&hash, 0) == 0;
    if (!copied) coffee_text_copy(error, 64,
        "cannot initialize main-to-SD backup hash");
    uint32_t offset = 0;
    uint32_t next_yield = kStorageYieldIntervalBytes;
    while (copied && offset < image_bytes) {
        if (!activation_uart_unchanged(idle_since)) {
            copied = false;
            coffee_text_copy(error, 64, "UART activity canceled firmware activation");
            break;
        }
        size_t length = image_bytes - offset < buffer_bytes ?
            image_bytes - offset : buffer_bytes;
        if (esp_partition_read(running, offset, buffer, length) != ESP_OK ||
            fwrite(buffer, 1, length, backup) != length ||
            mbedtls_sha256_update(&hash, buffer, length) != 0) {
            copied = false;
            coffee_text_copy(error, 64, "main-to-SD backup copy failed");
            break;
        }
        offset += static_cast<uint32_t>(length);
        if (offset >= next_yield) {
            storage_sample_stack();
            vTaskDelay(1);
            next_yield = offset + kStorageYieldIntervalBytes;
        }
    }

    uint8_t digest[32] = {};
    if (copied && mbedtls_sha256_finish(&hash, digest) != 0) {
        copied = false;
        coffee_text_copy(error, 64, "main-to-SD backup digest failed");
    }
    mbedtls_sha256_free(&hash);
    heap_caps_free(buffer);
    if (!copied) return false;

    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        backup_digest[i * 2] = hex[digest[i] >> 4];
        backup_digest[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    backup_digest[64] = '\0';
    return true;
}

void make_ota_path(char *path, size_t capacity, const char *transaction_id,
                   const char *suffix);

bool ota_backup_matches_candidate(const char *transaction_id,
                                  uint32_t candidate_bytes,
                                  const char *candidate_sha,
                                  const char *candidate_release) {
    if (!load_ota_record() ||
        strcmp(s_ota_record.transaction_id, transaction_id) != 0 ||
        s_ota_record.phase != COFFEE_OTA_PHASE_BACKUP_VERIFIED ||
        s_ota_record.candidate_bytes != candidate_bytes ||
        strcmp(s_ota_record.candidate_sha256, candidate_sha) != 0 ||
        strcmp(s_ota_record.candidate_release_id, candidate_release) != 0) {
        return false;
    }
    // The caller already rehashed this candidate. Only the retained backup
    // needs a second-path check before reuse.
    return verify_ota_file(nullptr, COFFEE_OTA_IMAGE_BACKUP, &s_ota_record);
}

bool backup_running_main(const OtaCommand &command,
                         coffee_ota_record_t *record,
                         char error[64]) {
    char transaction_id[65], candidate_sha[65], candidate_release[65];
    uint32_t candidate_bytes = 0;
    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(transaction_id, sizeof(transaction_id),
        s_ota_upload.transaction_id);
    coffee_text_copy(candidate_sha, sizeof(candidate_sha), s_ota_upload.sha256);
    coffee_text_copy(candidate_release, sizeof(candidate_release),
        s_ota_upload.release_id);
    candidate_bytes = s_ota_upload.size_bytes;
    portEXIT_CRITICAL(&s_lock);
    if (strcmp(transaction_id, command.transaction_id) != 0 ||
        !valid_ota_id(candidate_release) || !valid_ota_id(candidate_sha)) {
        coffee_text_copy(error, 64, "staged transaction identity changed");
        return false;
    }
    uint64_t idle_since = 0;
    if (!command.machine_off || !activation_uart_idle(&idle_since)) {
        coffee_text_copy(error, 64,
            "activation requires machine off and 30 s UART idle");
        return false;
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *main = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    const esp_partition_t *recovery = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
    if (running == nullptr || main == nullptr || recovery == nullptr ||
        running->address != main->address ||
        main->size != COFFEE_OTA_MAIN_SLOT_BYTES) {
        coffee_text_copy(error, 64, "current app does not match OTA main slot");
        return false;
    }

    char candidate_path[160], backup_path[160], backup_temp[168];
    make_ota_path(candidate_path, sizeof(candidate_path),
                  transaction_id, "candidate");
    make_ota_path(backup_path, sizeof(backup_path),
                  transaction_id, "backup");
    {
        coffee_text_t output_text = coffee_text_begin(backup_temp, sizeof(backup_temp));
        coffee_text_append(&output_text, backup_path);
        coffee_text_append(&output_text, ".tmp");
    }
    char candidate_digest[65];
    storage_set_operation("ota-verify-candidate", true);
    if (!hash_file(candidate_path, candidate_bytes, candidate_digest) ||
        strcmp(candidate_digest, candidate_sha) != 0) {
        coffee_text_copy(error, 64, "staged candidate failed identity verification");
        return false;
    }

    // A durable journal for the same identity means a prior activation attempt
    // stopped before reboot. Keep its complete backup immutable and retry only
    // the final boot selection after checking the backup.
    bool has_matching_backup = ota_backup_matches_candidate(
        transaction_id, candidate_bytes, candidate_sha, candidate_release);
    esp_ota_img_states_t running_state = ESP_OTA_IMG_UNDEFINED;
    esp_err_t running_state_result =
        esp_ota_get_state_partition(running, &running_state);
    coffee_ota_state_lookup_t running_lookup = coffee_ota_classify_state_lookup(
        static_cast<int>(running_state_result), static_cast<int>(ESP_OK),
        static_cast<int>(ESP_ERR_NOT_FOUND));
    if (running_lookup == COFFEE_OTA_STATE_LOOKUP_ERROR) {
        coffee_text_copy(error, 64, "cannot inspect current main image state");
        return false;
    }
    if (running_lookup == COFFEE_OTA_STATE_LOOKUP_ABSENT) {
        const coffee_ota_record_t *record =
            s_have_ota_record ? &s_ota_record : nullptr;
        if (coffee_ota_untracked_boot_decision(
                ota_journal_files_present(), record) !=
            COFFEE_OTA_UNTRACKED_BOOT_NOOP) {
            coffee_text_copy(error, 64,
                "OTA journal requires boot verification but otadata is absent");
            return false;
        }
    } else if (running_state == ESP_OTA_IMG_PENDING_VERIFY) {
        coffee_text_copy(error, 64, "current main image is still pending verification");
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(s_ota_upload.transaction_id, sizeof(s_ota_upload.transaction_id),
        transaction_id);
    coffee_text_copy(s_ota_upload.sha256, sizeof(s_ota_upload.sha256), candidate_sha);
    coffee_text_copy(s_ota_upload.release_id, sizeof(s_ota_upload.release_id),
        candidate_release);
    s_ota_upload.size_bytes = candidate_bytes;
    s_ota_upload.received_bytes = candidate_bytes;
    s_ota_upload.state = kOtaActivating;
    portEXIT_CRITICAL(&s_lock);

    if (!has_matching_backup) {
        struct stat existing_backup;
        if (stat(backup_path, &existing_backup) == 0) {
            coffee_text_copy(error, 64, "immutable backup path already exists");
            return false;
        }
        esp_partition_pos_t position = {
            .offset = running->address,
            .size = running->size,
        };
        esp_image_metadata_t metadata = {};
        if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata) != ESP_OK ||
            metadata.image_len == 0 || metadata.image_len > running->size) {
            coffee_text_copy(error, 64, "current main image failed verification");
            return false;
        }
        storage_set_operation("ota-backup-copy", true);
        if (s_log_file != nullptr) {
            flush_log();
            fclose(s_log_file);
            s_log_file = nullptr;
        }
        remove(backup_temp);
        FILE *backup = fopen(backup_temp, "wb");
        if (backup == nullptr) {
            coffee_text_copy(error, 64, "cannot create durable SD backup");
            open_current_log();
            return false;
        }
        char backup_digest[65] = {};
        bool copied = copy_active_main_to_backup(
            running, metadata.image_len, idle_since, backup, backup_digest,
            error);
        storage_set_operation("ota-backup-sync", true);
        if (!sync_file(backup)) {
            copied = false;
            if (error[0] == '\0') {
                coffee_text_copy(error, 64, "main-to-SD backup did not become durable");
            }
        }
        if (fclose(backup) != 0) {
            copied = false;
            if (error[0] == '\0') {
                coffee_text_copy(error, 64, "main-to-SD backup close failed");
            }
        }
        if (!copied || !activation_uart_unchanged(idle_since)) {
            remove(backup_temp);
            if (error[0] == '\0') {
                coffee_text_copy(error, 64,
                    "UART activity canceled firmware activation");
            }
            open_current_log();
            return false;
        }
        if (rename(backup_temp, backup_path) != 0) {
            remove(backup_temp);
            coffee_text_copy(error, 64, "verified backup could not be committed");
            open_current_log();
            return false;
        }

        storage_set_operation("ota-journal-backup", true);
        if (!coffee_ota_record_init(
                record, transaction_id, coffee_release_payload_id,
                candidate_release, candidate_bytes, candidate_sha)) {
            coffee_text_copy(error, 64, "OTA identities could not be journaled");
            open_current_log();
            return false;
        }
        if (s_have_ota_record) {
            record->generation = s_ota_record.generation + 1U;
            if (record->generation == 0) record->generation = 1;
            coffee_ota_record_seal(record);
        }
        if (!coffee_ota_record_set_backup(
                record, metadata.image_len, backup_digest,
                &kMainOtaOps, nullptr)) {
            coffee_text_copy(error, 64,
                "backup verification or durable journal failed");
            open_current_log();
            return false;
        }
    } else {
        *record = s_ota_record;
    }

    if (!activation_uart_unchanged(idle_since)) {
        coffee_text_copy(error, 64, "UART activity canceled firmware activation");
        open_current_log();
        return false;
    }
    storage_set_operation("ota-select-recovery", true);
    if (esp_ota_set_boot_partition(recovery) != ESP_OK) {
        coffee_text_copy(error, 64, "recovery boot selection failed");
        open_current_log();
        return false;
    }
    return true;
}

bool usb_ota_poc_legacy_work_active() {
    portENTER_CRITICAL(&s_lock);
    const uint8_t state = s_ota_upload.state;
    const bool active = s_usb_ota_poc_storage_active ||
        s_ota_restore_or_begin_pending || s_ota_batch_in_use ||
        state == kOtaQueued || state == kOtaReceiving ||
        state == kOtaVerifying || state == kOtaActivating ||
        state == kOtaRebooting;
    portEXIT_CRITICAL(&s_lock);
    if (active) return true;
    if (!brew_asset_take()) return true;
    const bool brew_writer_active = s_brew_asset_active ||
        s_brew_asset_file != nullptr;
    xSemaphoreGive(s_brew_asset_mutex);
    return brew_writer_active;
}

bool usb_ota_poc_storage_is_reserved() {
    portENTER_CRITICAL(&s_lock);
    const bool reserved = s_usb_ota_poc_storage_active;
    portEXIT_CRITICAL(&s_lock);
    return reserved;
}

bool usb_ota_poc_reserve_storage() {
    if (!brew_asset_take()) return false;
    const bool brew_writer_active = s_brew_asset_active ||
        s_brew_asset_file != nullptr;
    portENTER_CRITICAL(&s_lock);
    const uint8_t state = s_ota_upload.state;
    const bool legacy_work_active = s_usb_ota_poc_storage_active ||
        s_ota_restore_or_begin_pending || s_ota_batch_in_use ||
        state == kOtaQueued || state == kOtaReceiving ||
        state == kOtaVerifying || state == kOtaActivating ||
        state == kOtaRebooting;
    const bool reserve = !brew_writer_active && !legacy_work_active &&
        s_ota_upload_file == nullptr;
    if (reserve) s_usb_ota_poc_storage_active = true;
    portEXIT_CRITICAL(&s_lock);
    xSemaphoreGive(s_brew_asset_mutex);
    return reserve;
}

void usb_ota_poc_release_storage() {
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_storage_active = false;
    portEXIT_CRITICAL(&s_lock);
}

class UsbOtaPocFatReservation {
 public:
    bool acquire() {
        acquired_ = usb_ota_poc_reserve_storage();
        return acquired_;
    }

    ~UsbOtaPocFatReservation() {
        if (!acquired_) return;
        usb_ota_poc_release_storage();
    }

    UsbOtaPocFatReservation() = default;
    UsbOtaPocFatReservation(const UsbOtaPocFatReservation &) = delete;
    UsbOtaPocFatReservation &operator=(const UsbOtaPocFatReservation &) = delete;

 private:
    bool acquired_ = false;
};

void usb_ota_poc_finish_job(uint32_t job_id, const char *error = nullptr) {
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_operation_pending = false;
    portEXIT_CRITICAL(&s_lock);
    if (error == nullptr) set_job(job_id, 2);
    else set_job(job_id, 3, error);
}

bool usb_ota_poc_idempotent_provision(const OtaCommand &command) {
    return s_usb_ota_poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT &&
        s_usb_ota_poc_record.slots[s_usb_ota_poc_record.good_slot].size_bytes ==
            command.size_bytes &&
        strcmp(s_usb_ota_poc_record.slots[
                   s_usb_ota_poc_record.good_slot].sha256,
               command.sha256) == 0 &&
        strcmp(s_usb_ota_poc_record.slots[
                   s_usb_ota_poc_record.good_slot].release_id,
               command.release_id) == 0;
}

bool usb_ota_poc_partition_is_confirmed_main(
    const char *expected_release_id, const esp_partition_t **running_out) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *main = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == nullptr || main == nullptr ||
        running->address != main->address ||
        !coffee_usb_ota_poc_runtime_release_matches(
            expected_release_id, coffee_release_payload_id) ||
        esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_VALID) return false;
    if (running_out != nullptr) *running_out = running;
    return true;
}

bool usb_ota_poc_select_recovery(void *context) {
    (void)context;
    const esp_partition_t *recovery = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
    return recovery != nullptr &&
        esp_ota_set_boot_partition(recovery) == ESP_OK;
}

void process_usb_ota_poc_provision(const OtaCommand &command,
                                   bool mounted) {
    storage_set_operation("usb-poc-provision", true);
    if (!mounted) {
        usb_ota_poc_finish_job(command.job_id, "SD storage is unavailable");
        return;
    }
    if (usb_ota_poc_idempotent_provision(command)) {
        usb_ota_poc_finish_job(command.job_id);
        return;
    }
    if (s_usb_ota_poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_ABSENT) {
        usb_ota_poc_finish_job(command.job_id,
                               "USB OTA POC is already provisioned or unavailable");
        return;
    }
    UsbOtaPocFatReservation reservation;
    if (!reservation.acquire()) {
        usb_ota_poc_finish_job(command.job_id,
                               "legacy OTA or brew asset writer is active");
        return;
    }
    const esp_partition_t *running = nullptr;
    if (!usb_ota_poc_partition_is_confirmed_main(command.release_id,
                                                  &running)) {
        usb_ota_poc_finish_job(command.job_id,
                               "provisioning requires the confirmed matching main image");
        return;
    }

    uint8_t *buffer = static_cast<uint8_t *>(heap_caps_malloc(
        16U * 1024U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buffer == nullptr) {
        usb_ota_poc_finish_job(command.job_id,
                               "PSRAM copy buffer unavailable");
        return;
    }
    FILE *file = fopen(COFFEE_USB_OTA_POC_SLOT0_PATH, "wb");
    if (file == nullptr) {
        heap_caps_free(buffer);
        usb_ota_poc_finish_job(command.job_id,
                               "cannot create USB OTA POC slot 0");
        return;
    }
    (void)setvbuf(file, nullptr, _IONBF, 0);
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    bool ok = mbedtls_sha256_starts(&hash, 0) == 0;
    uint32_t offset = 0;
    uint32_t next_yield = kStorageYieldIntervalBytes;
    while (ok && offset < command.size_bytes) {
        const size_t count = command.size_bytes - offset < 16U * 1024U ?
            command.size_bytes - offset : 16U * 1024U;
        if (esp_partition_read(running, offset, buffer, count) != ESP_OK ||
            fwrite(buffer, 1, count, file) != count ||
            mbedtls_sha256_update(&hash, buffer, count) != 0) {
            ok = false;
            break;
        }
        offset += static_cast<uint32_t>(count);
        if (offset >= next_yield) {
            storage_sample_stack();
            vTaskDelay(1);
            next_yield = offset + kStorageYieldIntervalBytes;
        }
    }
    uint8_t digest[32] = {};
    char actual_sha256[65] = {};
    static const char hex[] = "0123456789abcdef";
    if (ok && mbedtls_sha256_finish(&hash, digest) != 0) ok = false;
    mbedtls_sha256_free(&hash);
    for (size_t i = 0; ok && i < sizeof(digest); ++i) {
        actual_sha256[i * 2U] = hex[digest[i] >> 4U];
        actual_sha256[i * 2U + 1U] = hex[digest[i] & 0x0fU];
    }
    actual_sha256[64] = '\0';
    if (ok && (strcmp(actual_sha256, command.sha256) != 0 ||
               !sync_file(file))) ok = false;
    if (fclose(file) != 0) ok = false;
    heap_caps_free(buffer);
    if (!ok) {
        usb_ota_poc_finish_job(command.job_id,
                               "running main copy/hash/sync failed");
        return;
    }

    coffee_usb_ota_poc_record_t record = {};
    if (!coffee_usb_ota_poc_record_init(&record, command.size_bytes,
                                        actual_sha256, command.release_id) ||
        !coffee_usb_ota_poc_nvs_persist(&record)) {
        usb_ota_poc_finish_job(command.job_id,
                               "USB OTA POC provision record commit failed");
        return;
    }
    publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &record);
    usb_ota_poc_finish_job(command.job_id);
}

void process_usb_ota_poc_activate(const OtaCommand &command,
                                  bool mounted) {
    storage_set_operation("usb-poc-activate", true);
    if (!mounted || !command.machine_off || s_ota_upload_file != nullptr ||
        usb_ota_poc_legacy_work_active() ||
        s_usb_ota_poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        s_usb_ota_poc_record.state != COFFEE_USB_OTA_POC_READY) {
        usb_ota_poc_finish_job(command.job_id,
                               "USB OTA POC is not ready for activation");
        return;
    }
    if (!coffee_usb_ota_poc_candidate_matches(&s_usb_ota_poc_record,
            command.expected_generation, command.poc_target_slot,
            command.size_bytes, command.sha256, command.release_id)) {
        usb_ota_poc_finish_job(command.job_id,
                               "dual-slot activation candidate changed");
        return;
    }
    const coffee_usb_ota_poc_slot_t *good =
        &s_usb_ota_poc_record.slots[s_usb_ota_poc_record.good_slot];
    if (!usb_ota_poc_partition_is_confirmed_main(good->release_id, nullptr)) {
        usb_ota_poc_finish_job(command.job_id,
                               "running image does not match the known-good slot");
        return;
    }
    if (!coffee_usb_ota_poc_activate_from_main(
            &s_usb_ota_poc_record, coffee_release_payload_id,
            usb_ota_poc_select_recovery, nullptr)) {
        usb_ota_poc_finish_job(command.job_id,
                               "recovery boot selection failed");
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_operation_pending = false;
    portEXIT_CRITICAL(&s_lock);
    set_job(command.job_id, 2);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

const char *usb_ota_poc_receive_path(uint8_t slot) {
    if (slot == 0) return COFFEE_USB_OTA_POC_SLOT0_PATH;
    if (slot == 1) return COFFEE_USB_OTA_POC_SLOT1_PATH;
    return nullptr;
}

bool usb_ota_poc_receive_lease_matches(uint32_t lease) {
    portENTER_CRITICAL(&s_lock);
    const bool matches = lease != 0 && lease == s_usb_ota_poc_receive_lease &&
        s_usb_ota_poc_receive_buffer != nullptr;
    portEXIT_CRITICAL(&s_lock);
    return matches;
}

void usb_ota_poc_receive_cleanup(uint32_t lease, bool remove_partial,
                                 bool release_storage) {
    if (!usb_ota_poc_receive_lease_matches(lease)) return;
    if (s_usb_ota_poc_receive_file != nullptr) {
        (void)fclose(s_usb_ota_poc_receive_file);
        s_usb_ota_poc_receive_file = nullptr;
    }
    if (s_usb_ota_poc_receive_hash_active) {
        mbedtls_sha256_free(&s_usb_ota_poc_receive_hash);
        s_usb_ota_poc_receive_hash_active = false;
    }
    if (remove_partial) {
        const char *path = usb_ota_poc_receive_path(s_usb_ota_poc_target_slot);
        if (path != nullptr) (void)remove(path);
    }
    uint8_t *buffer = s_usb_ota_poc_receive_buffer;
    heap_caps_free(buffer);
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_receive_buffer = nullptr;
    s_usb_ota_poc_receive_lease = 0;
    s_usb_ota_poc_receive_begin_pending = false;
    s_usb_ota_poc_receive_active = false;
    s_usb_ota_poc_receive_failed = false;
    s_usb_ota_poc_http_receive = false;
    s_usb_ota_poc_received_bytes = 0;
    s_usb_ota_poc_http_durable_bytes = 0;
    s_usb_ota_poc_write_total_us = 0;
    s_usb_ota_poc_fwrite_us = 0;
    s_usb_ota_poc_sha_update_us = 0;
    s_usb_ota_poc_storage_wait_us = 0;
    s_usb_ota_poc_finish_us = 0;
    s_usb_ota_poc_sync_us = 0;
    s_usb_ota_poc_target_slot = 0;
    memset(&s_usb_ota_poc_upload, 0, sizeof(s_usb_ota_poc_upload));
    if (s_usb_ota_poc_inflight_job_id == 0) {
        s_usb_ota_poc_inflight_job_state = 0;
    }
    portEXIT_CRITICAL(&s_lock);
    if (release_storage) usb_ota_poc_release_storage();
}

void fail_usb_ota_poc_receive_begin(const OtaCommand &command,
                                    const char *message,
                                    bool reserved_storage,
                                    bool remove_partial = false) {
    usb_ota_poc_receive_cleanup(command.poc_lease, remove_partial,
                                reserved_storage);
    complete_usb_ota_poc_command(command.job_id, 3, message);
}

void process_usb_ota_poc_receive_begin(const OtaCommand &command,
                                       bool mounted) {
    if (!mounted || command.size_bytes == 0 ||
        command.size_bytes > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES ||
        command.poc_buffer == nullptr ||
        command.poc_buffer != s_usb_ota_poc_receive_buffer ||
        command.poc_lease != s_usb_ota_poc_receive_lease ||
        !s_usb_ota_poc_receive_begin_pending ||
        !valid_ota_id(command.sha256) || !valid_ota_id(command.release_id) ||
        s_usb_ota_poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        (s_usb_ota_poc_record.state != COFFEE_USB_OTA_POC_GOOD &&
         s_usb_ota_poc_record.state != COFFEE_USB_OTA_POC_READY)) {
        fail_usb_ota_poc_receive_begin(
            command, "USB POC receive admission changed", false);
        return;
    }
    if (!usb_ota_poc_reserve_storage()) {
        fail_usb_ota_poc_receive_begin(
            command, "SD writer or legacy OTA is active", false);
        return;
    }
    // Keep the previous completed receipt available until a new receive is
    // actually admitted; cleanup must not erase the result just finalized.
    memset(&s_usb_ota_poc_last_receive_stats, 0,
           sizeof(s_usb_ota_poc_last_receive_stats));
    coffee_usb_ota_poc_record_t next = s_usb_ota_poc_record;
    coffee_usb_ota_poc_upload_t upload = {};
    uint8_t target = 0;
    if (!coffee_usb_ota_poc_begin_upload(
            &next, command.size_bytes, command.sha256, command.release_id,
            command.fail_candidate_boot, &upload)) {
        fail_usb_ota_poc_receive_begin(
            command, "USB POC state cannot admit a fresh receive", true);
        return;
    }
    target = upload.target_slot;
    // Clearing the candidate authority to GOOD is durable before the
    // alternate fixed slot is opened with wb.
    if (!coffee_usb_ota_poc_nvs_persist(&next)) {
        fail_usb_ota_poc_receive_begin(
            command, "cannot durably clear candidate before receive", true);
        return;
    }
    publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &next);
    s_usb_ota_poc_target_slot = target;
    const char *path = usb_ota_poc_receive_path(target);
    if (path == nullptr) {
        fail_usb_ota_poc_receive_begin(
            command, "invalid USB POC target slot", true);
        return;
    }
    s_usb_ota_poc_receive_file = fopen(path, "wb");
    if (s_usb_ota_poc_receive_file == nullptr) {
        fail_usb_ota_poc_receive_begin(
            command, "cannot open alternate USB POC slot", true, true);
        return;
    }
    if (setvbuf(s_usb_ota_poc_receive_file, nullptr, _IONBF, 0) != 0) {
        fail_usb_ota_poc_receive_begin(
            command, "cannot configure USB POC slot writer", true, true);
        return;
    }
    mbedtls_sha256_init(&s_usb_ota_poc_receive_hash);
    if (mbedtls_sha256_starts(&s_usb_ota_poc_receive_hash, 0) != 0) {
        fail_usb_ota_poc_receive_begin(
            command, "cannot initialize USB POC streaming hash", true, true);
        return;
    }
    s_usb_ota_poc_receive_hash_active = true;
    s_usb_ota_poc_upload = upload;
    s_usb_ota_poc_received_bytes = 0;
    s_usb_ota_poc_write_total_us = 0;
    s_usb_ota_poc_sync_us = 0;
    s_usb_ota_poc_receive_failed = false;
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_receive_begin_pending = false;
    s_usb_ota_poc_receive_active = true;
    s_usb_ota_poc_http_receive = command.poc_http;
    s_usb_ota_poc_http_durable_bytes = 0;
    portEXIT_CRITICAL(&s_lock);
    complete_usb_ota_poc_command(command.job_id, 2);
}

// USB and HTTP feed the same DMA-safe slot writer and incremental image hash.
__attribute__((noinline))
const char *write_usb_ota_poc_block(uint32_t lease, const uint8_t *buffer,
                                    uint32_t length, uint32_t offset) {
    if (!s_usb_ota_poc_receive_active || s_usb_ota_poc_receive_failed ||
        lease != s_usb_ota_poc_receive_lease ||
        buffer != s_usb_ota_poc_receive_buffer ||
        length == 0 || length > COFFEE_USB_OTA_POC_BLOCK_BYTES ||
        s_usb_ota_poc_receive_file == nullptr ||
        !s_usb_ota_poc_receive_hash_active ||
        offset != s_usb_ota_poc_received_bytes ||
        s_usb_ota_poc_received_bytes >
            s_usb_ota_poc_upload.expected_size_bytes ||
        length > s_usb_ota_poc_upload.expected_size_bytes -
                 s_usb_ota_poc_received_bytes) {
        return "stale or out-of-order USB POC block";
    }
    s_usb_ota_poc_block_started_us = now_us();
    s_usb_ota_poc_phase_started_us = now_us();
    const bool written = fwrite(buffer, 1, length,
                                s_usb_ota_poc_receive_file) == length;
    s_usb_ota_poc_fwrite_us += now_us() - s_usb_ota_poc_phase_started_us;
    bool hashed = false;
    if (written) {
        s_usb_ota_poc_phase_started_us = now_us();
        hashed = mbedtls_sha256_update(&s_usb_ota_poc_receive_hash,
            buffer, length) == 0;
        s_usb_ota_poc_sha_update_us +=
            now_us() - s_usb_ota_poc_phase_started_us;
    }
    s_usb_ota_poc_write_total_us +=
        now_us() - s_usb_ota_poc_block_started_us;
    if (!hashed) {
        portENTER_CRITICAL(&s_lock);
        s_usb_ota_poc_receive_failed = true;
        portEXIT_CRITICAL(&s_lock);
        return "USB POC block write/hash failed";
    }
    portENTER_CRITICAL(&s_lock);
    s_usb_ota_poc_received_bytes += length;
    portEXIT_CRITICAL(&s_lock);
    return nullptr;
}

void process_usb_ota_poc_receive_write(const OtaCommand &command) {
    const char *error = write_usb_ota_poc_block(command.poc_lease,
        command.poc_buffer, command.length, command.offset);
    complete_usb_ota_poc_command(command.job_id, error == nullptr ? 2 : 3,
                                 error);
}

void process_usb_ota_poc_http_stream(const OtaCommand &command, bool mounted) {
    storage_set_operation("ota-poc-http-stream", false);
    const char *error = nullptr;
    uint32_t written = 0;
    if (!mounted || !s_usb_ota_poc_receive_active ||
        !s_usb_ota_poc_http_receive || s_usb_ota_poc_receive_failed ||
        command.poc_lease != s_usb_ota_poc_receive_lease ||
        command.poc_buffer != s_usb_ota_poc_receive_buffer ||
        strcmp(command.transaction_id,
               s_usb_ota_poc_upload.expected_sha256) != 0 ||
        command.offset != s_usb_ota_poc_http_durable_bytes ||
        command.length == 0 || command.length > kOtaHttpBatchMaxBytes ||
        command.prefix_length > sizeof(s_ota_batch_buffer) ||
        command.poc_buffer == nullptr) {
        error = "dual-slot HTTP receive is not active at the requested offset";
    } else if (!coffee_network_stream_start(command.socket_fd,
            s_ota_batch_buffer, command.prefix_length, command.length)) {
        error = "cannot start native dual-slot HTTP receiver";
    } else {
        const uint8_t *bytes = nullptr;
        size_t length = 0;
        while (coffee_network_stream_next(&bytes, &length)) {
            size_t cursor = 0;
            while (cursor < length) {
                size_t count = length - cursor;
                if (count > COFFEE_USB_OTA_POC_BLOCK_BYTES)
                    count = COFFEE_USB_OTA_POC_BLOCK_BYTES;
                memcpy(command.poc_buffer, bytes + cursor, count);
                const char *write_error = write_usb_ota_poc_block(
                    command.poc_lease, command.poc_buffer,
                    static_cast<uint32_t>(count), s_usb_ota_poc_received_bytes);
                if (write_error != nullptr) {
                    error = write_error;
                    break;
                }
                cursor += count;
                written += static_cast<uint32_t>(count);
            }
            coffee_network_stream_release();
            if (error != nullptr) break;
        }
        const char *network_error = coffee_network_stream_finish();
        if (error == nullptr) error = network_error;
        if (error == nullptr && written != command.length)
            error = "dual-slot HTTP body length mismatch";
    }

    // Retain fully written/hash-updated blocks after a broken connection so
    // the sender can query progress and retry the remaining bytes.
    const bool sync_failed = !s_usb_ota_poc_receive_failed &&
        s_usb_ota_poc_received_bytes > s_usb_ota_poc_http_durable_bytes &&
        !sync_file(s_usb_ota_poc_receive_file);
    if (sync_failed) error = "dual-slot HTTP batch sync failed";
    portENTER_CRITICAL(&s_lock);
    if (sync_failed) s_usb_ota_poc_receive_failed = true;
    if (!s_usb_ota_poc_receive_failed) {
        s_usb_ota_poc_http_durable_bytes = s_usb_ota_poc_received_bytes;
    }
    s_ota_batch_in_use = false;
    portEXIT_CRITICAL(&s_lock);
    if (error == nullptr) set_job(command.job_id, 2);
    else set_job(command.job_id, 3, error);
}

void process_usb_ota_poc_receive_finish(const OtaCommand &command) {
    if (!s_usb_ota_poc_receive_active || s_usb_ota_poc_receive_failed ||
        command.poc_lease != s_usb_ota_poc_receive_lease ||
        s_usb_ota_poc_received_bytes !=
            s_usb_ota_poc_upload.expected_size_bytes ||
        s_usb_ota_poc_receive_file == nullptr ||
        !s_usb_ota_poc_receive_hash_active) {
        complete_usb_ota_poc_command(command.job_id, 3,
                                     "USB POC receive is incomplete");
        return;
    }
    s_usb_ota_poc_finish_started_us = now_us();
    const uint64_t sync_started_us = now_us();
    bool ok = sync_file(s_usb_ota_poc_receive_file);
    s_usb_ota_poc_sync_us = now_us() - sync_started_us;
    FILE *file = s_usb_ota_poc_receive_file;
    s_usb_ota_poc_receive_file = nullptr;
    if (fclose(file) != 0) ok = false;
    uint8_t digest[32] = {};
    char actual_sha256[65] = {};
    static const char hex[] = "0123456789abcdef";
    if (ok && mbedtls_sha256_finish(&s_usb_ota_poc_receive_hash,
                                    digest) != 0) ok = false;
    mbedtls_sha256_free(&s_usb_ota_poc_receive_hash);
    s_usb_ota_poc_receive_hash_active = false;
    for (size_t i = 0; ok && i < sizeof(digest); ++i) {
        actual_sha256[i * 2U] = hex[digest[i] >> 4U];
        actual_sha256[i * 2U + 1U] = hex[digest[i] & 0x0fU];
    }
    actual_sha256[64] = '\0';
    coffee_usb_ota_poc_record_t next = s_usb_ota_poc_record;
    if (ok && coffee_usb_ota_poc_finish_upload(
            &next, &s_usb_ota_poc_upload, s_usb_ota_poc_received_bytes,
            actual_sha256, s_usb_ota_poc_upload.expected_release_id) &&
        coffee_usb_ota_poc_nvs_persist(&next)) {
        s_usb_ota_poc_finish_us =
            now_us() - s_usb_ota_poc_finish_started_us;
        publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &next);
        s_usb_ota_poc_last_receive_stats.bytes_received =
            s_usb_ota_poc_received_bytes;
        s_usb_ota_poc_last_receive_stats.block_bytes =
            COFFEE_USB_OTA_POC_BLOCK_BYTES;
        s_usb_ota_poc_last_receive_stats.slot = s_usb_ota_poc_target_slot;
        s_usb_ota_poc_last_receive_stats.generation = next.generation;
        s_usb_ota_poc_last_receive_stats.write_total_us =
            s_usb_ota_poc_write_total_us;
        s_usb_ota_poc_last_receive_stats.fwrite_us =
            s_usb_ota_poc_fwrite_us;
        s_usb_ota_poc_last_receive_stats.sha_update_us =
            s_usb_ota_poc_sha_update_us;
        s_usb_ota_poc_last_receive_stats.storage_wait_us =
            s_usb_ota_poc_storage_wait_us;
        s_usb_ota_poc_last_receive_stats.finish_us =
            s_usb_ota_poc_finish_us;
        s_usb_ota_poc_last_receive_stats.sync_us = s_usb_ota_poc_sync_us;
        usb_ota_poc_receive_cleanup(command.poc_lease, false, true);
        complete_usb_ota_poc_command(command.job_id, 2);
        return;
    }
    s_usb_ota_poc_finish_us =
        now_us() - s_usb_ota_poc_finish_started_us;
    usb_ota_poc_receive_cleanup(command.poc_lease, true, true);
    complete_usb_ota_poc_command(command.job_id, 3,
                                 ok ? "USB POC SHA/manifest mismatch or READY commit failed" :
                                      "USB POC final sync or close failed");
}

void process_usb_ota_poc_receive_abort(const OtaCommand &command) {
    if (command.poc_lease != s_usb_ota_poc_receive_lease ||
        s_usb_ota_poc_receive_buffer == nullptr) {
        complete_usb_ota_poc_command(command.job_id, 3,
                                     "USB POC receive lease is stale");
        return;
    }
    usb_ota_poc_receive_cleanup(command.poc_lease, true, true);
    complete_usb_ota_poc_command(command.job_id, 2);
}

bool confirm_running_usb_ota_poc(const OtaCommand &command,
                                 uint32_t job_id) {
    if (s_usb_ota_poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        !coffee_usb_ota_poc_record_valid(&s_usb_ota_poc_record)) {
        set_job(job_id, 3, "USB OTA POC authority is unavailable");
        return false;
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *main = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    if (running == nullptr || main == nullptr ||
        running->address != main->address) {
        set_job(job_id, 3, "USB OTA POC confirmation requires ota_0");
        return false;
    }
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &state) != ESP_OK) {
        set_job(job_id, 3, "cannot inspect USB OTA POC boot state");
        return false;
    }
    coffee_usb_ota_poc_record_t updated = {};
    coffee_usb_ota_poc_confirm_action_t action =
        coffee_usb_ota_poc_confirm_for_command(
            &s_usb_ota_poc_record, command.release_id,
            coffee_release_payload_id, &updated);
    if (action == COFFEE_USB_OTA_POC_CONFIRM_REJECT &&
        !coffee_usb_ota_poc_runtime_release_matches(
            command.release_id, coffee_release_payload_id)) {
        set_job(job_id, 3,
                "health release does not match embedded runtime identity");
        return false;
    }
    if (state == ESP_OTA_IMG_VALID) {
        if (action == COFFEE_USB_OTA_POC_CONFIRM_PROMOTE ||
            action == COFFEE_USB_OTA_POC_CONFIRM_REJECT) {
            set_job(job_id, 3, "healthy image is not the installed POC candidate");
            return false;
        }
        if (action == COFFEE_USB_OTA_POC_CONFIRM_ROLLBACK) {
            if (!coffee_usb_ota_poc_nvs_persist(&updated)) {
                set_job(job_id, 3, "cannot clear USB OTA POC rollback state");
                return false;
            }
            publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &updated);
        }
        refresh_usb_ota_poc_main_health_diagnostic(
            coffee_usb_ota_poc_main_boot_elapsed_us());
        set_job(job_id, 2);
        return true;
    }
    if (state != ESP_OTA_IMG_PENDING_VERIFY ||
        action == COFFEE_USB_OTA_POC_CONFIRM_REJECT) {
        set_job(job_id, 3, "pending image does not match USB OTA POC authority");
        return false;
    }
    if (action == COFFEE_USB_OTA_POC_CONFIRM_PROMOTE ||
        action == COFFEE_USB_OTA_POC_CONFIRM_ROLLBACK) {
        if (!coffee_usb_ota_poc_nvs_persist(&updated)) {
            set_job(job_id, 3, "cannot durably promote healthy POC image");
            return false;
        }
        publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &updated);
    }
    refresh_usb_ota_poc_main_health_diagnostic(
        coffee_usb_ota_poc_main_boot_elapsed_us());
    storage_set_operation("usb-poc-mark-running-valid", true);
    if (!mark_running_image_valid(nullptr)) {
        set_job(job_id, 3, "cannot confirm healthy USB OTA POC image");
        return false;
    }
    set_job(job_id, 2);
    return true;
}

bool confirm_running_image(const OtaCommand &command, uint32_t job_id) {
    coffee_usb_ota_poc_lookup_t poc_lookup = usb_ota_poc_lookup_snapshot();
    if (poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT) {
        return confirm_running_usb_ota_poc(command, job_id);
    }
    if (poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_ABSENT) {
        set_job(job_id, 3, "USB OTA POC lookup failed closed");
        return false;
    }
    storage_set_operation("ota-confirm-running", true);
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == nullptr) {
        set_job(job_id, 3, "cannot inspect pending image state");
        return false;
    }
    esp_err_t state_result = esp_ota_get_state_partition(running, &state);
    coffee_ota_state_lookup_t lookup = coffee_ota_classify_state_lookup(
        static_cast<int>(state_result), static_cast<int>(ESP_OK),
        static_cast<int>(ESP_ERR_NOT_FOUND));
    if (lookup == COFFEE_OTA_STATE_LOOKUP_ERROR) {
        set_job(job_id, 3, "cannot inspect pending image state");
        return false;
    }
    if (lookup == COFFEE_OTA_STATE_LOOKUP_ABSENT) {
        bool has_journal = load_ota_record();
        const coffee_ota_record_t *record = has_journal ? &s_ota_record : nullptr;
        if (coffee_ota_untracked_boot_decision(
                ota_journal_files_present(), record) !=
            COFFEE_OTA_UNTRACKED_BOOT_NOOP) {
            set_job(job_id, 3,
                    "OTA journal requires boot verification but otadata is absent");
            return false;
        }
        // A blank USB bootstrap has no active main/rollback slot verification.
        set_job(job_id, 2);
        return true;
    }
    bool has_journal = load_ota_record(&s_ota_confirmation_journal_diagnostic);
    const uint32_t stack_min_free_bytes = storage_sample_stack();
    const InternalHeapSample heap = internal_heap_sample();
    if (state != ESP_OTA_IMG_PENDING_VERIFY &&
        !(state == ESP_OTA_IMG_VALID && has_journal &&
          (s_ota_record.phase == COFFEE_OTA_PHASE_MAIN_CONFIRMING ||
           s_ota_record.phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING))) {
        // USB bootstrap and already-confirmed boots have no pending update.
        set_job(job_id, 2);
        return true;
    }
    if (!has_journal) {
        coffee_ota_journal_format_load_error(
            &s_ota_confirmation_journal_diagnostic, stack_min_free_bytes,
            heap.free_bytes, heap.largest_block,
            s_ota_confirmation_error, sizeof(s_ota_confirmation_error));
        set_ota_state(kOtaStaged, s_ota_confirmation_error);
        set_job(job_id, 3, s_ota_confirmation_error);
        return false;
    }
    coffee_ota_error_t error = COFFEE_OTA_ERROR_NONE;
    set_ota_state(kOtaStaged);
    storage_set_operation("ota-confirm-transaction", true);
    coffee_ota_result_t result = coffee_ota_confirm_running_main(
        &s_ota_record, command.release_id, &kConfirmOtaOps, nullptr, &error);
    if (result != COFFEE_OTA_RESULT_DONE_MAIN &&
        result != COFFEE_OTA_RESULT_DONE_RESTORED) {
        set_ota_state(kOtaStaged, "boot confirmation transaction failed");
        set_job(job_id, 3, "boot confirmation transaction failed");
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    s_ota_upload.state = kOtaConfirmed;
    s_ota_upload.error[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    set_job(job_id, 2);
    return true;
}

void make_ota_path(char *path, size_t capacity, const char *transaction_id,
                   const char *suffix) {
    {
        coffee_text_t output_text = coffee_text_begin(path, capacity);
        coffee_text_append(&output_text, "/sd/coffee-ota/");
        coffee_text_append(&output_text, transaction_id);
        coffee_text_append(&output_text, ".");
        coffee_text_append(&output_text, suffix);
    }
}

void process_ota_stream(const OtaCommand &command, bool mounted) {
    storage_set_operation("ota-stream", false);
    const char *error = nullptr;
    uint32_t written = 0;
    uint8_t *dma_buffer = nullptr;
    if (!mounted || s_ota_upload_file == nullptr ||
        strcmp(command.transaction_id, s_ota_upload.transaction_id) != 0 ||
        s_ota_upload.state != kOtaReceiving || command.offset != s_ota_upload.received_bytes) {
        error = "OTA stream is not receiving at the requested offset";
    } else if (!coffee_network_stream_start(command.socket_fd, s_ota_batch_buffer,
                                            command.prefix_length, command.length)) {
        error = "cannot start native TCP receiver";
    } else {
        // The network stream buffer lives in PSRAM. A single internal DMA
        // bounce lets FATFS/SD batch multi-sector writes without per-slice
        // allocation; allocation failure retains the previous direct path.
        dma_buffer = static_cast<uint8_t *>(heap_caps_malloc(
            kOtaDmaBufferBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |
                                MALLOC_CAP_8BIT));
        const uint8_t *bytes = nullptr;
        size_t length = 0;
        while (coffee_network_stream_next(&bytes, &length)) {
            uint64_t started = now_us();
            bool write_ok = true;
            if (dma_buffer == nullptr) {
                write_ok = fwrite(bytes, 1, length, s_ota_upload_file) == length;
            } else {
                size_t offset = 0;
                while (offset < length) {
                    size_t count = length - offset < kOtaDmaBufferBytes ?
                        length - offset : kOtaDmaBufferBytes;
                    memcpy(dma_buffer, bytes + offset, count);
                    if (fwrite(dma_buffer, 1, count, s_ota_upload_file) != count) {
                        write_ok = false;
                        break;
                    }
                    offset += count;
                }
            }
            if (!write_ok) {
                error = "OTA stream SD write failed";
                break;
            }
            if (!ota_upload_integrity_update(bytes, length)) {
                error = "OTA stream identity or SHA-256 update failed";
                break;
            }
            uint64_t elapsed = now_us() - started;
            written += static_cast<uint32_t>(length);
            portENTER_CRITICAL(&s_lock);
            ++s_ota_upload.write_batches;
            s_ota_upload.write_total_us += elapsed;
            if (elapsed > s_ota_upload.write_max_us) s_ota_upload.write_max_us = elapsed;
            portEXIT_CRITICAL(&s_lock);
            coffee_network_stream_release();
        }
        const char *network_error = coffee_network_stream_finish();
        if (!error) error = network_error;
        if (!error && written != command.length) error = "OTA stream length mismatch";
        if (!error && !sync_file(s_ota_upload_file)) error = "OTA stream sync failed";
    }
    if (dma_buffer != nullptr) heap_caps_free(dma_buffer);
    portENTER_CRITICAL(&s_lock);
    if (!error) s_ota_upload.received_bytes += written;
    s_ota_batch_in_use = false;
    portEXIT_CRITICAL(&s_lock);
    if (error) {
        ota_upload_integrity_reset();
        ota_job_failed(command.job_id, error);
    } else {
        set_job(command.job_id, 2);
    }
    return;
}

void process_ota_complete(const OtaCommand &command) {
    if (s_ota_upload_file == nullptr ||
        s_ota_upload.received_bytes != s_ota_upload.size_bytes) {
        if (s_ota_upload_file != nullptr) {
            fclose(s_ota_upload_file);
            s_ota_upload_file = nullptr;
        }
        ota_upload_integrity_reset();
        ota_job_failed(command.job_id,
                       "OTA staging file is incomplete or not durable");
        return;
    }

    // Every stream advances received_bytes only after sync_file succeeds.
    // The final durable ACK covers the complete image; still check close so
    // stdio/VFS errors cannot be reported as staged.
    storage_set_operation("ota-close-candidate", true);
    FILE *upload_file = s_ota_upload_file;
    s_ota_upload_file = nullptr;
    if (fclose(upload_file) != 0) {
        ota_upload_integrity_reset();
        ota_job_failed(command.job_id, "OTA staging file close failed");
        return;
    }

    char actual[65] = {};
    char actual_release[65] = {};
    bool release_found = false;
    storage_set_operation("ota-verify-stream", true);
    if (!ota_upload_integrity_finish(actual, actual_release, &release_found)) {
        ota_upload_integrity_reset();
        ota_job_failed(command.job_id,
                       "OTA stream integrity finalization failed");
        return;
    }
    if (strcmp(actual, s_ota_upload.sha256) != 0) {
        ota_job_failed(command.job_id, "OTA image SHA-256 mismatch");
        return;
    }
    if (!release_found || strcmp(actual_release, s_ota_upload.release_id) != 0) {
        ota_job_failed(command.job_id, "OTA image release identity mismatch");
        return;
    }

    char completed_path[160];
    make_ota_path(completed_path, sizeof(completed_path),
                  command.transaction_id, "candidate");
    storage_set_operation("ota-commit-candidate", true);
    if (rename(s_ota_upload_temp_path, completed_path) != 0) {
        ota_job_failed(command.job_id, "cannot finalize durable OTA image");
        return;
    }
    set_ota_state(kOtaStaged);
    set_job(command.job_id, 2);
}

void candidate_restore_failed(uint32_t job_id, const char *outcome) {
    portENTER_CRITICAL(&s_lock);
    s_ota_restore_or_begin_pending = false;
    portEXIT_CRITICAL(&s_lock);
    // Probe failures are operation-specific job outcomes. Keep the current OTA
    // status intact so a failed lookup cannot hide the loaded journal record.
    set_job(job_id, 3, outcome);
}

void process_ota_candidate_restore(const OtaCommand &command, bool mounted) {
    storage_set_operation("ota-candidate-restore", true);
    if (!mounted) {
        candidate_restore_failed(command.job_id, "storage_unavailable");
        return;
    }

    char candidate_path[160], partial_path[160];
    make_ota_path(candidate_path, sizeof(candidate_path),
                  command.transaction_id, "candidate");
    make_ota_path(partial_path, sizeof(partial_path),
                  command.transaction_id, "part");
    struct stat candidate_info;
    if (stat(candidate_path, &candidate_info) != 0) {
        int candidate_errno = errno;
        if (candidate_errno != ENOENT) {
            candidate_restore_failed(command.job_id, "candidate_inspect_failed");
            return;
        }
        struct stat partial_info;
        if (stat(partial_path, &partial_info) == 0) {
            candidate_restore_failed(command.job_id, "partial_after_reset");
        } else if (errno == ENOENT) {
            candidate_restore_failed(command.job_id, "candidate_missing");
        } else {
            candidate_restore_failed(command.job_id, "partial_inspect_failed");
        }
        return;
    }
    if (candidate_info.st_size < 0 ||
        static_cast<uint64_t>(candidate_info.st_size) != command.size_bytes) {
        candidate_restore_failed(command.job_id, "candidate_size_mismatch");
        return;
    }

    char actual_sha256[65], actual_release_id[65];
    storage_set_operation("ota-verify-candidate", true);
    if (!hash_file(candidate_path, command.size_bytes, actual_sha256)) {
        candidate_restore_failed(command.job_id, "candidate_hash_unavailable");
        return;
    }
    if (strcmp(actual_sha256, command.sha256) != 0) {
        candidate_restore_failed(command.job_id, "candidate_hash_mismatch");
        return;
    }
    if (!ota_file_release_id(candidate_path, command.size_bytes,
                             actual_release_id)) {
        candidate_restore_failed(command.job_id, "candidate_release_unavailable");
        return;
    }
    if (strcmp(actual_release_id, command.release_id) != 0) {
        candidate_restore_failed(command.job_id, "candidate_release_mismatch");
        return;
    }

    portENTER_CRITICAL(&s_lock);
    coffee_text_copy(s_ota_upload.transaction_id, sizeof(s_ota_upload.transaction_id),
        command.transaction_id);
    coffee_text_copy(s_ota_upload.sha256, sizeof(s_ota_upload.sha256), command.sha256);
    coffee_text_copy(s_ota_upload.release_id, sizeof(s_ota_upload.release_id),
        command.release_id);
    s_ota_upload.previous_release_id[0] = '\0';
    s_ota_upload.error[0] = '\0';
    s_ota_upload.size_bytes = command.size_bytes;
    s_ota_upload.received_bytes = command.size_bytes;
    s_ota_upload.write_batches = 0;
    s_ota_upload.write_total_us = 0;
    s_ota_upload.write_max_us = 0;
    s_ota_upload.journal_generation = 0;
    s_ota_upload.journal_phase = 0;
    s_ota_upload.state = kOtaStaged;
    s_ota_begin_job_id = 0;
    s_ota_restore_or_begin_pending = false;
    portEXIT_CRITICAL(&s_lock);
    set_job(command.job_id, 2);
}

// Keep non-confirm OTA branch scratch out of the live confirmation path.
__attribute__((noinline))
void process_ota_confirm_command(const OtaCommand &command) {
    storage_set_operation("ota-confirm", false);
    confirm_running_image(command, command.job_id);
}

__attribute__((noinline))
void process_ota_nonconfirm_command(const OtaCommand &command, bool mounted) {
    if (command.kind == kOtaCommandStream) {
        process_ota_stream(command, mounted);
        return;
    }
    if (command.kind == kOtaCommandCandidateRestore) {
        process_ota_candidate_restore(command, mounted);
        return;
    }
    if (!mounted) {
        storage_set_operation("ota-sd-unavailable", false);
        ota_job_failed(command.job_id, "SD storage is unavailable");
        return;
    }
    if (command.kind == kOtaCommandBegin) {
        storage_set_operation("ota-begin", false);
        ota_upload_integrity_reset();
        if (mkdir("/sd/coffee-ota", 0775) != 0 && errno != EEXIST) {
            ota_job_failed(command.job_id, "cannot create OTA staging directory");
            return;
        }
        char completed_path[160];
        make_ota_path(completed_path, sizeof(completed_path),
                      command.transaction_id, "candidate");
        struct stat existing;
        if (stat(completed_path, &existing) == 0) {
            char actual[65];
            storage_set_operation("ota-verify-candidate", true);
            if (static_cast<uint32_t>(existing.st_size) == command.size_bytes &&
                hash_file(completed_path, command.size_bytes, actual) &&
                strcmp(actual, command.sha256) == 0) {
                portENTER_CRITICAL(&s_lock);
                s_ota_upload.received_bytes = command.size_bytes;
                portEXIT_CRITICAL(&s_lock);
                set_ota_state(kOtaStaged);
                set_job(command.job_id, 2);
                return;
            }
            ota_job_failed(command.job_id,
                           "transaction identity already has different staged bytes");
            return;
        }
        make_ota_path(s_ota_upload_temp_path, sizeof(s_ota_upload_temp_path),
                      command.transaction_id, "part");
        if (s_ota_upload_file != nullptr) {
            fclose(s_ota_upload_file);
            s_ota_upload_file = nullptr;
        }
        storage_set_operation("ota-stage-open", true);
        s_ota_upload_file = fopen(s_ota_upload_temp_path, "wb");
        if (s_ota_upload_file == nullptr) {
            ota_job_failed(command.job_id, "cannot create OTA staging file");
            return;
        }
        // The pipeline supplies aligned large writes; avoid stdio's extra
        // small-buffer copies; each stream syncs before acknowledging its offset.
        setvbuf(s_ota_upload_file, nullptr, _IONBF, 0);
        if (!ota_upload_integrity_begin()) {
            fclose(s_ota_upload_file);
            s_ota_upload_file = nullptr;
            remove(s_ota_upload_temp_path);
            ota_job_failed(command.job_id,
                           "cannot initialize OTA integrity verification");
            return;
        }
        portENTER_CRITICAL(&s_lock);
        s_ota_upload.received_bytes = 0;
        portEXIT_CRITICAL(&s_lock);
        set_ota_state(kOtaReceiving);
        set_job(command.job_id, 2);
        return;
    }
    if (strcmp(command.transaction_id, s_ota_upload.transaction_id) != 0) {
        ota_job_failed(command.job_id, "OTA transaction identity changed");
        return;
    }
    if (command.kind == kOtaCommandComplete) {
        set_ota_state(kOtaVerifying);
        process_ota_complete(command);
        return;
    }
    if (command.kind == kOtaCommandActivate) {
        coffee_panic_record_set_candidate(command.transaction_id,
                                          command.release_id);
        storage_set_operation("ota-activate", false);
        coffee_ota_record_t record = {};
        char error[64] = {};
        if (!backup_running_main(command, &record, error)) {
            set_ota_state(kOtaStaged,
                          error[0] == '\0' ? "activation preparation failed" : error);
            set_job(command.job_id, 3,
                    error[0] == '\0' ? "activation preparation failed" : error);
            return;
        }
        set_ota_state(kOtaRebooting);
        set_job(command.job_id, 2);
        wait_for_ota_rebooting_frame(command.transaction_id);
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
        return;
    }
    ota_job_failed(command.job_id, "unknown native OTA operation");
}

// Keep the router thin so the 1.6 KiB non-confirm dispatcher frame is absent
// while checking the journal and updating boot validity.
__attribute__((noinline))
void process_ota_command(const OtaCommand &command, bool mounted) {
    if (command.kind == kOtaCommandPocReceiveBegin) {
        process_usb_ota_poc_receive_begin(command, mounted);
        return;
    }
    if (command.kind == kOtaCommandPocReceiveWrite) {
        process_usb_ota_poc_receive_write(command);
        return;
    }
    if (command.kind == kOtaCommandPocReceiveHttpStream) {
        process_usb_ota_poc_http_stream(command, mounted);
        return;
    }
    if (command.kind == kOtaCommandPocReceiveFinish) {
        process_usb_ota_poc_receive_finish(command);
        return;
    }
    if (command.kind == kOtaCommandPocReceiveAbort) {
        process_usb_ota_poc_receive_abort(command);
        return;
    }
    if (command.kind == kOtaCommandPocProvision) {
        process_usb_ota_poc_provision(command, mounted);
        return;
    }
    if (command.kind == kOtaCommandPocActivate) {
        process_usb_ota_poc_activate(command, mounted);
        return;
    }
    if (command.kind == kOtaCommandConfirm) {
        process_ota_confirm_command(command);
        return;
    }
    if (usb_ota_poc_lookup_snapshot() !=
        COFFEE_USB_OTA_POC_LOOKUP_ABSENT) {
        ota_job_failed(command.job_id,
                       "legacy OTA is disabled by USB OTA POC authority");
        return;
    }
    process_ota_nonconfirm_command(command, mounted);
}
