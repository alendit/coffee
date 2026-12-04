#include "ota_transaction.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return false; \
    } \
} while (0)

typedef struct {
    coffee_ota_record_t durable_record;
    bool has_record;
    bool candidate_file_valid;
    bool backup_file_valid;
    bool candidate_slot_valid;
    bool backup_slot_valid;
    bool fail_candidate_copy;
    bool fail_backup_copy;
    uint8_t fail_persist_phase;
    unsigned candidate_verifications;
    unsigned backup_verifications;
    unsigned candidate_copies;
    unsigned backup_copies;
    unsigned boot_selections;
    unsigned selection_before_durable_phase;
    unsigned valid_before_durable_intent;
    unsigned valid_marks;
    unsigned old_backup_generation;
    char selected_release[COFFEE_OTA_ID_HEX_LENGTH + 1];
    char main_release[COFFEE_OTA_ID_HEX_LENGTH + 1];
} fake_recovery_t;

static const char k_transaction[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static const char k_previous_release[] =
    "1111111111111111111111111111111111111111111111111111111111111111";
static const char k_candidate_release[] =
    "2222222222222222222222222222222222222222222222222222222222222222";
static const char k_candidate_sha[] =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char k_backup_sha[] =
    "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char k_same_release[] =
    "3333333333333333333333333333333333333333333333333333333333333333";

static bool fake_persist(void *context, const coffee_ota_record_t *record) {
    fake_recovery_t *fake = context;
    if (fake->fail_persist_phase == record->phase) {
        fake->fail_persist_phase = COFFEE_OTA_PHASE_EMPTY;
        return false;
    }
    if (!coffee_ota_record_valid(record)) {
        return false;
    }
    fake->durable_record = *record;
    fake->has_record = true;
    return true;
}

static bool fake_verify_file(void *context, coffee_ota_image_t image,
                             const coffee_ota_record_t *record) {
    fake_recovery_t *fake = context;
    (void)record;
    if (image == COFFEE_OTA_IMAGE_CANDIDATE) {
        fake->candidate_verifications++;
        return fake->candidate_file_valid;
    }
    if (image == COFFEE_OTA_IMAGE_BACKUP) {
        fake->backup_verifications++;
        return fake->backup_file_valid;
    }
    return false;
}

static bool fake_copy(void *context, coffee_ota_image_t image,
                      const coffee_ota_record_t *record) {
    fake_recovery_t *fake = context;
    if (image == COFFEE_OTA_IMAGE_CANDIDATE) {
        fake->candidate_copies++;
        strcpy(fake->main_release, "partial-candidate");
        fake->candidate_slot_valid = false;
        if (fake->fail_candidate_copy) {
            fake->fail_candidate_copy = false;
            return false;
        }
        strcpy(fake->main_release, record->candidate_release_id);
        fake->candidate_slot_valid = true;
        return true;
    }
    if (image == COFFEE_OTA_IMAGE_BACKUP) {
        fake->backup_copies++;
        strcpy(fake->main_release, "partial-backup");
        fake->backup_slot_valid = false;
        if (fake->fail_backup_copy) {
            fake->fail_backup_copy = false;
            return false;
        }
        strcpy(fake->main_release, record->previous_release_id);
        fake->backup_slot_valid = true;
        return true;
    }
    return false;
}

static bool fake_verify_main(void *context, coffee_ota_image_t image,
                             const coffee_ota_record_t *record) {
    fake_recovery_t *fake = context;
    if (image == COFFEE_OTA_IMAGE_CANDIDATE) {
        return fake->candidate_slot_valid &&
               strcmp(fake->main_release, record->candidate_release_id) == 0;
    }
    if (image == COFFEE_OTA_IMAGE_BACKUP) {
        return fake->backup_slot_valid &&
               strcmp(fake->main_release, record->previous_release_id) == 0;
    }
    return false;
}

static bool fake_select_main(void *context) {
    fake_recovery_t *fake = context;
    if (!fake->has_record ||
        (fake->durable_record.phase != COFFEE_OTA_PHASE_MAIN_SELECTED &&
         fake->durable_record.phase != COFFEE_OTA_PHASE_RESTORE_SELECTED)) {
        fake->selection_before_durable_phase++;
    }
    fake->boot_selections++;
    strcpy(fake->selected_release, fake->main_release);
    return true;
}

static bool fake_mark_valid(void *context) {
    fake_recovery_t *fake = context;
    if (!fake->has_record ||
        (fake->durable_record.phase != COFFEE_OTA_PHASE_MAIN_CONFIRMING &&
         fake->durable_record.phase != COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING)) {
        fake->valid_before_durable_intent++;
    }
    fake->valid_marks++;
    return true;
}

static const coffee_ota_ops_t k_ops = {
    .persist = fake_persist,
    .verify_file = fake_verify_file,
    .copy_file_to_main = fake_copy,
    .verify_main = fake_verify_main,
    .select_main = fake_select_main,
    .mark_running_valid = fake_mark_valid,
};

static bool init_staged_record(coffee_ota_record_t *record,
                               fake_recovery_t *fake) {
    if (!coffee_ota_record_init(record, k_transaction, k_previous_release,
                                k_candidate_release, 0x800000, k_candidate_sha)) {
        return false;
    }
    fake->backup_file_valid = true;
    fake->backup_slot_valid = true;
    strcpy(fake->main_release, k_previous_release);
    fake->old_backup_generation = 7;
    return coffee_ota_record_set_backup(record, 0x880000, k_backup_sha,
                                        &k_ops, fake);
}

static bool init_same_release_record(coffee_ota_record_t *record,
                                     fake_recovery_t *fake) {
    if (!coffee_ota_record_init(record, k_transaction, k_same_release,
                                k_same_release, 0x800000, k_candidate_sha)) {
        return false;
    }
    fake->backup_file_valid = true;
    fake->backup_slot_valid = true;
    strcpy(fake->main_release, k_same_release);
    fake->old_backup_generation = 7;
    return coffee_ota_record_set_backup(record, 0x880000, k_backup_sha,
                                        &k_ops, fake);
}

static bool backup_is_unchanged(const fake_recovery_t *fake,
                                unsigned original_generation) {
    return fake->old_backup_generation == original_generation &&
           fake->backup_file_valid;
}

static bool test_record_integrity_and_slot_selection(void) {
    coffee_ota_record_t staged, backup, selected, corrupt;
    fake_recovery_t fake = {0};
    CHECK(coffee_ota_record_init(&staged, k_transaction, k_previous_release,
                                 k_candidate_release, 0x800000,
                                 k_candidate_sha));
    CHECK(coffee_ota_record_valid(&staged));
    CHECK(!coffee_ota_record_set_backup(&staged, 0x880000, k_backup_sha,
                                        &k_ops, &fake));
    fake.backup_file_valid = true;
    CHECK(coffee_ota_record_set_backup(&staged, 0x880000, k_backup_sha,
                                       &k_ops, &fake));
    CHECK(fake.backup_verifications == 2);
    backup = staged;
    backup.generation++;
    coffee_ota_record_seal(&backup);
    CHECK(coffee_ota_record_valid(&backup));
    CHECK(coffee_ota_record_select(&staged, &backup, &selected, NULL));
    CHECK(selected.generation == backup.generation);
    corrupt = backup;
    corrupt.crc32 ^= 1U;
    CHECK(coffee_ota_record_select(&corrupt, &staged, &selected, NULL));
    CHECK(selected.generation == staged.generation);
    CHECK(!coffee_ota_record_select(&corrupt, &corrupt, &selected, NULL));
    return true;
}

static bool test_blank_otadata_is_noop_only_without_active_journal(void) {
    coffee_ota_record_t record, active;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(coffee_ota_classify_state_lookup(0, 0, 1) ==
          COFFEE_OTA_STATE_LOOKUP_PRESENT);
    CHECK(coffee_ota_classify_state_lookup(1, 0, 1) ==
          COFFEE_OTA_STATE_LOOKUP_ABSENT);
    CHECK(coffee_ota_classify_state_lookup(-1, 0, 1) ==
          COFFEE_OTA_STATE_LOOKUP_ERROR);
    CHECK(coffee_ota_untracked_boot_decision(false, NULL) ==
          COFFEE_OTA_UNTRACKED_BOOT_NOOP);
    CHECK(coffee_ota_untracked_boot_decision(true, NULL) ==
          COFFEE_OTA_UNTRACKED_BOOT_ERROR);
    CHECK(coffee_ota_record_init(&record, k_transaction,
                                 k_previous_release, k_candidate_release,
                                 0x800000, k_candidate_sha));
    CHECK(coffee_ota_untracked_boot_decision(true, &record) ==
          COFFEE_OTA_UNTRACKED_BOOT_NOOP);

    CHECK(init_staged_record(&record, &fake));
    CHECK(coffee_ota_untracked_boot_decision(true, &record) ==
          COFFEE_OTA_UNTRACKED_BOOT_NOOP);
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_SELECTED);
    CHECK(coffee_ota_untracked_boot_decision(true, &record) ==
          COFFEE_OTA_UNTRACKED_BOOT_ERROR);
    const uint8_t active_phases[] = {
        COFFEE_OTA_PHASE_MAIN_SELECTED,
        COFFEE_OTA_PHASE_MAIN_CONFIRMING,
        COFFEE_OTA_PHASE_RESTORE_SELECTED,
        COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING,
    };
    for (size_t i = 0; i < sizeof(active_phases); ++i) {
        active = record;
        active.phase = active_phases[i];
        coffee_ota_record_seal(&active);
        CHECK(coffee_ota_record_valid(&active));
        CHECK(coffee_ota_untracked_boot_decision(true, &active) ==
              COFFEE_OTA_UNTRACKED_BOOT_ERROR);
    }
    CHECK(coffee_ota_confirm_running_main(&record, k_candidate_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_MAIN);
    CHECK(coffee_ota_untracked_boot_decision(true, &record) ==
          COFFEE_OTA_UNTRACKED_BOOT_NOOP);
    return true;
}

static bool test_same_source_release_id_confirms_by_transaction_phase(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_same_release_record(&record, &fake));
    CHECK(strcmp(record.previous_release_id, record.candidate_release_id) == 0);
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(coffee_ota_confirm_running_main(&record, k_same_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_MAIN);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_CONFIRMED);

    memset(&fake, 0, sizeof(fake));
    CHECK(init_same_release_record(&record, &fake));
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_ABORTED, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_RESTORED);
    CHECK(record.phase == COFFEE_OTA_PHASE_RESTORE_SELECTED);
    CHECK(coffee_ota_confirm_running_main(&record, k_same_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_RESTORED);
    CHECK(record.phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED);
    CHECK(backup_is_unchanged(&fake, 7));
    return true;
}

