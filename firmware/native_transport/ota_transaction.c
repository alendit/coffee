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

static bool persist_phase(coffee_ota_record_t *record, uint8_t phase,
                          const coffee_ota_ops_t *ops, void *context) {
    if (record == NULL || ops == NULL || ops->persist == NULL ||
        !coffee_ota_record_valid(record)) {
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

// The Rust planner owns the legal sequences. Values 3 through 12 are
// durable journal writes, the remaining operations are platform calls.
enum {
    CHECK_CANDIDATE = 13, CHECK_BACKUP, WRITE_CANDIDATE, WRITE_BACKUP,
    VERIFY_CANDIDATE, VERIFY_BACKUP, SELECT_SLOT, MARK_VALID,
};

typedef struct {
    uint8_t steps[8];
    int8_t outcome;
} ota_plan_t;

extern void coffee_ota_plan(uint8_t phase, int32_t slot, bool candidate,
    bool previous, bool confirming, ota_plan_t *out);

static coffee_ota_error_t ota_perform_step(uint8_t step, coffee_ota_record_t *record,
        const coffee_ota_ops_t *ops, void *context) {
    switch (step) {
        case CHECK_CANDIDATE:
            return ops->verify_file(context, COFFEE_OTA_IMAGE_CANDIDATE, record) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_CANDIDATE_INVALID;
        case CHECK_BACKUP:
            return ops->verify_file(context, COFFEE_OTA_IMAGE_BACKUP, record) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_BACKUP_INVALID;
        case WRITE_CANDIDATE:
        case WRITE_BACKUP:
            return ops->copy_file_to_main(context, step == WRITE_CANDIDATE ?
                COFFEE_OTA_IMAGE_CANDIDATE : COFFEE_OTA_IMAGE_BACKUP, record) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_COPY;
        case VERIFY_CANDIDATE:
        case VERIFY_BACKUP:
            return ops->verify_main(context, step == VERIFY_CANDIDATE ?
                COFFEE_OTA_IMAGE_CANDIDATE : COFFEE_OTA_IMAGE_BACKUP, record) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_FLASH_VERIFY;
        case SELECT_SLOT:
            return ops->select_main(context) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_BOOT_SELECT;
        case MARK_VALID:
            return ops->mark_running_valid(context) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_BOOT_SELECT;
        default:
            if (step < COFFEE_OTA_PHASE_MAIN_COPYING ||
                step > COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING) return COFFEE_OTA_ERROR_PHASE;
            return persist_phase(record, step, ops, context) ?
                COFFEE_OTA_ERROR_NONE : COFFEE_OTA_ERROR_JOURNAL;
    }
}

static coffee_ota_result_t ota_run_plan(coffee_ota_record_t *record,
        coffee_ota_slot_state_t slot, const char *release, bool confirming,
        const coffee_ota_ops_t *ops, void *context, coffee_ota_error_t *error) {
    ota_plan_t plan;
    coffee_ota_plan(record->phase, slot,
        release != NULL && strcmp(release, record->candidate_release_id) == 0,
        release != NULL && strcmp(release, record->previous_release_id) == 0,
        confirming, &plan);
    for (size_t i = 0; i < sizeof(plan.steps) && plan.steps[i] != 0; ++i) {
        const uint8_t step = plan.steps[i];
        // Capabilities are different in the two images. Never call a missing
        // recovery hook from confirmation or mark a slot valid in recovery.
        if (step >= CHECK_CANDIDATE && (step == MARK_VALID) != confirming) {
            set_error(error, COFFEE_OTA_ERROR_CALLBACK);
            return COFFEE_OTA_RESULT_ERROR;
        }
        const coffee_ota_error_t failed = ota_perform_step(step, record, ops, context);
        if (failed != COFFEE_OTA_ERROR_NONE) {
            set_error(error, failed);
            return COFFEE_OTA_RESULT_ERROR;
        }
    }
    if (plan.outcome < 0) {
        set_error(error, (coffee_ota_error_t)-plan.outcome);
        return COFFEE_OTA_RESULT_ERROR;
    }
    set_error(error, COFFEE_OTA_ERROR_NONE);
    return (coffee_ota_result_t)plan.outcome;
}

coffee_ota_result_t coffee_ota_recovery_step(
    coffee_ota_record_t *record, coffee_ota_slot_state_t main_state,
    const char *main_release_id, const coffee_ota_ops_t *ops, void *context,
    coffee_ota_error_t *error) {
    if (!coffee_ota_record_valid(record) || !ops || !ops->persist ||
        !ops->verify_file || !ops->copy_file_to_main || !ops->verify_main ||
        !ops->select_main) {
        set_error(error, COFFEE_OTA_ERROR_RECORD);
        return COFFEE_OTA_RESULT_ERROR;
    }
    return ota_run_plan(record, main_state, main_release_id, false, ops, context, error);
}

coffee_ota_result_t coffee_ota_confirm_running_main(
    coffee_ota_record_t *record, const char *running_release_id,
    const coffee_ota_ops_t *ops, void *context, coffee_ota_error_t *error) {
    if (!coffee_ota_record_valid(record) || !ops || !ops->persist ||
        !ops->mark_running_valid || !is_hex_id(running_release_id)) {
        set_error(error, COFFEE_OTA_ERROR_RECORD);
        return COFFEE_OTA_RESULT_ERROR;
    }
    return ota_run_plan(record, COFFEE_OTA_SLOT_UNKNOWN, running_release_id, true,
        ops, context, error);
}
