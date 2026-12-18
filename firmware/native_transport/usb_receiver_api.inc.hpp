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
        !coffee_receive_confirmed(current.slots[current.good_slot].release_id)) return false;

    uint8_t *allocated = allocate_usb_ota_poc_receive_buffer();
    if (allocated == nullptr) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveBegin;
    command.size_bytes = size_bytes;
    command.machine_off = machine_off;
    command.expected_generation = current.generation;
    command.fail_candidate_boot = fail_candidate_boot;
    command.poc_http = http_receive;
    coffee_text_copy(command.sha256, sizeof(command.sha256), sha256);
    coffee_text_copy(command.release_id, sizeof(command.release_id), release_id);

    if (!enqueue_usb_ota_poc(&command, allocated)) {
        heap_caps_free(allocated);
        return false;
    }
    *lease = command.poc_lease;
    if (!wait_usb_ota_poc_command(command, 30000)) return false;
    *buffer = allocated;
    *target_slot = command.poc_target_slot;
    *generation = command.expected_generation;
    return true;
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
    const auto started = now_us();
    if (!enqueue_usb_ota_poc(&command) ||
        !wait_usb_ota_poc_command(command, 30000, started)) return false;
    *received_bytes = command.offset;
    return true;
}

extern "C" bool coffee_data_plane_usb_ota_poc_receive_finish(
    uint32_t lease, coffee_usb_ota_poc_receive_stats_t *stats,
    coffee_usb_ota_poc_record_t *record) {
    if (lease == 0 || stats == nullptr || record == nullptr) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveFinish;
    command.poc_lease = lease;
    return enqueue_usb_ota_poc(&command) &&
        wait_usb_ota_poc_command(command, 60000, 0, stats, record);
}

extern "C" bool coffee_data_plane_usb_ota_poc_receive_abort(uint32_t lease) {
    if (lease == 0) return false;
    OtaCommand command = {};
    command.kind = kOtaCommandPocReceiveAbort;
    command.poc_lease = lease;
    return enqueue_usb_ota_poc(&command) &&
        wait_usb_ota_poc_command(command, 30000);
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
    const bool allowed = coffee_receive_stream(&command);
    portEXIT_CRITICAL(&s_lock);
    if (!allowed) return 0;
    if (prefix_length != 0)
        memcpy(s_ota_batch_buffer, prefix, prefix_length);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        coffee_receive_synced(command.poc_lease, false);
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    return command.job_id;
}

extern "C" bool coffee_data_plane_usb_ota_poc_http_receive_complete(
    const char *transaction_id) {
    if (!valid_ota_id(transaction_id)) return false;
    portENTER_CRITICAL(&s_lock);
    const uint32_t lease = coffee_receive_http(transaction_id, false);
    portEXIT_CRITICAL(&s_lock);
    if (!lease) return false;
    coffee_usb_ota_poc_receive_stats_t stats = {};
    coffee_usb_ota_poc_record_t record = {};
    return coffee_data_plane_usb_ota_poc_receive_finish(
        lease, &stats, &record);
}

extern "C" bool coffee_data_plane_usb_ota_poc_http_receive_abort(
    const char *transaction_id) {
    if (!valid_ota_id(transaction_id)) return false;
    portENTER_CRITICAL(&s_lock);
    const uint32_t lease = coffee_receive_http(transaction_id, true);
    portEXIT_CRITICAL(&s_lock);
    return lease && coffee_data_plane_usb_ota_poc_receive_abort(lease);
}

static uint32_t submit_slot_control(OtaCommand &command, const char *sha256,
                                    const char *release) {
    if (!coffee_update_id(sha256, command.sha256) ||
        !coffee_update_id(release, command.release_id)) return 0;
    portENTER_CRITICAL(&s_lock);
    const auto lookup = s_usb_ota_poc_status_lookup;
    const bool reserved = coffee_receive_reserve(&command,
        lookup == COFFEE_USB_OTA_POC_LOOKUP_PRESENT ? &s_usb_ota_poc_status_record : nullptr,
        lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT);
    portEXIT_CRITICAL(&s_lock);
    if (!reserved) return 0;
    if (enqueue_ota(&command)) return command.job_id;
    portENTER_CRITICAL(&s_lock);
    coffee_receive_control(false);
    portEXIT_CRITICAL(&s_lock);
    return 0;
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_provision(
    bool machine_off, uint32_t size_bytes, const char *sha256, const char *release_id) {
    OtaCommand command = {};
    command.kind = kOtaCommandPocProvision;
    command.size_bytes = size_bytes;
    command.machine_off = machine_off;
    return submit_slot_control(command, sha256, release_id);
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_activate(bool machine_off) {
    coffee_usb_ota_poc_record_t record = {};
    coffee_usb_ota_poc_lookup_t lookup;
    if (!coffee_data_plane_usb_ota_poc_status(&lookup, &record) ||
        lookup != COFFEE_USB_OTA_POC_LOOKUP_PRESENT || record.good_slot > 1) return 0;
    const uint8_t slot = record.good_slot ^ 1U;
    const auto &candidate = record.slots[slot];
    return coffee_data_plane_usb_ota_poc_activate_expected(machine_off,
        record.generation, slot, candidate.size_bytes, candidate.sha256, candidate.release_id);
}

extern "C" uint32_t coffee_data_plane_usb_ota_poc_activate_expected(
    bool machine_off, uint32_t expected_generation, uint8_t expected_slot,
    uint32_t expected_size_bytes, const char *expected_sha256,
    const char *expected_release_id) {
    OtaCommand command = {};
    command.kind = kOtaCommandPocActivate;
    command.machine_off = machine_off;
    command.expected_generation = expected_generation;
    command.poc_target_slot = expected_slot;
    command.size_bytes = expected_size_bytes;
    return submit_slot_control(command, expected_sha256, expected_release_id);
}