static bool test_candidate_rejection_and_midcopy_retry_keep_recovery_selected(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = false;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(error == COFFEE_OTA_ERROR_CANDIDATE_INVALID);
    CHECK(fake.candidate_copies == 0 && fake.boot_selections == 0);

    fake.candidate_file_valid = true;
    fake.fail_candidate_copy = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(error == COFFEE_OTA_ERROR_COPY);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_COPYING);
    CHECK(fake.selected_release[0] == '\0');
    CHECK(backup_is_unchanged(&fake, 7));

    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_SELECTED);
    CHECK(strcmp(fake.selected_release, k_candidate_release) == 0);
    CHECK(fake.candidate_verifications == 3 && fake.backup_verifications == 3);
    CHECK(fake.selection_before_durable_phase == 0);
    CHECK(backup_is_unchanged(&fake, 7));
    return true;
}

static bool test_copy_readback_journal_failure_does_not_select_main(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    fake.fail_persist_phase = COFFEE_OTA_PHASE_MAIN_VERIFIED;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(error == COFFEE_OTA_ERROR_JOURNAL);
    CHECK(fake.candidate_slot_valid);
    CHECK(fake.boot_selections == 0);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_COPYING);
    CHECK(backup_is_unchanged(&fake, 7));

    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(fake.candidate_copies == 2);
    CHECK(fake.boot_selections == 1);
    CHECK(fake.selection_before_durable_phase == 0);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_SELECTED);
    CHECK(backup_is_unchanged(&fake, 7));
    return true;
}

