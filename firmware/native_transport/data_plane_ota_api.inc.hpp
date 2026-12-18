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

#include "usb_receiver_api.inc.hpp"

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
    if (legacy_work_pending ||
        s_usb_ota_poc_status_lookup != lookup || !coffee_receive_control(true)) {
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        coffee_receive_control(false);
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
    if (legacy_work_pending ||
        s_usb_ota_poc_status_lookup != lookup ||
        !coffee_usb_ota_poc_candidate_matches(
            &s_usb_ota_poc_status_record, expected_generation, expected_slot,
            expected_size_bytes, expected_sha256, expected_release_id) ||
        !coffee_receive_control(true)) {
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!enqueue_ota(&command)) {
        portENTER_CRITICAL(&s_lock);
        coffee_receive_control(false);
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
    bool failed = false;
    uint32_t durable = 0;
    const bool receiving = coffee_receive_snapshot(&upload, &durable, &failed);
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
