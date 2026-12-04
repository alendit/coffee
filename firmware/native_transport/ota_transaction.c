#include "ota_transaction.h"

#include <stddef.h>
#include <string.h>

static const uint8_t k_record_magic[8] = {'C', 'O', 'F', 'O', 'T', 'A', '1', 0};
static const uint16_t k_record_version = 1;

static bool is_hex_id(const char *value) {
    if (value == NULL || value[COFFEE_OTA_ID_HEX_LENGTH] != '\0') {
        return false;
    }
    for (size_t i = 0; i < COFFEE_OTA_ID_HEX_LENGTH; ++i) {
        if (!((value[i] >= '0' && value[i] <= '9') ||
              (value[i] >= 'a' && value[i] <= 'f'))) {
            return false;
        }
    }
    return true;
}

uint32_t coffee_ota_record_crc32(const coffee_ota_record_t *record) {
    if (record == NULL) {
        return 0;
    }
    const uint8_t *bytes = (const uint8_t *)record;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < offsetof(coffee_ota_record_t, crc32); ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

void coffee_ota_record_seal(coffee_ota_record_t *record) {
    if (record == NULL) {
        return;
    }
    memcpy(record->magic, k_record_magic, sizeof(k_record_magic));
    record->version = k_record_version;
    record->record_bytes = (uint16_t)sizeof(*record);
    memset(record->reserved, 0, sizeof(record->reserved));
    record->crc32 = coffee_ota_record_crc32(record);
}

static bool phase_valid(uint8_t phase) {
    return phase >= COFFEE_OTA_PHASE_STAGED &&
           phase <= COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING;
}

bool coffee_ota_record_valid(const coffee_ota_record_t *record) {
    if (record == NULL ||
        memcmp(record->magic, k_record_magic, sizeof(k_record_magic)) != 0 ||
        record->version != k_record_version ||
        record->record_bytes != sizeof(*record) || record->generation == 0 ||
        !phase_valid(record->phase) ||
        !is_hex_id(record->transaction_id) ||
        !is_hex_id(record->previous_release_id) ||
        !is_hex_id(record->candidate_release_id) ||
        !is_hex_id(record->candidate_sha256) ||
        record->candidate_bytes == 0 ||
        record->candidate_bytes > COFFEE_OTA_MAIN_SLOT_BYTES ||
        record->crc32 != coffee_ota_record_crc32(record)) {
        return false;
    }
    if (record->phase == COFFEE_OTA_PHASE_STAGED) {
        return record->backup_bytes == 0 && record->backup_sha256[0] == '\0';
    }
    return record->backup_bytes != 0 &&
           record->backup_bytes <= COFFEE_OTA_MAIN_SLOT_BYTES &&
           is_hex_id(record->backup_sha256);
}

coffee_ota_state_lookup_t coffee_ota_classify_state_lookup(
    int result, int success_code, int not_found_code) {
    if (result == success_code) return COFFEE_OTA_STATE_LOOKUP_PRESENT;
    if (result == not_found_code) return COFFEE_OTA_STATE_LOOKUP_ABSENT;
    return COFFEE_OTA_STATE_LOOKUP_ERROR;
}

coffee_ota_untracked_boot_t coffee_ota_untracked_boot_decision(
    bool journal_files_present, const coffee_ota_record_t *record) {
    if (!journal_files_present) {
        return record == NULL ? COFFEE_OTA_UNTRACKED_BOOT_NOOP :
                                COFFEE_OTA_UNTRACKED_BOOT_ERROR;
    }
    if (record == NULL || !coffee_ota_record_valid(record)) {
        return COFFEE_OTA_UNTRACKED_BOOT_ERROR;
    }
    switch (record->phase) {
        case COFFEE_OTA_PHASE_MAIN_SELECTED:
        case COFFEE_OTA_PHASE_RESTORE_SELECTED:
        case COFFEE_OTA_PHASE_MAIN_CONFIRMING:
        case COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING:
            return COFFEE_OTA_UNTRACKED_BOOT_ERROR;
        default:
            return COFFEE_OTA_UNTRACKED_BOOT_NOOP;
    }
}

bool coffee_ota_record_select(const coffee_ota_record_t *slot0,
                              const coffee_ota_record_t *slot1,
                              coffee_ota_record_t *selected,
                              unsigned *selected_slot) {
    const bool valid0 = coffee_ota_record_valid(slot0);
    const bool valid1 = coffee_ota_record_valid(slot1);
    if (!valid0 && !valid1) {
        return false;
    }
    unsigned choice;
    if (!valid0) {
        choice = 1;
    } else if (!valid1) {
        choice = 0;
    } else if (slot0->generation == slot1->generation) {
        if (memcmp(slot0, slot1, sizeof(*slot0)) != 0) {
            return false;
        }
        choice = 0;
    } else {
        choice = (int32_t)(slot1->generation - slot0->generation) > 0 ? 1 : 0;
    }
    if (selected != NULL) {
        *selected = choice == 0 ? *slot0 : *slot1;
    }
    if (selected_slot != NULL) {
        *selected_slot = choice;
    }
    return true;
}

static bool copy_hex(char destination[COFFEE_OTA_ID_HEX_LENGTH + 1],
                     const char *source) {
    if (!is_hex_id(source)) {
        return false;
    }
    memcpy(destination, source, COFFEE_OTA_ID_HEX_LENGTH + 1);
    return true;
}

bool coffee_ota_record_init(coffee_ota_record_t *record,
                            const char *transaction_id,
                            const char *previous_release_id,
                            const char *candidate_release_id,
                            uint32_t candidate_bytes,
                            const char *candidate_sha256) {
    if (record == NULL || candidate_bytes == 0 ||
        candidate_bytes > COFFEE_OTA_MAIN_SLOT_BYTES ||
        !is_hex_id(transaction_id) || !is_hex_id(previous_release_id) ||
        !is_hex_id(candidate_release_id) || !is_hex_id(candidate_sha256)) {
        return false;
    }
    memset(record, 0, sizeof(*record));
    memcpy(record->magic, k_record_magic, sizeof(k_record_magic));
    record->version = k_record_version;
    record->record_bytes = (uint16_t)sizeof(*record);
    record->generation = 1;
    record->phase = COFFEE_OTA_PHASE_STAGED;
    record->candidate_bytes = candidate_bytes;
    if (!copy_hex(record->transaction_id, transaction_id) ||
        !copy_hex(record->previous_release_id, previous_release_id) ||
        !copy_hex(record->candidate_release_id, candidate_release_id) ||
        !copy_hex(record->candidate_sha256, candidate_sha256)) {
        return false;
    }
    coffee_ota_record_seal(record);
    return coffee_ota_record_valid(record);
}

static bool phase_transition_allowed(uint8_t from, uint8_t to) {
    if (from == to) {
        return from == COFFEE_OTA_PHASE_MAIN_COPYING ||
               from == COFFEE_OTA_PHASE_RESTORE_COPYING;
    }
    switch (from) {
        case COFFEE_OTA_PHASE_STAGED:
            return to == COFFEE_OTA_PHASE_BACKUP_VERIFIED;
        case COFFEE_OTA_PHASE_BACKUP_VERIFIED:
            return to == COFFEE_OTA_PHASE_MAIN_COPYING;
        case COFFEE_OTA_PHASE_MAIN_COPYING:
            return to == COFFEE_OTA_PHASE_MAIN_VERIFIED;
        case COFFEE_OTA_PHASE_MAIN_VERIFIED:
            return to == COFFEE_OTA_PHASE_MAIN_SELECTED ||
                   to == COFFEE_OTA_PHASE_RESTORE_COPYING;
        case COFFEE_OTA_PHASE_MAIN_SELECTED:
            return to == COFFEE_OTA_PHASE_MAIN_CONFIRMING ||
                   to == COFFEE_OTA_PHASE_RESTORE_COPYING;
        case COFFEE_OTA_PHASE_RESTORE_COPYING:
            return to == COFFEE_OTA_PHASE_RESTORE_VERIFIED;
        case COFFEE_OTA_PHASE_RESTORE_VERIFIED:
            return to == COFFEE_OTA_PHASE_RESTORE_SELECTED ||
                   to == COFFEE_OTA_PHASE_RESTORE_COPYING;
        case COFFEE_OTA_PHASE_RESTORE_SELECTED:
            return to == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING ||
                   to == COFFEE_OTA_PHASE_RESTORE_COPYING;
        case COFFEE_OTA_PHASE_MAIN_CONFIRMING:
            return to == COFFEE_OTA_PHASE_MAIN_CONFIRMED ||
                   to == COFFEE_OTA_PHASE_RESTORE_COPYING;
        case COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING:
            return to == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED ||
                   to == COFFEE_OTA_PHASE_RESTORE_COPYING;
        default:
            return false;
    }
}

static bool persist_phase(coffee_ota_record_t *record, uint8_t phase,
                          const coffee_ota_ops_t *ops, void *context) {
    if (record == NULL || ops == NULL || ops->persist == NULL ||
        !coffee_ota_record_valid(record) ||
        !phase_transition_allowed(record->phase, phase)) {
        return false;
    }
    coffee_ota_record_t next = *record;
    next.generation++;
    if (next.generation == 0) {
        next.generation = 1;
    }
    next.phase = phase;
    coffee_ota_record_seal(&next);
    if (!coffee_ota_record_valid(&next) || !ops->persist(context, &next)) {
        return false;
    }
    *record = next;
    return true;
}

bool coffee_ota_record_set_backup(coffee_ota_record_t *record,
                                  uint32_t backup_bytes,
                                  const char *backup_sha256,
                                  const coffee_ota_ops_t *ops,
                                  void *context) {
    if (record == NULL || ops == NULL || ops->persist == NULL ||
        ops->verify_file == NULL || !coffee_ota_record_valid(record) ||
        record->phase != COFFEE_OTA_PHASE_STAGED || backup_bytes == 0 ||
        backup_bytes > COFFEE_OTA_MAIN_SLOT_BYTES ||
        !is_hex_id(backup_sha256)) {
        return false;
    }
    coffee_ota_record_t next = *record;
    next.backup_bytes = backup_bytes;
    if (!copy_hex(next.backup_sha256, backup_sha256)) {
        return false;
    }
    next.phase = COFFEE_OTA_PHASE_BACKUP_VERIFIED;
    next.generation++;
    if (next.generation == 0) {
        next.generation = 1;
    }
    coffee_ota_record_seal(&next);
    if (!coffee_ota_record_valid(&next) ||
        !ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, &next) ||
        !ops->persist(context, &next)) {
        return false;
    }
    *record = next;
    return true;
}

