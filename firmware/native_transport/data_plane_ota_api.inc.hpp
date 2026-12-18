extern "C" bool coffee_data_plane_job(uint32_t job_id, coffee_data_job_t *job) {
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_read(job_id, job);
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" bool coffee_data_plane_job_payload(
    uint32_t job_id, uint32_t offset, uint8_t *bytes, uint16_t capacity,
    uint16_t *length, uint16_t *total_length) {
    portENTER_CRITICAL(&s_lock);
    const bool found = coffee_job_page(job_id, offset, bytes, capacity, length, total_length);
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
        !s_usb_ota_poc_http_receive && !coffee_update_streaming() &&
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
        !coffee_update_streaming() &&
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
    const bool stream_active = coffee_update_streaming();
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
        s_usb_ota_poc_inflight_job_id == 0 && coffee_update_usb_stream(true);
    if (allowed) {
        command.poc_lease = s_usb_ota_poc_receive_lease;
        command.poc_buffer = s_usb_ota_poc_receive_buffer;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;
    if (prefix_length != 0)
        memcpy(s_ota_batch_buffer, prefix, prefix_length);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        coffee_update_usb_stream(false);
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
    const bool legacy_work_pending = usb_ota_poc_legacy_work_active_locked();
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
    const bool legacy_work_pending = usb_ota_poc_legacy_work_active_locked();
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

static uint32_t submit_update(OtaCommand &command, const uint8_t *prefix = nullptr) {
    if (s_ota_queue == nullptr || (command.prefix_length && !prefix)) return 0;
    const auto now = now_us();
    portENTER_CRITICAL(&s_lock);
    const bool submit = coffee_update_admit(&command,
        s_usb_ota_poc_operation_pending ||
            s_usb_ota_poc_status_lookup != COFFEE_USB_OTA_POC_LOOKUP_ABSENT,
        now, s_last_uart_activity_us);
    portEXIT_CRITICAL(&s_lock);
    if (!submit) return command.job_id;
    if (command.prefix_length) memcpy(s_ota_batch_buffer, prefix, command.prefix_length);
    const bool sent = enqueue_ota(&command);
    portENTER_CRITICAL(&s_lock);
    coffee_update_delivered(&command, sent);
    portEXIT_CRITICAL(&s_lock);
    return sent ? command.job_id : 0;
}

static uint32_t submit_image(uint8_t kind, const char *transaction_id,
    uint32_t size_bytes, const char *sha256, const char *release_id) {
    OtaCommand command = {};
    command.kind = kind;
    command.size_bytes = size_bytes;
    if (!coffee_update_id(transaction_id, command.transaction_id) ||
        !coffee_update_id(sha256, command.sha256) ||
        !coffee_update_id(release_id, command.release_id)) return 0;
    return submit_update(command);
}

extern "C" uint32_t coffee_data_plane_ota_upload_begin(
    const char *transaction_id, uint32_t size_bytes, const char *sha256,
    const char *release_id) {
    return submit_image(kOtaCommandBegin, transaction_id, size_bytes, sha256, release_id);
}

extern "C" uint32_t coffee_data_plane_ota_candidate_restore(
    const char *transaction_id, uint32_t size_bytes, const char *sha256,
    const char *release_id) {
    return submit_image(kOtaCommandCandidateRestore, transaction_id, size_bytes, sha256, release_id);
}

extern "C" uint32_t coffee_data_plane_ota_upload_stream(
    const char *transaction_id, uint32_t offset, int socket_fd,
    const uint8_t *prefix, uint16_t prefix_length, uint32_t length) {
    OtaCommand command = {};
    command.kind = kOtaCommandStream;
    command.offset = offset;
    command.socket_fd = socket_fd;
    command.length = length;
    command.prefix_length = prefix_length;
    if (!coffee_update_id(transaction_id, command.transaction_id)) return 0;
    return submit_update(command, prefix);
}

extern "C" uint32_t coffee_data_plane_ota_upload_complete(const char *transaction_id) {
    OtaCommand command = {};
    command.kind = kOtaCommandComplete;
    if (!coffee_update_id(transaction_id, command.transaction_id)) return 0;
    return submit_update(command);
}

extern "C" uint32_t coffee_data_plane_ota_activate(
    const char *transaction_id, bool machine_off) {
    OtaCommand command = {};
    command.kind = kOtaCommandActivate;
    command.machine_off = machine_off;
    if (!coffee_update_id(transaction_id, command.transaction_id)) return 0;
    return submit_update(command);
}

static bool dual_slot_ota_status(const char *transaction_id,
                                 coffee_ota_upload_status_t *status) {
    coffee_usb_ota_poc_record_t record = {};
    coffee_usb_ota_poc_upload_t upload = {};
    portENTER_CRITICAL(&s_lock);
    const auto lookup = s_usb_ota_poc_status_lookup;
    record = s_usb_ota_poc_status_record;
    const bool receiving = s_usb_ota_poc_receive_active &&
        s_usb_ota_poc_http_receive && s_usb_ota_poc_receive_buffer != nullptr;
    if (receiving) upload = s_usb_ota_poc_upload;
    const bool failed = s_usb_ota_poc_receive_failed;
    const uint32_t durable = s_usb_ota_poc_http_durable_bytes;
    portEXIT_CRITICAL(&s_lock);
    return lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT &&
        coffee_update_dual_status(&record, transaction_id,
            receiving ? &upload : nullptr, durable, failed, status);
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
    const bool found = s_usb_ota_poc_status_lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT &&
        coffee_update_status(transaction_id, status);
    portEXIT_CRITICAL(&s_lock);
    return found;
}

extern "C" uint32_t coffee_data_plane_ota_confirm_boot(
    const char *release_id) {
    OtaCommand command = {};
    command.kind = kOtaCommandConfirm;
    if (!coffee_update_id(release_id, command.release_id)) return 0;
    return submit_update(command);
}