static bool test_pending_main_failure_restores_immutable_backup(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);

    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_ABORTED, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_RESTORED);
    CHECK(record.phase == COFFEE_OTA_PHASE_RESTORE_SELECTED);
    CHECK(strcmp(fake.selected_release, k_previous_release) == 0);
    CHECK(fake.selection_before_durable_phase == 0);
    CHECK(backup_is_unchanged(&fake, 7));

    CHECK(coffee_ota_confirm_running_main(&record, k_candidate_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(error == COFFEE_OTA_ERROR_RELEASE_ID && fake.valid_marks == 0);
    CHECK(coffee_ota_confirm_running_main(&record, k_previous_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_RESTORED);
    CHECK(record.phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED);
    CHECK(fake.valid_marks == 1 && backup_is_unchanged(&fake, 7));
    return true;
}

static bool test_missing_backup_never_claims_or_selects_rollback(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    fake.backup_file_valid = false;
    unsigned selected_before = fake.boot_selections;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_ABORTED, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(error == COFFEE_OTA_ERROR_BACKUP_INVALID);
    CHECK(fake.backup_copies == 0);
    CHECK(fake.boot_selections == selected_before);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_SELECTED);
    CHECK(fake.valid_marks == 0);
    return true;
}

static bool test_failed_journal_after_boot_selection_is_recoverable(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    fake.fail_persist_phase = COFFEE_OTA_PHASE_MAIN_SELECTED;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(error == COFFEE_OTA_ERROR_JOURNAL);
    CHECK(fake.boot_selections == 0);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_VERIFIED);
    CHECK(backup_is_unchanged(&fake, 7));

    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(strcmp(fake.selected_release, k_candidate_release) == 0);
    CHECK(fake.selection_before_durable_phase == 0);
    CHECK(backup_is_unchanged(&fake, 7));
    return true;
}