static void set_error(coffee_ota_error_t *error, coffee_ota_error_t value) {
    if (error != NULL) {
        *error = value;
    }
}

static bool ops_for_recovery_valid(const coffee_ota_ops_t *ops) {
    return ops != NULL && ops->persist != NULL && ops->verify_file != NULL &&
           ops->copy_file_to_main != NULL && ops->verify_main != NULL &&
           ops->select_main != NULL;
}

static coffee_ota_result_t restore_main(
    coffee_ota_record_t *record, const coffee_ota_ops_t *ops, void *context,
    coffee_ota_error_t *error) {
    if (!ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, record)) {
        set_error(error, COFFEE_OTA_ERROR_BACKUP_INVALID);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!persist_phase(record, COFFEE_OTA_PHASE_RESTORE_COPYING,
                       ops, context)) {
        set_error(error, COFFEE_OTA_ERROR_JOURNAL);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!ops->copy_file_to_main(context, COFFEE_OTA_IMAGE_BACKUP, record)) {
        set_error(error, COFFEE_OTA_ERROR_COPY);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!ops->verify_main(context, COFFEE_OTA_IMAGE_BACKUP, record)) {
        set_error(error, COFFEE_OTA_ERROR_FLASH_VERIFY);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!persist_phase(record, COFFEE_OTA_PHASE_RESTORE_VERIFIED,
                       ops, context)) {
        set_error(error, COFFEE_OTA_ERROR_JOURNAL);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!persist_phase(record, COFFEE_OTA_PHASE_RESTORE_SELECTED,
                       ops, context)) {
        set_error(error, COFFEE_OTA_ERROR_JOURNAL);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!ops->select_main(context)) {
        set_error(error, COFFEE_OTA_ERROR_BOOT_SELECT);
        return COFFEE_OTA_RESULT_ERROR;
    }
    return COFFEE_OTA_RESULT_REBOOT_RESTORED;
}

