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

void complete_usb_ota_poc_command(uint32_t job_id, uint8_t state,
                                  const char *error = nullptr) {
    if (error == nullptr) set_job(job_id, state);
    else set_job(job_id, state, error);
    portENTER_CRITICAL(&s_lock);
    coffee_receive_complete(job_id, state);
    portEXIT_CRITICAL(&s_lock);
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

bool usb_ota_poc_receive_cleanup(uint32_t lease, bool remove_partial,
                                 bool release_storage) {
    portENTER_CRITICAL(&s_lock);
    uint8_t *buffer = coffee_receive_release(lease);
    portEXIT_CRITICAL(&s_lock);
    if (buffer == nullptr) return false;
    if (s_usb_ota_poc_receive_file != nullptr) {
        (void)fclose(s_usb_ota_poc_receive_file);
        s_usb_ota_poc_receive_file = nullptr;
    }
    if (s_usb_ota_poc_receive_hash_active) {
        mbedtls_sha256_free(&s_usb_ota_poc_receive_hash);
        s_usb_ota_poc_receive_hash_active = false;
    }
    if (remove_partial) {
        const char *path = usb_ota_poc_receive_path(s_usb_ota_poc_record.good_slot ^ 1U);
        if (path != nullptr) (void)remove(path);
    }
    heap_caps_free(buffer);
    if (release_storage) usb_ota_poc_release_storage();
    return true;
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
    portENTER_CRITICAL(&s_lock);
    const bool opening = coffee_receive_opening(&command);
    portEXIT_CRITICAL(&s_lock);
    if (!mounted || !opening ||
        command.expected_generation != s_usb_ota_poc_record.generation ||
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
    s_usb_ota_poc_receive_hash_active = true;
    if (mbedtls_sha256_starts(&s_usb_ota_poc_receive_hash, 0) != 0) {
        fail_usb_ota_poc_receive_begin(
            command, "cannot initialize USB POC streaming hash", true, true);
        return;
    }
    portENTER_CRITICAL(&s_lock);
    const bool opened = coffee_receive_opened(&command, &upload);
    portEXIT_CRITICAL(&s_lock);
    if (!opened) {
        fail_usb_ota_poc_receive_begin(
            command, "USB POC receive admission changed", true, true);
        return;
    }
    complete_usb_ota_poc_command(command.job_id, 2);
}

// Only this worker accesses the block between delivery and completion.
__attribute__((noinline))
const char *write_usb_ota_poc_block(uint32_t lease, uint32_t length, uint32_t offset) {
    portENTER_CRITICAL(&s_lock);
    const auto *buffer = coffee_receive_block(lease, offset, length);
    portEXIT_CRITICAL(&s_lock);
    if (buffer == nullptr || s_usb_ota_poc_receive_file == nullptr ||
        !s_usb_ota_poc_receive_hash_active)
        return "stale or out-of-order USB POC block";
    const auto started = now_us();
    const bool written = fwrite(buffer, 1, length,
                                s_usb_ota_poc_receive_file) == length;
    const auto after_write = now_us();
    const bool hashed = written &&
        mbedtls_sha256_update(&s_usb_ota_poc_receive_hash, buffer, length) == 0;
    const auto end = now_us();
    portENTER_CRITICAL(&s_lock);
    coffee_receive_wrote(lease, hashed ? length : 0, after_write - started,
        written ? end - after_write : 0, end - started);
    portEXIT_CRITICAL(&s_lock);
    return hashed ? nullptr : "USB POC block write/hash failed";
}

void process_usb_ota_poc_receive_write(const OtaCommand &command) {
    const char *error = write_usb_ota_poc_block(command.poc_lease,
        command.length, command.offset);
    complete_usb_ota_poc_command(command.job_id, error == nullptr ? 2 : 3,
                                 error);
}

void process_usb_ota_poc_http_stream(const OtaCommand &command, bool mounted) {
    storage_set_operation("ota-poc-http-stream", false);
    const char *error = nullptr;
    uint32_t written = 0;
    portENTER_CRITICAL(&s_lock);
    auto *buffer = coffee_receive_body(&command);
    portEXIT_CRITICAL(&s_lock);
    if (!mounted || buffer == nullptr) {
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
                memcpy(buffer, bytes + cursor, count);
                const char *write_error = write_usb_ota_poc_block(
                    command.poc_lease, static_cast<uint32_t>(count), command.offset + written);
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
    portENTER_CRITICAL(&s_lock);
    const bool dirty = coffee_receive_unsynced(command.poc_lease);
    portEXIT_CRITICAL(&s_lock);
    const bool sync_failed = dirty && !sync_file(s_usb_ota_poc_receive_file);
    if (sync_failed) error = "dual-slot HTTP batch sync failed";
    portENTER_CRITICAL(&s_lock);
    coffee_receive_synced(command.poc_lease, sync_failed);
    portEXIT_CRITICAL(&s_lock);
    if (error == nullptr) set_job(command.job_id, 2);
    else set_job(command.job_id, 3, error);
}

void process_usb_ota_poc_receive_finish(const OtaCommand &command) {
    coffee_usb_ota_poc_upload_t upload = {};
    portENTER_CRITICAL(&s_lock);
    const bool complete = coffee_receive_ready(command.poc_lease, &upload);
    portEXIT_CRITICAL(&s_lock);
    if (!complete || s_usb_ota_poc_receive_file == nullptr ||
        !s_usb_ota_poc_receive_hash_active) {
        complete_usb_ota_poc_command(command.job_id, 3,
                                     "USB POC receive is incomplete");
        return;
    }
    const auto started = now_us();
    bool ok = sync_file(s_usb_ota_poc_receive_file);
    const auto sync_us = now_us() - started;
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
            &next, &upload, upload.expected_size_bytes,
            actual_sha256, upload.expected_release_id) &&
        coffee_usb_ota_poc_nvs_persist(&next)) {
        const auto elapsed = now_us() - started;
        publish_usb_ota_poc(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &next);
        portENTER_CRITICAL(&s_lock);
        coffee_receive_finished(next.generation, elapsed, sync_us);
        portEXIT_CRITICAL(&s_lock);
        usb_ota_poc_receive_cleanup(command.poc_lease, false, true);
        complete_usb_ota_poc_command(command.job_id, 2);
        return;
    }
    usb_ota_poc_receive_cleanup(command.poc_lease, true, true);
    complete_usb_ota_poc_command(command.job_id, 3,
                                 ok ? "USB POC SHA/manifest mismatch or READY commit failed" :
                                      "USB POC final sync or close failed");
}

void process_usb_ota_poc_receive_abort(const OtaCommand &command) {
    if (!usb_ota_poc_receive_cleanup(command.poc_lease, true, true)) {
        complete_usb_ota_poc_command(command.job_id, 3,
                                     "USB POC receive lease is stale");
        return;
    }
    complete_usb_ota_poc_command(command.job_id, 2);
}
