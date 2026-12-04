extern "C" bool coffee_data_plane_job(uint32_t job_id, coffee_data_job_t *job) {
    if (job == nullptr || job_id == 0) return false;
    portENTER_CRITICAL(&s_lock);
    bool found = false;
    for (size_t i = 0; i < kJobSlots; ++i) {
        if (s_jobs[i].id == job_id) {
            const coffee_data_job_slot_t &slot = s_jobs[i];
            memset(job, 0, sizeof(*job));
            job->id = slot.id;
            job->kind = slot.kind;
            job->state = slot.state;
            job->eof = slot.eof;
            job->length = slot.length;
            job->next_offset = slot.next_offset;
            job->storage_queue_us = slot.storage_queue_us;
            job->sqlite_us = slot.sqlite_us;
            job->c_json_us = slot.c_json_us;
            job->payload_copy_us = slot.payload_copy_us;
            job->target_tenths = slot.target_tenths;
            memcpy(job->file_name, slot.file_name, sizeof(job->file_name));
            memcpy(job->error, slot.error, sizeof(job->error));
            if (slot.bytes != nullptr && slot.length != 0 &&
                slot.length <= sizeof(job->bytes)) {
                memcpy(job->bytes, slot.bytes, slot.length);
            }
            found = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" bool coffee_data_plane_job_payload(
    uint32_t job_id, uint32_t offset, uint8_t *bytes, uint16_t capacity,
    uint16_t *length, uint16_t *total_length) {
    if (job_id == 0 || bytes == nullptr || capacity == 0 ||
        capacity > COFFEE_LOG_PAGE_MAX || length == nullptr ||
        total_length == nullptr) return false;
    *length = 0;
    *total_length = 0;
    portENTER_CRITICAL(&s_lock);
    bool found = false;
    for (size_t i = 0; i < kJobSlots; ++i) {
        const coffee_data_job_slot_t &slot = s_jobs[i];
        if (slot.id != job_id) continue;
        if ((slot.kind != kJobShot && slot.kind != kJobRecipe) || slot.state != 2 ||
            slot.bytes == nullptr ||
            slot.length > COFFEE_SHOT_JOB_RESULT_MAX ||
            offset > slot.length) break;
        const uint16_t remaining = static_cast<uint16_t>(slot.length - offset);
        *length = remaining < capacity ? remaining : capacity;
        *total_length = slot.length;
        if (*length != 0) memcpy(bytes, slot.bytes + offset, *length);
        found = true;
        break;
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" bool coffee_data_plane_usb_ota_poc_status(
    coffee_usb_ota_poc_lookup_t *lookup,
    coffee_usb_ota_poc_record_t *record) {
    if (lookup == nullptr || record == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *lookup = s_usb_ota_poc_status_lookup;
    *record = s_usb_ota_poc_status_record;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_usb_ota_poc_diagnostics(
    coffee_usb_ota_poc_diagnostics_t *diagnostics) {
    if (diagnostics == nullptr) return false;
    portENTER_CRITICAL(&s_lock);
    *diagnostics = s_usb_ota_poc_diagnostics;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

static uint8_t *allocate_usb_ota_poc_receive_buffer() {
    // Preserve DMA-capable DRAM for Wi-Fi and the receive task's stack. The
    // remaining internal heap can be RTC RAM, which cannot service Wi-Fi DMA.
    // SD already accepts PSRAM through IDF's sector-sized DMA bounce buffer.
    return static_cast<uint8_t *>(heap_caps_malloc(
        COFFEE_USB_OTA_POC_BLOCK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

static bool usb_ota_poc_receive_begin_impl(bool http_receive,
    uint32_t size_bytes, const char *sha256, const char *release_id,
    bool machine_off, bool fail_candidate_boot, uint8_t **buffer,
    uint32_t *lease, uint8_t *target_slot, uint32_t *generation) {
    if (buffer == nullptr || lease == nullptr || target_slot == nullptr ||
        generation == nullptr || !machine_off || size_bytes == 0 ||
        size_bytes > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES ||
        !valid_ota_id(sha256) || !valid_ota_id(release_id) ||
        s_ota_queue == nullptr ||
        usb_ota_poc_lookup_snapshot() != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        usb_ota_poc_legacy_work_active()) return false;
    *buffer = nullptr;
    *lease = 0;
    coffee_usb_ota_poc_record_t current = {};
    coffee_usb_ota_poc_lookup_t lookup;
    if (!coffee_data_plane_usb_ota_poc_status(&lookup, &current) ||
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        (current.state != COFFEE_USB_OTA_POC_GOOD &&
         current.state != COFFEE_USB_OTA_POC_READY) ||
        !usb_ota_poc_partition_is_confirmed_main(
            current.slots[current.good_slot].release_id, nullptr)) return false;

    uint8_t *allocated = allocate_usb_ota_poc_receive_buffer();
    if (allocated == nullptr) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveBegin;
    command.size_bytes = size_bytes;
    command.poc_buffer = allocated;
    command.fail_candidate_boot = fail_candidate_boot;
    command.poc_http = http_receive;
    coffee_text_copy(command.sha256, sizeof(command.sha256), sha256);
    coffee_text_copy(command.release_id, sizeof(command.release_id), release_id);

    portENTER_CRITICAL(&s_lock);
    const bool available = !s_usb_ota_poc_operation_pending &&
        !s_usb_ota_poc_receive_begin_pending &&
        !s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_receive_buffer == nullptr &&
        s_usb_ota_poc_inflight_job_id == 0 &&
        s_usb_ota_poc_status_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT;
    uint32_t next_lease = s_usb_ota_poc_next_lease++;
    if (next_lease == 0) next_lease = s_usb_ota_poc_next_lease++;
    if (available) {
        s_usb_ota_poc_receive_buffer = allocated;
        s_usb_ota_poc_receive_lease = next_lease;
        s_usb_ota_poc_receive_begin_pending = true;
        s_usb_ota_poc_operation_pending = true;
        command.poc_lease = next_lease;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!available) {
        heap_caps_free(allocated);
        return false;
    }
    *lease = next_lease;
    if (!enqueue_usb_ota_poc(&command)) {
        clear_usb_ota_poc_receive_admission(next_lease);
        *lease = 0;
        return false;
    }
    uint8_t terminal_state = 0;
    bool completed = wait_usb_ota_poc_command(command.job_id, 30000,
                                               &terminal_state);
    portENTER_CRITICAL(&s_lock);
    const bool active = completed && s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_receive_lease == next_lease &&
        s_usb_ota_poc_receive_buffer == allocated;
    if (!active && s_usb_ota_poc_receive_buffer == nullptr) {
        s_usb_ota_poc_operation_pending = false;
    }
    if (active) {
        *buffer = allocated;
        *target_slot = s_usb_ota_poc_target_slot;
        *generation = s_usb_ota_poc_status_record.generation;
    }
    portEXIT_CRITICAL(&s_lock);
    return active;
}

extern "C" bool coffee_data_plane_usb_ota_poc_receive_begin(
    uint32_t size_bytes, const char *sha256, const char *release_id,
    bool machine_off, bool fail_candidate_boot, uint8_t **buffer,
    uint32_t *lease, uint8_t *target_slot, uint32_t *generation) {
    return usb_ota_poc_receive_begin_impl(false, size_bytes, sha256,
        release_id, machine_off, fail_candidate_boot, buffer, lease,
        target_slot, generation);
}

extern "C" bool coffee_data_plane_usb_ota_poc_http_receive_begin(
    bool machine_off, uint32_t size_bytes, const char *sha256,
    const char *release_id) {
    uint8_t *buffer = nullptr;
    uint32_t lease = 0;
    uint8_t target_slot = 0;
    uint32_t generation = 0;
    return usb_ota_poc_receive_begin_impl(true, size_bytes, sha256,
        release_id, machine_off, false, &buffer, &lease, &target_slot,
        &generation);
}

extern "C" bool coffee_data_plane_usb_ota_poc_receive_write(
    uint32_t lease, uint32_t length, uint32_t *received_bytes) {
    if (received_bytes == nullptr || lease == 0 || length == 0 ||
        length > COFFEE_USB_OTA_POC_BLOCK_BYTES) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveWrite;
    command.length = length;
    command.poc_lease = lease;
    portENTER_CRITICAL(&s_lock);
    bool allowed = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_receive_lease == lease &&
        s_usb_ota_poc_receive_buffer != nullptr &&
        !s_usb_ota_poc_receive_failed &&
        !s_usb_ota_poc_http_receive && !s_ota_batch_in_use &&
        s_usb_ota_poc_inflight_job_id == 0;
    if (allowed) {
        command.poc_buffer = s_usb_ota_poc_receive_buffer;
        command.offset = s_usb_ota_poc_received_bytes;
        allowed = command.offset <= s_usb_ota_poc_upload.expected_size_bytes &&
            length <= s_usb_ota_poc_upload.expected_size_bytes - command.offset;
    }
    portEXIT_CRITICAL(&s_lock);
    s_usb_ota_poc_wait_started_us = now_us();
    if (!allowed || !enqueue_usb_ota_poc(&command)) return false;
    uint8_t terminal_state = 0;
    bool completed = wait_usb_ota_poc_command(command.job_id, 30000,
                                               &terminal_state);
    s_usb_ota_poc_storage_wait_us +=
        now_us() - s_usb_ota_poc_wait_started_us;
    if (!completed || terminal_state != 2) return false;
    portENTER_CRITICAL(&s_lock);
    *received_bytes = s_usb_ota_poc_received_bytes;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_usb_ota_poc_receive_finish(
    uint32_t lease, coffee_usb_ota_poc_receive_stats_t *stats,
    coffee_usb_ota_poc_record_t *record) {
    if (lease == 0 || stats == nullptr || record == nullptr) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveFinish;
    command.poc_lease = lease;
    portENTER_CRITICAL(&s_lock);
    const bool allowed = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_receive_lease == lease &&
        s_usb_ota_poc_received_bytes ==
            s_usb_ota_poc_upload.expected_size_bytes &&
        (!s_usb_ota_poc_http_receive ||
         s_usb_ota_poc_http_durable_bytes ==
             s_usb_ota_poc_upload.expected_size_bytes) &&
        !s_ota_batch_in_use &&
        s_usb_ota_poc_inflight_job_id == 0;
    portEXIT_CRITICAL(&s_lock);
    if (!allowed || !enqueue_usb_ota_poc(&command)) return false;
    uint8_t terminal_state = 0;
    const bool completed = wait_usb_ota_poc_command(command.job_id, 60000,
                                                     &terminal_state);
    portENTER_CRITICAL(&s_lock);
    const bool buffer_owned = s_usb_ota_poc_receive_buffer != nullptr &&
        s_usb_ota_poc_receive_lease == lease;
    if (!buffer_owned) s_usb_ota_poc_operation_pending = false;
    portEXIT_CRITICAL(&s_lock);
    if (!completed || terminal_state != 2 || buffer_owned) return false;
    coffee_usb_ota_poc_lookup_t lookup;
    if (!coffee_data_plane_usb_ota_poc_status(&lookup, record) ||
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        record->state != COFFEE_USB_OTA_POC_READY) return false;
    *stats = s_usb_ota_poc_last_receive_stats;
    return true;
}

extern "C" bool coffee_data_plane_usb_ota_poc_receive_abort(uint32_t lease) {
    if (lease == 0 || !usb_ota_poc_receive_lease_matches(lease)) return false;
    portENTER_CRITICAL(&s_lock);
    const bool stream_active = s_ota_batch_in_use;
    portEXIT_CRITICAL(&s_lock);
    if (stream_active) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveAbort;
    command.poc_lease = lease;
    if (!enqueue_usb_ota_poc(&command)) return false;
    uint8_t terminal_state = 0;
    const bool completed = wait_usb_ota_poc_command(command.job_id, 30000,
                                                     &terminal_state);
    portENTER_CRITICAL(&s_lock);
    const bool buffer_owned = s_usb_ota_poc_receive_buffer != nullptr &&
        s_usb_ota_poc_receive_lease == lease;
    if (!buffer_owned) s_usb_ota_poc_operation_pending = false;
    portEXIT_CRITICAL(&s_lock);
    return completed && terminal_state == 2 && !buffer_owned;
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_http_receive_stream(
    const char *transaction_id, uint32_t offset, int socket_fd,
    const uint8_t *prefix, uint16_t prefix_length, uint32_t length) {
    if (!valid_ota_id(transaction_id) || socket_fd < 0 || length == 0 ||
        length > kOtaHttpBatchMaxBytes || prefix_length > sizeof(s_ota_batch_buffer) ||
        prefix_length > length || (prefix_length != 0 && prefix == nullptr)) {
        return 0;
    }
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveHttpStream;
    command.offset = offset;
    command.length = length;
    command.socket_fd = socket_fd;
    command.prefix_length = prefix_length;
    command.poc_http = true;
    coffee_text_copy(command.transaction_id, sizeof(command.transaction_id),
        transaction_id);
    portENTER_CRITICAL(&s_lock);
    const bool allowed = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_http_receive && !s_usb_ota_poc_receive_failed &&
        s_usb_ota_poc_receive_buffer != nullptr &&
        strcmp(s_usb_ota_poc_upload.expected_sha256, transaction_id) == 0 &&
        offset == s_usb_ota_poc_http_durable_bytes &&
        offset <= s_usb_ota_poc_upload.expected_size_bytes &&
        length <= s_usb_ota_poc_upload.expected_size_bytes - offset &&
        s_usb_ota_poc_inflight_job_id == 0 && !s_ota_batch_in_use;
    if (allowed) {
        command.poc_lease = s_usb_ota_poc_receive_lease;
        command.poc_buffer = s_usb_ota_poc_receive_buffer;
        s_ota_batch_in_use = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;
    if (prefix_length != 0)
        memcpy(s_ota_batch_buffer, prefix, prefix_length);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        s_ota_batch_in_use = false;
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    return command.job_id;
}

extern "C" bool coffee_data_plane_usb_ota_poc_http_receive_complete(
    const char *transaction_id) {
    if (!valid_ota_id(transaction_id)) return false;
    uint32_t lease = 0;
    portENTER_CRITICAL(&s_lock);
    const bool allowed = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_http_receive && !s_usb_ota_poc_receive_failed &&
        strcmp(s_usb_ota_poc_upload.expected_sha256, transaction_id) == 0;
    if (allowed) lease = s_usb_ota_poc_receive_lease;
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return false;
    coffee_usb_ota_poc_receive_stats_t stats = {};
    coffee_usb_ota_poc_record_t record = {};
    return coffee_data_plane_usb_ota_poc_receive_finish(
        lease, &stats, &record);
}

extern "C" bool coffee_data_plane_usb_ota_poc_http_receive_abort(
    const char *transaction_id) {
    if (!valid_ota_id(transaction_id)) return false;
    uint32_t lease = 0;
    portENTER_CRITICAL(&s_lock);
    const bool allowed = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_http_receive &&
        strcmp(s_usb_ota_poc_upload.expected_sha256, transaction_id) == 0;
    if (allowed) lease = s_usb_ota_poc_receive_lease;
    portEXIT_CRITICAL(&s_lock);
    return allowed && coffee_data_plane_usb_ota_poc_receive_abort(lease);
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_provision(
    bool machine_off, uint32_t size_bytes, const char *sha256,
    const char *release_id) {
    if (!machine_off || size_bytes == 0 ||
        size_bytes > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES ||
        !valid_ota_id(sha256) || !valid_ota_id(release_id) ||
        s_ota_queue == nullptr) return 0;
    const coffee_usb_ota_poc_lookup_t lookup = usb_ota_poc_lookup_snapshot();
    if (lookup != COFFEE_USB_OTA_POC_LOOKUP_ABSENT &&
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT) return 0;
    if (usb_ota_poc_legacy_work_active()) return 0;
    OtaCommand command = {};
    command.kind = kOtaCommandPocProvision;
    command.size_bytes = size_bytes;
    coffee_text_copy(command.sha256, sizeof(command.sha256), sha256);
    coffee_text_copy(command.release_id, sizeof(command.release_id), release_id);
    portENTER_CRITICAL(&s_lock);
    const uint8_t ota_state = s_ota_upload.state;
    const bool legacy_work_pending = s_ota_restore_or_begin_pending ||
        s_ota_batch_in_use || ota_state == kOtaQueued ||
        ota_state == kOtaReceiving || ota_state == kOtaVerifying ||
        ota_state == kOtaActivating || ota_state == kOtaRebooting;
    if (s_usb_ota_poc_operation_pending || legacy_work_pending ||
        s_usb_ota_poc_status_lookup != lookup) {
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    s_usb_ota_poc_operation_pending = true;
    portEXIT_CRITICAL(&s_lock);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        s_usb_ota_poc_operation_pending = false;
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    return command.job_id;
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_activate(
    bool machine_off) {
    coffee_usb_ota_poc_record_t record = {};
    coffee_usb_ota_poc_lookup_t lookup;
    if (!machine_off ||
        !coffee_data_plane_usb_ota_poc_status(&lookup, &record) ||
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        record.state != COFFEE_USB_OTA_POC_READY) return 0;
    const uint8_t candidate_slot = record.good_slot ^ 1U;
    const coffee_usb_ota_poc_slot_t *candidate = &record.slots[candidate_slot];
    return coffee_data_plane_usb_ota_poc_activate_expected(
        true, record.generation, candidate_slot, candidate->size_bytes,
        candidate->sha256, candidate->release_id);
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_activate_expected(
    bool machine_off, uint32_t expected_generation, uint8_t expected_slot,
    uint32_t expected_size_bytes, const char *expected_sha256,
    const char *expected_release_id) {
    if (!machine_off || s_ota_queue == nullptr || expected_slot >= 2U ||
        expected_generation == 0 || expected_size_bytes == 0 ||
        !valid_ota_id(expected_sha256) || !valid_ota_id(expected_release_id) ||
        usb_ota_poc_lookup_snapshot() != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        usb_ota_poc_legacy_work_active()) return 0;
    coffee_usb_ota_poc_record_t record = {};
    coffee_usb_ota_poc_lookup_t lookup;
    if (!coffee_data_plane_usb_ota_poc_status(&lookup, &record) ||
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        !coffee_usb_ota_poc_candidate_matches(&record, expected_generation,
            expected_slot, expected_size_bytes, expected_sha256,
            expected_release_id)) return 0;
    OtaCommand command = {};
    command.kind = kOtaCommandPocActivate;
    command.machine_off = true;
    command.expected_generation = expected_generation;
    command.poc_target_slot = expected_slot;
    command.size_bytes = expected_size_bytes;
    coffee_text_copy(command.sha256, sizeof(command.sha256), expected_sha256);
    coffee_text_copy(command.release_id, sizeof(command.release_id),
        expected_release_id);
    portENTER_CRITICAL(&s_lock);
    const uint8_t ota_state = s_ota_upload.state;
    const bool legacy_work_pending = s_ota_restore_or_begin_pending ||
        s_ota_batch_in_use || ota_state == kOtaQueued ||
        ota_state == kOtaReceiving || ota_state == kOtaVerifying ||
        ota_state == kOtaActivating || ota_state == kOtaRebooting;
    if (s_usb_ota_poc_operation_pending || legacy_work_pending ||
        s_usb_ota_poc_receive_active ||
        s_usb_ota_poc_inflight_job_id != 0 ||
        s_usb_ota_poc_status_lookup != lookup ||
        !coffee_usb_ota_poc_candidate_matches(
            &s_usb_ota_poc_status_record, expected_generation, expected_slot,
            expected_size_bytes, expected_sha256, expected_release_id)) {
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    s_usb_ota_poc_operation_pending = true;
    portEXIT_CRITICAL(&s_lock);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        s_usb_ota_poc_operation_pending = false;
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    return command.job_id;
}

extern "C" uint32_t coffee_data_plane_ota_upload_begin(
    const char *transaction_id, uint32_t size_bytes, const char *sha256,
    const char *release_id) {
    if (usb_ota_poc_blocks_legacy_ota()) {
        return 0;
    }
    if (!valid_ota_id(transaction_id) || !valid_ota_id(sha256) ||
        !valid_ota_id(release_id) || size_bytes == 0 ||
        size_bytes > COFFEE_OTA_MAIN_SLOT_BYTES || s_ota_queue == nullptr) {
        return 0;
    }
    portENTER_CRITICAL(&s_lock);
    bool same = strcmp(s_ota_upload.transaction_id, transaction_id) == 0 &&
        strcmp(s_ota_upload.sha256, sha256) == 0 &&
        strcmp(s_ota_upload.release_id, release_id) == 0 &&
        s_ota_upload.size_bytes == size_bytes;
    uint8_t current_state = s_ota_upload.state;
    uint32_t existing_job = s_ota_begin_job_id;
    // A staged file is immutable and quiescent. Starting a different upload
    // preserves that file and its journal; it cannot replay its activation.
    bool other_active = !same && current_state != kOtaStaged && current_state != kOtaIdle &&
        current_state != kOtaFailed && current_state != kOtaConfirmed;
    bool restore_pending = s_ota_restore_or_begin_pending;
    portEXIT_CRITICAL(&s_lock);
    if (restore_pending) return 0;
    if (same && existing_job != 0) return existing_job;
    if (other_active) return 0;

    OtaCommand command = {};
    command.kind = kOtaCommandBegin;
    command.size_bytes = size_bytes;
    coffee_text_copy(command.transaction_id, sizeof(command.transaction_id),
        transaction_id);
    coffee_text_copy(command.sha256, sizeof(command.sha256), sha256);
    coffee_text_copy(command.release_id, sizeof(command.release_id), release_id);
    portENTER_CRITICAL(&s_lock);
    if (s_ota_restore_or_begin_pending) {
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    s_ota_restore_or_begin_pending = true;
    memset(&s_ota_upload, 0, sizeof(s_ota_upload));
    coffee_text_copy(s_ota_upload.transaction_id, sizeof(s_ota_upload.transaction_id),
        transaction_id);
    coffee_text_copy(s_ota_upload.sha256, sizeof(s_ota_upload.sha256), sha256);
    coffee_text_copy(s_ota_upload.release_id, sizeof(s_ota_upload.release_id),
        release_id);
    s_ota_upload.size_bytes = size_bytes;
    s_ota_upload.state = kOtaQueued;
    s_display_ota_rebooting_ack[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        s_ota_restore_or_begin_pending = false;
        portEXIT_CRITICAL(&s_lock);
        set_ota_state(kOtaFailed, "native OTA queue is full");
        return 0;
    }
    portENTER_CRITICAL(&s_lock);
    s_ota_begin_job_id = command.job_id;
    s_ota_restore_or_begin_pending = false;
    portEXIT_CRITICAL(&s_lock);
    return command.job_id;
}

extern "C" uint32_t coffee_data_plane_ota_candidate_restore(
    const char *transaction_id, uint32_t size_bytes, const char *sha256,
    const char *release_id) {
    if (usb_ota_poc_blocks_legacy_ota()) {
        return 0;
    }
    if (!valid_ota_id(transaction_id) || !valid_ota_id(sha256) ||
        !valid_ota_id(release_id) || size_bytes == 0 ||
        size_bytes > COFFEE_OTA_MAIN_SLOT_BYTES || s_ota_queue == nullptr) {
        return 0;
    }
    portENTER_CRITICAL(&s_lock);
    uint8_t current_state = s_ota_upload.state;
    bool allowed_state = current_state == kOtaIdle ||
        current_state == kOtaStaged || current_state == kOtaConfirmed;
    bool allowed = allowed_state && !s_ota_restore_or_begin_pending &&
        !s_ota_batch_in_use;
    if (allowed) s_ota_restore_or_begin_pending = true;
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;

    OtaCommand command = {};
    command.kind = kOtaCommandCandidateRestore;
    command.size_bytes = size_bytes;
    coffee_text_copy(command.transaction_id, sizeof(command.transaction_id),
        transaction_id);
    coffee_text_copy(command.sha256, sizeof(command.sha256), sha256);
    coffee_text_copy(command.release_id, sizeof(command.release_id), release_id);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        s_ota_restore_or_begin_pending = false;
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    return command.job_id;
}

extern "C" uint32_t coffee_data_plane_ota_upload_stream(
    const char *transaction_id, uint32_t offset, int socket_fd,
    const uint8_t *prefix, uint16_t prefix_length, uint32_t length) {
    if (usb_ota_poc_blocks_legacy_ota()) {
        return 0;
    }
    if (!valid_ota_id(transaction_id) || socket_fd < 0 || length == 0 ||
        length > 1024U * 1024U || prefix_length > 512 || prefix_length > length ||
        s_ota_queue == nullptr) return 0;
    portENTER_CRITICAL(&s_lock);
    bool allowed = s_ota_upload.state == kOtaReceiving &&
        strcmp(s_ota_upload.transaction_id, transaction_id) == 0 &&
        offset == s_ota_upload.received_bytes && offset <= s_ota_upload.size_bytes &&
        length <= s_ota_upload.size_bytes - offset && !s_ota_batch_in_use;
    if (allowed) s_ota_batch_in_use = true;
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;
    OtaCommand command = {};
    command.kind = kOtaCommandStream;
    command.offset = offset; command.length = length;
    command.socket_fd = socket_fd; command.prefix_length = prefix_length;
    coffee_text_copy(command.transaction_id, sizeof(command.transaction_id),
        transaction_id);
    if (prefix_length) memcpy(s_ota_batch_buffer, prefix, prefix_length);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        s_ota_batch_in_use = false;
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    return command.job_id;
}

extern "C" uint32_t coffee_data_plane_ota_upload_complete(
    const char *transaction_id) {
    if (usb_ota_poc_blocks_legacy_ota()) {
        return 0;
    }
    if (!valid_ota_id(transaction_id) || s_ota_queue == nullptr) return 0;
    portENTER_CRITICAL(&s_lock);
    bool allowed = s_ota_upload.state == kOtaReceiving &&
        strcmp(s_ota_upload.transaction_id, transaction_id) == 0 &&
        s_ota_upload.received_bytes == s_ota_upload.size_bytes;
    if (allowed) s_ota_upload.state = kOtaVerifying;
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;
    OtaCommand command = {};
    command.kind = kOtaCommandComplete;
    coffee_text_copy(command.transaction_id, sizeof(command.transaction_id),
        transaction_id);
    if (!enqueue_ota(&command)) {
        set_ota_state(kOtaFailed, "native OTA queue is full");
        return 0;
    }
    return command.job_id;
}

extern "C" uint32_t coffee_data_plane_ota_activate(
    const char *transaction_id, bool machine_off) {
    if (usb_ota_poc_blocks_legacy_ota()) {
        return 0;
    }
    if (!valid_ota_id(transaction_id) || !machine_off || s_ota_queue == nullptr) {
        return 0;
    }
    uint64_t now = now_us();
    char candidate_release_id[COFFEE_OTA_ID_BYTES] = {};
    portENTER_CRITICAL(&s_lock);
    uint64_t last_activity = s_last_uart_activity_us;
    bool allowed = s_ota_upload.state == kOtaStaged &&
        strcmp(s_ota_upload.transaction_id, transaction_id) == 0 &&
        valid_ota_id(s_ota_upload.release_id) &&
        now >= last_activity && now - last_activity >= 30000000ULL &&
        !s_ota_restore_or_begin_pending;
    if (allowed) {
        memcpy(candidate_release_id, s_ota_upload.release_id,
               sizeof(candidate_release_id));
        candidate_release_id[sizeof(candidate_release_id) - 1U] = '\0';
    }
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;
    OtaCommand command = {};
    command.kind = kOtaCommandActivate;
    command.machine_off = true;
    coffee_text_copy(command.transaction_id, sizeof(command.transaction_id),
        transaction_id);
    coffee_text_copy(command.release_id, sizeof(command.release_id),
        candidate_release_id);
    if (!enqueue_ota(&command)) return 0;
    set_ota_state(kOtaActivating);
    return command.job_id;
}

static void copy_poc_upload_identity(
    coffee_ota_upload_status_t *status, uint8_t slot,
    const coffee_usb_ota_poc_record_t *record) {
    if (status == nullptr || record == nullptr || slot >= 2U) return;
    const coffee_usb_ota_poc_slot_t *identity = &record->slots[slot];
    coffee_text_copy(status->transaction_id, sizeof(status->transaction_id),
        identity->sha256);
    coffee_text_copy(status->sha256, sizeof(status->sha256), identity->sha256);
    coffee_text_copy(status->release_id, sizeof(status->release_id),
        identity->release_id);
    status->size_bytes = identity->size_bytes;
    status->received_bytes = identity->size_bytes;
    status->slot = slot;
}

static bool dual_slot_ota_status(const char *transaction_id,
                                 coffee_ota_upload_status_t *status) {
    coffee_usb_ota_poc_lookup_t lookup;
    coffee_usb_ota_poc_record_t record = {};
    if (!coffee_data_plane_usb_ota_poc_status(&lookup, &record) ||
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT ||
        !coffee_usb_ota_poc_record_valid(&record)) return false;

    memset(status, 0, sizeof(*status));
    status->backend = COFFEE_OTA_BACKEND_DUAL_SLOT;
    status->generation = record.generation;
    status->authority_state = record.state;
    status->good_slot = record.good_slot;

    const bool has_id = transaction_id != nullptr && transaction_id[0] != '\0';
    bool receive_active = false;
    bool receive_failed = false;
    uint32_t received_bytes = 0;
    uint32_t receive_size = 0;
    uint32_t receive_generation = record.generation;
    uint8_t receive_slot = 0;
    char receive_sha[COFFEE_OTA_ID_BYTES] = {};
    char receive_release[COFFEE_OTA_ID_BYTES] = {};
    portENTER_CRITICAL(&s_lock);
    receive_active = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_http_receive &&
        s_usb_ota_poc_receive_buffer != nullptr;
    receive_failed = s_usb_ota_poc_receive_failed;
    if (receive_active) {
        receive_size = s_usb_ota_poc_upload.expected_size_bytes;
        received_bytes = s_usb_ota_poc_http_durable_bytes;
        receive_slot = s_usb_ota_poc_target_slot;
        coffee_text_copy(receive_sha, sizeof(receive_sha),
            s_usb_ota_poc_upload.expected_sha256);
        coffee_text_copy(receive_release, sizeof(receive_release),
            s_usb_ota_poc_upload.expected_release_id);
    }
    portEXIT_CRITICAL(&s_lock);

    if (receive_active && (!has_id || strcmp(transaction_id, receive_sha) == 0)) {
        coffee_text_copy(status->transaction_id, sizeof(status->transaction_id),
            receive_sha);
        coffee_text_copy(status->sha256, sizeof(status->sha256), receive_sha);
        coffee_text_copy(status->release_id, sizeof(status->release_id),
            receive_release);
        status->size_bytes = receive_size;
        status->received_bytes = received_bytes;
        status->generation = receive_generation;
        status->slot = receive_slot;
        status->state = receive_failed ? kOtaFailed : kOtaReceiving;
        if (receive_failed) {
            coffee_text_copy(status->error, sizeof(status->error),
                "dual-slot receive failed; start a fresh transfer");
        }
        return true;
    }

    int selected = -1;
    if (has_id) {
        const uint8_t candidate = record.good_slot ^ 1U;
        // Reinstalling an image can leave the same identity in both slots.
        if (record.state == COFFEE_USB_OTA_POC_GOOD &&
            strcmp(record.slots[record.good_slot].sha256, transaction_id) == 0) {
            selected = record.good_slot;
        } else if (record.slots[candidate].size_bytes != 0 &&
            strcmp(record.slots[candidate].sha256, transaction_id) == 0) {
            selected = candidate;
        } else if (record.slots[record.good_slot].size_bytes != 0 &&
                   strcmp(record.slots[record.good_slot].sha256,
                          transaction_id) == 0) {
            selected = record.good_slot;
        }
    } else if (record.state == COFFEE_USB_OTA_POC_READY ||
               record.state == COFFEE_USB_OTA_POC_PENDING ||
               record.state == COFFEE_USB_OTA_POC_ROLLBACK) {
        selected = record.good_slot ^ 1U;
    } else {
        selected = record.good_slot;
    }
    if (selected < 0 || record.slots[selected].size_bytes == 0) {
        status->state = kOtaIdle;
        return true;
    }
    copy_poc_upload_identity(status, static_cast<uint8_t>(selected), &record);
    if (record.state == COFFEE_USB_OTA_POC_READY &&
        selected == (record.good_slot ^ 1U)) {
        status->state = kOtaStaged;
    } else if (record.state == COFFEE_USB_OTA_POC_PENDING &&
               selected == (record.good_slot ^ 1U)) {
        status->state = kOtaActivating;
    } else if (record.state == COFFEE_USB_OTA_POC_GOOD &&
               selected == record.good_slot) {
        status->state = kOtaConfirmed;
    } else {
        status->state = kOtaFailed;
    }
    return true;
}

extern "C" bool coffee_data_plane_ota_status(
    const char *transaction_id, coffee_ota_upload_status_t *status) {
    if (status == nullptr) return false;
    const coffee_usb_ota_poc_lookup_t poc_lookup = usb_ota_poc_lookup_snapshot();
    if (poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT) {
        return dual_slot_ota_status(transaction_id, status);
    }
    if (poc_lookup != COFFEE_USB_OTA_POC_LOOKUP_ABSENT) return false;
    portENTER_CRITICAL(&s_lock);
    if (transaction_id != nullptr && transaction_id[0] != '\0' &&
        strcmp(transaction_id, s_ota_upload.transaction_id) != 0) {
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    *status = s_ota_upload;
    status->backend = COFFEE_OTA_BACKEND_LEGACY;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" uint32_t coffee_data_plane_ota_confirm_boot(
    const char *release_id) {
    if (!valid_ota_id(release_id) || s_ota_queue == nullptr) return 0;
    portENTER_CRITICAL(&s_lock);
    bool restore_pending = s_ota_restore_or_begin_pending;
    portEXIT_CRITICAL(&s_lock);
    if (restore_pending) return 0;
    OtaCommand command = {};
    command.kind = kOtaCommandConfirm;
    coffee_text_copy(command.release_id, sizeof(command.release_id), release_id);
    return enqueue_ota(&command) ? command.job_id : 0;
}