coffee_ota_result_t coffee_ota_recovery_step(
    coffee_ota_record_t *record, coffee_ota_slot_state_t main_state,
    const char *main_release_id, const coffee_ota_ops_t *ops, void *context,
    coffee_ota_error_t *error) {
    set_error(error, COFFEE_OTA_ERROR_NONE);
    if (record == NULL || !coffee_ota_record_valid(record) ||
        !ops_for_recovery_valid(ops)) {
        set_error(error, COFFEE_OTA_ERROR_RECORD);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (record->phase == COFFEE_OTA_PHASE_MAIN_CONFIRMED) {
        return COFFEE_OTA_RESULT_DONE_MAIN;
    }
    if (record->phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED) {
        return COFFEE_OTA_RESULT_DONE_RESTORED;
    }
    if (record->phase == COFFEE_OTA_PHASE_STAGED) {
        set_error(error, COFFEE_OTA_ERROR_PHASE);
        return COFFEE_OTA_RESULT_ERROR;
    }

    if (main_state == COFFEE_OTA_SLOT_VALID &&
        main_release_id != NULL &&
        strcmp(main_release_id, record->candidate_release_id) == 0 &&
        (record->phase == COFFEE_OTA_PHASE_MAIN_VERIFIED ||
         record->phase == COFFEE_OTA_PHASE_MAIN_SELECTED ||
         record->phase == COFFEE_OTA_PHASE_MAIN_CONFIRMING)) {
        if (!persist_phase(record, COFFEE_OTA_PHASE_MAIN_CONFIRMED,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
        return COFFEE_OTA_RESULT_DONE_MAIN;
    }
    if (main_state == COFFEE_OTA_SLOT_VALID &&
        main_release_id != NULL &&
        strcmp(main_release_id, record->previous_release_id) == 0 &&
        (record->phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING ||
         record->phase == COFFEE_OTA_PHASE_RESTORE_SELECTED)) {
        if (!persist_phase(record, COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
        return COFFEE_OTA_RESULT_DONE_RESTORED;
    }

    if ((main_state == COFFEE_OTA_SLOT_ABORTED ||
         main_state == COFFEE_OTA_SLOT_INVALID ||
         (main_state == COFFEE_OTA_SLOT_UNKNOWN &&
          record->phase == COFFEE_OTA_PHASE_MAIN_SELECTED)) &&
        record->phase >= COFFEE_OTA_PHASE_MAIN_VERIFIED) {
        return restore_main(record, ops, context, error);
    }
    if (record->phase == COFFEE_OTA_PHASE_RESTORE_COPYING ||
        record->phase == COFFEE_OTA_PHASE_RESTORE_VERIFIED ||
        record->phase == COFFEE_OTA_PHASE_RESTORE_SELECTED ||
        record->phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING) {
        return restore_main(record, ops, context, error);
    }
    if (record->phase == COFFEE_OTA_PHASE_MAIN_SELECTED &&
        (main_state == COFFEE_OTA_SLOT_NEW ||
         main_state == COFFEE_OTA_SLOT_PENDING_VERIFY)) {
        return COFFEE_OTA_RESULT_WAIT;
    }

    if (!ops->verify_file(context, COFFEE_OTA_IMAGE_CANDIDATE, record)) {
        set_error(error, COFFEE_OTA_ERROR_CANDIDATE_INVALID);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, record)) {
        set_error(error, COFFEE_OTA_ERROR_BACKUP_INVALID);
        return COFFEE_OTA_RESULT_ERROR;
    }

    if (record->phase == COFFEE_OTA_PHASE_MAIN_SELECTED) {
        if (!ops->verify_main(context, COFFEE_OTA_IMAGE_CANDIDATE, record)) {
            set_error(error, COFFEE_OTA_ERROR_FLASH_VERIFY);
            return COFFEE_OTA_RESULT_ERROR;
        }
    } else if (record->phase == COFFEE_OTA_PHASE_MAIN_VERIFIED) {
        if (!ops->verify_main(context, COFFEE_OTA_IMAGE_CANDIDATE, record)) {
            set_error(error, COFFEE_OTA_ERROR_FLASH_VERIFY);
            return COFFEE_OTA_RESULT_ERROR;
        }
    } else {
        if (!persist_phase(record, COFFEE_OTA_PHASE_MAIN_COPYING,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
        if (!ops->copy_file_to_main(context, COFFEE_OTA_IMAGE_CANDIDATE,
                                    record)) {
            set_error(error, COFFEE_OTA_ERROR_COPY);
            return COFFEE_OTA_RESULT_ERROR;
        }
        if (!ops->verify_main(context, COFFEE_OTA_IMAGE_CANDIDATE, record)) {
            set_error(error, COFFEE_OTA_ERROR_FLASH_VERIFY);
            return COFFEE_OTA_RESULT_ERROR;
        }
        if (!persist_phase(record, COFFEE_OTA_PHASE_MAIN_VERIFIED,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
    }

    if (record->phase != COFFEE_OTA_PHASE_MAIN_SELECTED) {
        if (!persist_phase(record, COFFEE_OTA_PHASE_MAIN_SELECTED,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
    }
    if (!ops->select_main(context)) {
        set_error(error, COFFEE_OTA_ERROR_BOOT_SELECT);
        return COFFEE_OTA_RESULT_ERROR;
    }
    return COFFEE_OTA_RESULT_REBOOT_MAIN;
}

coffee_ota_result_t coffee_ota_confirm_running_main(
    coffee_ota_record_t *record, const char *running_release_id,
    const coffee_ota_ops_t *ops, void *context, coffee_ota_error_t *error) {
    set_error(error, COFFEE_OTA_ERROR_NONE);
    if (record == NULL || !coffee_ota_record_valid(record) || ops == NULL ||
        ops->persist == NULL || ops->mark_running_valid == NULL ||
        !is_hex_id(running_release_id)) {
        set_error(error, COFFEE_OTA_ERROR_RECORD);
        return COFFEE_OTA_RESULT_ERROR;
    }

    bool confirming_main =
        strcmp(running_release_id, record->candidate_release_id) == 0 &&
        (record->phase == COFFEE_OTA_PHASE_MAIN_SELECTED ||
         record->phase == COFFEE_OTA_PHASE_MAIN_CONFIRMING);
    bool confirming_rollback =
        strcmp(running_release_id, record->previous_release_id) == 0 &&
        (record->phase == COFFEE_OTA_PHASE_RESTORE_SELECTED ||
         record->phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING);
    if (!confirming_main && !confirming_rollback) {
        set_error(error, COFFEE_OTA_ERROR_RELEASE_ID);
        return COFFEE_OTA_RESULT_ERROR;
    }
    uint8_t next_phase;
    coffee_ota_result_t result;
    if (confirming_main) {
        if (record->phase != COFFEE_OTA_PHASE_MAIN_CONFIRMING &&
            !persist_phase(record, COFFEE_OTA_PHASE_MAIN_CONFIRMING,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
        next_phase = COFFEE_OTA_PHASE_MAIN_CONFIRMED;
        result = COFFEE_OTA_RESULT_DONE_MAIN;
    } else {
        if (record->phase != COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING &&
            !persist_phase(record, COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING,
                           ops, context)) {
            set_error(error, COFFEE_OTA_ERROR_JOURNAL);
            return COFFEE_OTA_RESULT_ERROR;
        }
        next_phase = COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED;
        result = COFFEE_OTA_RESULT_DONE_RESTORED;
    }

    if (!ops->mark_running_valid(context)) {
        set_error(error, COFFEE_OTA_ERROR_BOOT_SELECT);
        return COFFEE_OTA_RESULT_ERROR;
    }
    if (!persist_phase(record, next_phase, ops, context)) {
        set_error(error, COFFEE_OTA_ERROR_JOURNAL);
        return COFFEE_OTA_RESULT_ERROR;
    }
    return result;
}
