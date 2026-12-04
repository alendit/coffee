#include "usb_ota_poc.h"

#include <stddef.h>
#include <string.h>

static const uint8_t kMagic[8] = {'C', 'F', 'S', 'L', 'O', 'T', '0', '1'};

static bool is_hex_id(const char *value) {
    if (value == NULL || strnlen(value, 65U) != 64U) return false;
    for (size_t i = 0; i < 64U; ++i) {
        const char c = value[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

static bool slot_empty(const coffee_usb_ota_poc_slot_t *slot) {
    return slot->size_bytes == 0 && slot->sha256[0] == '\0' &&
        slot->release_id[0] == '\0';
}

static bool slot_valid(const coffee_usb_ota_poc_slot_t *slot) {
    return slot != NULL && slot->size_bytes > 0 &&
        slot->size_bytes <= COFFEE_USB_OTA_POC_MAIN_MAX_BYTES &&
        is_hex_id(slot->sha256) && is_hex_id(slot->release_id);
}

static void clear_slot(coffee_usb_ota_poc_slot_t *slot) {
    memset(slot, 0, sizeof(*slot));
}

static bool generation_available(const coffee_usb_ota_poc_record_t *record) {
    return record != NULL && record->generation != UINT32_MAX;
}

static bool fill_slot(coffee_usb_ota_poc_slot_t *slot, uint32_t size_bytes,
                      const char *sha256, const char *release_id) {
    if (slot == NULL || size_bytes == 0 ||
        size_bytes > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES ||
        !is_hex_id(sha256) || !is_hex_id(release_id)) return false;
    memset(slot, 0, sizeof(*slot));
    slot->size_bytes = size_bytes;
    memcpy(slot->sha256, sha256, 65U);
    memcpy(slot->release_id, release_id, 65U);
    return true;
}

uint32_t coffee_usb_ota_poc_crc32(
    const coffee_usb_ota_poc_record_t *record) {
    if (record == NULL) return 0;
    uint32_t crc = UINT32_C(0xffffffff);
    const uint8_t *bytes = (const uint8_t *)record;
    for (size_t i = 0; i < offsetof(coffee_usb_ota_poc_record_t, crc32); ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (UINT32_C(0xedb88320) & mask);
        }
    }
    return ~crc;
}

void coffee_usb_ota_poc_seal(coffee_usb_ota_poc_record_t *record) {
    if (record == NULL) return;
    memcpy(record->magic, kMagic, sizeof(kMagic));
    record->version = 1U;
    record->record_bytes = (uint16_t)sizeof(*record);
    record->reserved = 0;
    record->crc32 = coffee_usb_ota_poc_crc32(record);
}

bool coffee_usb_ota_poc_record_valid(
    const coffee_usb_ota_poc_record_t *record) {
    if (record == NULL || memcmp(record->magic, kMagic, sizeof(kMagic)) != 0 ||
        record->version != 1U || record->record_bytes != sizeof(*record) ||
        record->generation == 0 || record->good_slot >= 2U ||
        record->fail_candidate_boot > 1U || record->reserved != 0 ||
        record->crc32 != coffee_usb_ota_poc_crc32(record) ||
        !slot_valid(&record->slots[record->good_slot])) return false;

    const uint8_t other = record->good_slot ^ 1U;
    switch (record->state) {
        case COFFEE_USB_OTA_POC_GOOD:
            return record->fail_candidate_boot == 0 &&
                (slot_empty(&record->slots[other]) ||
                 slot_valid(&record->slots[other]));
        case COFFEE_USB_OTA_POC_READY:
        case COFFEE_USB_OTA_POC_PENDING:
            return slot_valid(&record->slots[other]);
        case COFFEE_USB_OTA_POC_ROLLBACK:
            return record->fail_candidate_boot == 0 &&
                slot_valid(&record->slots[other]);
        default:
            return false;
    }
}

bool coffee_usb_ota_poc_record_init(
    coffee_usb_ota_poc_record_t *record, uint32_t size_bytes,
    const char *sha256, const char *release_id) {
    if (record == NULL) return false;
    memset(record, 0, sizeof(*record));
    record->generation = 1U;
    record->state = COFFEE_USB_OTA_POC_GOOD;
    record->good_slot = 0;
    if (!fill_slot(&record->slots[0], size_bytes, sha256, release_id)) {
        memset(record, 0, sizeof(*record));
        return false;
    }
    coffee_usb_ota_poc_seal(record);
    return coffee_usb_ota_poc_record_valid(record);
}

bool coffee_usb_ota_poc_begin_upload(
    coffee_usb_ota_poc_record_t *record, uint32_t expected_size_bytes,
    const char *expected_sha256, const char *expected_release_id,
    bool fail_candidate_boot, coffee_usb_ota_poc_upload_t *upload) {
    if (!coffee_usb_ota_poc_record_valid(record) || upload == NULL ||
        !generation_available(record) ||
        expected_size_bytes == 0 ||
        expected_size_bytes > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES ||
        !is_hex_id(expected_sha256) || !is_hex_id(expected_release_id) ||
        (record->state != COFFEE_USB_OTA_POC_GOOD &&
         record->state != COFFEE_USB_OTA_POC_READY)) return false;
    const uint8_t target = record->good_slot ^ 1U;
    record->state = COFFEE_USB_OTA_POC_GOOD;
    record->fail_candidate_boot = 0;
    clear_slot(&record->slots[target]);
    ++record->generation;
    coffee_usb_ota_poc_seal(record);
    memset(upload, 0, sizeof(*upload));
    upload->expected_size_bytes = expected_size_bytes;
    memcpy(upload->expected_sha256, expected_sha256, 65U);
    memcpy(upload->expected_release_id, expected_release_id, 65U);
    upload->target_slot = target;
    upload->fail_candidate_boot = fail_candidate_boot ? 1U : 0U;
    return coffee_usb_ota_poc_record_valid(record);
}

bool coffee_usb_ota_poc_finish_upload(
    coffee_usb_ota_poc_record_t *record,
    const coffee_usb_ota_poc_upload_t *upload, uint32_t actual_size_bytes,
    const char *actual_sha256, const char *actual_release_id) {
    if (!coffee_usb_ota_poc_record_valid(record) ||
        record->state != COFFEE_USB_OTA_POC_GOOD || upload == NULL ||
        !generation_available(record) ||
        upload->target_slot != (record->good_slot ^ 1U) ||
        upload->fail_candidate_boot > 1U ||
        actual_size_bytes != upload->expected_size_bytes ||
        actual_sha256 == NULL || actual_release_id == NULL ||
        strcmp(actual_sha256, upload->expected_sha256) != 0 ||
        strcmp(actual_release_id, upload->expected_release_id) != 0) return false;
    const uint8_t target = record->good_slot ^ 1U;
    if (!slot_empty(&record->slots[target]) ||
        !fill_slot(&record->slots[target], actual_size_bytes, actual_sha256,
                   actual_release_id)) {
        return false;
    }
    record->state = COFFEE_USB_OTA_POC_READY;
    record->fail_candidate_boot = upload->fail_candidate_boot;
    ++record->generation;
    coffee_usb_ota_poc_seal(record);
    return coffee_usb_ota_poc_record_valid(record);
}

bool coffee_usb_ota_poc_candidate_matches(
    const coffee_usb_ota_poc_record_t *record, uint32_t expected_generation,
    uint8_t expected_slot, uint32_t expected_size_bytes,
    const char *expected_sha256, const char *expected_release_id) {
    if (!coffee_usb_ota_poc_record_valid(record) ||
        record->state != COFFEE_USB_OTA_POC_READY ||
        record->generation != expected_generation ||
        expected_slot >= COFFEE_USB_OTA_POC_SLOT_COUNT ||
        expected_slot != (record->good_slot ^ 1U) ||
        expected_size_bytes == 0 || !is_hex_id(expected_sha256) ||
        !is_hex_id(expected_release_id)) return false;
    const coffee_usb_ota_poc_slot_t *candidate = &record->slots[expected_slot];
    return candidate->size_bytes == expected_size_bytes &&
        strcmp(candidate->sha256, expected_sha256) == 0 &&
        strcmp(candidate->release_id, expected_release_id) == 0;
}

bool coffee_usb_ota_poc_prepare_activation(
    coffee_usb_ota_poc_record_t *record) {
    if (!coffee_usb_ota_poc_record_valid(record) ||
        record->state != COFFEE_USB_OTA_POC_READY ||
        !generation_available(record)) return false;
    record->state = COFFEE_USB_OTA_POC_PENDING;
    ++record->generation;
    coffee_usb_ota_poc_seal(record);
    return coffee_usb_ota_poc_record_valid(record);
}

bool coffee_usb_ota_poc_runtime_release_matches(
    const char *expected_release_id, const char *embedded_release_id) {
    return is_hex_id(expected_release_id) &&
        is_hex_id(embedded_release_id) &&
        strcmp(expected_release_id, embedded_release_id) == 0;
}

bool coffee_usb_ota_poc_activate_from_main(
    const coffee_usb_ota_poc_record_t *record,
    const char *embedded_release_id,
    coffee_usb_ota_poc_select_recovery_fn select_recovery, void *context) {
    if (!coffee_usb_ota_poc_record_valid(record) ||
        record->state != COFFEE_USB_OTA_POC_READY ||
        select_recovery == NULL ||
        !coffee_usb_ota_poc_runtime_release_matches(
            record->slots[record->good_slot].release_id,
            embedded_release_id)) return false;
    /* Activation only selects recovery. READY remains durable until recovery
     * commits PENDING immediately before it starts erasing ota_0. */
    return select_recovery(context);
}

bool coffee_usb_ota_poc_should_hold_candidate_boot(
    const coffee_usb_ota_poc_record_t *record, bool running_main_slot,
    bool pending_verify) {
    return running_main_slot && pending_verify &&
        coffee_usb_ota_poc_record_valid(record) &&
        record->state == COFFEE_USB_OTA_POC_PENDING &&
        record->fail_candidate_boot != 0;
}

coffee_usb_ota_poc_confirm_action_t coffee_usb_ota_poc_confirm(
    const coffee_usb_ota_poc_record_t *record,
    const char *runtime_release_id,
    coffee_usb_ota_poc_record_t *updated_record) {
    if (!coffee_usb_ota_poc_record_valid(record) ||
        !is_hex_id(runtime_release_id) || updated_record == NULL) {
        return COFFEE_USB_OTA_POC_CONFIRM_REJECT;
    }
    *updated_record = *record;
    const uint8_t other = record->good_slot ^ 1U;
    if (strcmp(runtime_release_id,
               record->slots[record->good_slot].release_id) == 0 &&
        (record->state == COFFEE_USB_OTA_POC_GOOD ||
         record->state == COFFEE_USB_OTA_POC_READY)) {
        return COFFEE_USB_OTA_POC_CONFIRM_VALID_ONLY;
    }
    if (record->state == COFFEE_USB_OTA_POC_PENDING &&
        record->fail_candidate_boot == 0 &&
        strcmp(runtime_release_id, record->slots[other].release_id) == 0) {
        if (!generation_available(record)) {
            return COFFEE_USB_OTA_POC_CONFIRM_REJECT;
        }
        updated_record->good_slot = other;
        updated_record->state = COFFEE_USB_OTA_POC_GOOD;
        updated_record->fail_candidate_boot = 0;
        ++updated_record->generation;
        coffee_usb_ota_poc_seal(updated_record);
        return COFFEE_USB_OTA_POC_CONFIRM_PROMOTE;
    }
    if (record->state == COFFEE_USB_OTA_POC_ROLLBACK &&
        strcmp(runtime_release_id,
               record->slots[record->good_slot].release_id) == 0) {
        if (!generation_available(record)) {
            return COFFEE_USB_OTA_POC_CONFIRM_REJECT;
        }
        clear_slot(&updated_record->slots[other]);
        updated_record->state = COFFEE_USB_OTA_POC_GOOD;
        updated_record->fail_candidate_boot = 0;
        ++updated_record->generation;
        coffee_usb_ota_poc_seal(updated_record);
        return COFFEE_USB_OTA_POC_CONFIRM_ROLLBACK;
    }
    return COFFEE_USB_OTA_POC_CONFIRM_REJECT;
}

coffee_usb_ota_poc_confirm_action_t coffee_usb_ota_poc_confirm_for_command(
    const coffee_usb_ota_poc_record_t *record,
    const char *command_release_id, const char *embedded_release_id,
    coffee_usb_ota_poc_record_t *updated_record) {
    if (!coffee_usb_ota_poc_runtime_release_matches(
            command_release_id, embedded_release_id)) {
        return COFFEE_USB_OTA_POC_CONFIRM_REJECT;
    }
    return coffee_usb_ota_poc_confirm(record, embedded_release_id,
                                      updated_record);
}

static bool persist_record(coffee_usb_ota_poc_record_t *record,
                           const coffee_usb_ota_poc_record_t *next,
                           const coffee_usb_ota_poc_recovery_ops_t *ops,
                           void *context) {
    if (!coffee_usb_ota_poc_record_valid(next) ||
        !ops->persist(context, next)) return false;
    *record = *next;
    return true;
}

static coffee_usb_ota_poc_recovery_result_t restore_good(
    coffee_usb_ota_poc_record_t *record,
    const coffee_usb_ota_poc_recovery_ops_t *ops, void *context) {
    if (!ops->write_main_from_slot(context, record->good_slot,
                                   &record->slots[record->good_slot]) ||
        !ops->select_main(context)) {
        return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
    }
    return COFFEE_USB_OTA_POC_RECOVERY_REBOOT_RESTORED;
}

coffee_usb_ota_poc_recovery_result_t coffee_usb_ota_poc_recovery_step(
    coffee_usb_ota_poc_record_t *record,
    const coffee_usb_ota_poc_recovery_ops_t *ops, void *context) {
    if (!coffee_usb_ota_poc_record_valid(record) || ops == NULL ||
        ops->persist == NULL || ops->write_main_from_slot == NULL ||
        ops->select_main == NULL) return COFFEE_USB_OTA_POC_RECOVERY_ERROR;

    if (record->state == COFFEE_USB_OTA_POC_READY) {
        coffee_usb_ota_poc_record_t next = *record;
        if (!coffee_usb_ota_poc_prepare_activation(&next) ||
            !persist_record(record, &next, ops, context)) {
            return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
        }
        const uint8_t candidate = record->good_slot ^ 1U;
        if (ops->write_main_from_slot(context, candidate,
                                      &record->slots[candidate]) &&
            ops->select_main(context)) {
            return COFFEE_USB_OTA_POC_RECOVERY_REBOOT_MAIN;
        }

        next = *record;
        next.state = COFFEE_USB_OTA_POC_ROLLBACK;
        next.fail_candidate_boot = 0;
        if (!generation_available(&next)) {
            return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
        }
        ++next.generation;
        coffee_usb_ota_poc_seal(&next);
        if (!persist_record(record, &next, ops, context)) {
            return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
        }
        return restore_good(record, ops, context);
    }

    if (record->state == COFFEE_USB_OTA_POC_PENDING) {
        coffee_usb_ota_poc_record_t next = *record;
        next.state = COFFEE_USB_OTA_POC_ROLLBACK;
        next.fail_candidate_boot = 0;
        if (!generation_available(&next)) {
            return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
        }
        ++next.generation;
        coffee_usb_ota_poc_seal(&next);
        if (!persist_record(record, &next, ops, context)) {
            return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
        }
    }
    if (record->state == COFFEE_USB_OTA_POC_GOOD ||
        record->state == COFFEE_USB_OTA_POC_ROLLBACK) {
        return restore_good(record, ops, context);
    }
    return COFFEE_USB_OTA_POC_RECOVERY_ERROR;
}