static bool test_boot_validity_follows_durable_confirmation_intent(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);

    fake.fail_persist_phase = COFFEE_OTA_PHASE_MAIN_CONFIRMING;
    CHECK(coffee_ota_confirm_running_main(&record, k_candidate_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(fake.valid_marks == 0 &&
          record.phase == COFFEE_OTA_PHASE_MAIN_SELECTED);
    CHECK(fake.valid_before_durable_intent == 0);

    fake.fail_persist_phase = COFFEE_OTA_PHASE_MAIN_CONFIRMED;
    CHECK(coffee_ota_confirm_running_main(&record, k_candidate_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_ERROR);
    CHECK(fake.valid_marks == 1 &&
          record.phase == COFFEE_OTA_PHASE_MAIN_CONFIRMING);
    CHECK(fake.valid_before_durable_intent == 0);
    CHECK(coffee_ota_confirm_running_main(&record, k_candidate_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_MAIN);
    CHECK(fake.valid_marks == 2 &&
          record.phase == COFFEE_OTA_PHASE_MAIN_CONFIRMED);
    CHECK(fake.valid_before_durable_intent == 0);
    CHECK(backup_is_unchanged(&fake, 7));
    return true;
}

static bool test_missing_backup_does_not_block_confirmed_main(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    fake.backup_file_valid = false;
    unsigned verifications_before = fake.backup_verifications;
    CHECK(coffee_ota_confirm_running_main(&record, k_candidate_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_MAIN);
    CHECK(error == COFFEE_OTA_ERROR_NONE);
    CHECK(fake.valid_marks == 1 && fake.valid_before_durable_intent == 0);
    CHECK(fake.backup_verifications == verifications_before);
    CHECK(record.phase == COFFEE_OTA_PHASE_MAIN_CONFIRMED);
    return true;
}

static bool test_missing_backup_does_not_block_confirmed_rollback(void) {
    coffee_ota_record_t record;
    fake_recovery_t fake = {0};
    coffee_ota_error_t error;
    CHECK(init_staged_record(&record, &fake));
    fake.candidate_file_valid = true;
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_UNKNOWN, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_MAIN);
    CHECK(coffee_ota_recovery_step(&record, COFFEE_OTA_SLOT_ABORTED, NULL,
                                   &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_REBOOT_RESTORED);
    CHECK(record.phase == COFFEE_OTA_PHASE_RESTORE_SELECTED);
    fake.backup_file_valid = false;
    unsigned verifications_before = fake.backup_verifications;
    CHECK(coffee_ota_confirm_running_main(&record, k_previous_release,
                                          &k_ops, &fake, &error) ==
          COFFEE_OTA_RESULT_DONE_RESTORED);
    CHECK(error == COFFEE_OTA_ERROR_NONE);
    CHECK(fake.valid_marks == 1 && fake.valid_before_durable_intent == 0);
    CHECK(fake.backup_verifications == verifications_before);
    CHECK(record.phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMED);
    return true;
}

int main(void) {
    if (!test_record_integrity_and_slot_selection() ||
        !test_blank_otadata_is_noop_only_without_active_journal() ||
        !test_same_source_release_id_confirms_by_transaction_phase() ||
        !test_candidate_rejection_and_midcopy_retry_keep_recovery_selected() ||
        !test_copy_readback_journal_failure_does_not_select_main() ||
        !test_pending_main_failure_restores_immutable_backup() ||
        !test_missing_backup_never_claims_or_selects_rollback() ||
        !test_failed_journal_after_boot_selection_is_recoverable() ||
        !test_boot_validity_follows_durable_confirmation_intent() ||
        !test_missing_backup_does_not_block_confirmed_main() ||
        !test_missing_backup_does_not_block_confirmed_rollback()) {
        return 1;
    }
    puts("PASS OTA recovery transaction witnesses");
    return 0;
}
