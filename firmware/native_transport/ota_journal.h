#ifndef COFFEE_OTA_JOURNAL_H
#define COFFEE_OTA_JOURNAL_H

#include <stddef.h>
#include <stdint.h>
#include "ota_transaction.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    COFFEE_OTA_JOURNAL_READ_OK = 0,
    COFFEE_OTA_JOURNAL_READ_MISSING,
    COFFEE_OTA_JOURNAL_READ_OPEN_ERROR,
    COFFEE_OTA_JOURNAL_READ_ERROR,
    COFFEE_OTA_JOURNAL_READ_SHORT,
    COFFEE_OTA_JOURNAL_READ_TRAILING,
    COFFEE_OTA_JOURNAL_READ_CLOSE_ERROR,
    COFFEE_OTA_JOURNAL_READ_INVALID_RECORD,
    COFFEE_OTA_JOURNAL_READ_INVALID_ARGUMENT,
} coffee_ota_journal_read_status_t;

typedef struct {
    coffee_ota_journal_read_status_t status;
    int error_number;
    uint32_t bytes_read;
} coffee_ota_journal_read_result_t;

typedef enum {
    COFFEE_OTA_JOURNAL_SELECTION_NOT_RUN = 0,
    COFFEE_OTA_JOURNAL_SELECTION_NO_VALID_SLOT,
    COFFEE_OTA_JOURNAL_SELECTION_SLOT0,
    COFFEE_OTA_JOURNAL_SELECTION_SLOT1,
    COFFEE_OTA_JOURNAL_SELECTION_CONFLICT,
    COFFEE_OTA_JOURNAL_SELECTION_INVALID_ARGUMENT,
} coffee_ota_journal_selection_t;

typedef struct {
    coffee_ota_journal_read_result_t slots[2];
    coffee_ota_journal_selection_t selection;
    uint8_t selected_slot;
} coffee_ota_journal_load_result_t;

/* Detailed reads preserve the same record validation while reporting why each
 * slot did or did not produce a trusted record. Result outputs are required.
 * Bytes are the count actually consumed; trailing-data counts the first extra
 * byte. */
bool coffee_ota_journal_read_detailed(
    const char *path, coffee_ota_record_t *record,
    coffee_ota_journal_read_result_t *result);
// The storage task owns these two slots. Only selected_slot on success
// designates a verified record. Failed reads leave the slots untrusted.
typedef struct {
    coffee_ota_record_t slots[2];
} coffee_ota_journal_slots_t;

bool coffee_ota_journal_load_detailed(
    const char *slot0_path, const char *slot1_path,
    coffee_ota_journal_slots_t *workspace,
    coffee_ota_journal_load_result_t *result);
const char *coffee_ota_journal_read_status_name(
    coffee_ota_journal_read_status_t status);
const char *coffee_ota_journal_selection_name(
    coffee_ota_journal_selection_t selection);
size_t coffee_ota_journal_format_load_error(
    const coffee_ota_journal_load_result_t *result,
    uint32_t stack_min_free_bytes, uint32_t internal_heap_free_bytes,
    uint32_t largest_internal_block_bytes, char *output, size_t capacity);

/* Compatibility entry point used by recovery. */
bool coffee_ota_journal_read(const char *path, coffee_ota_record_t *record);
/* The caller must pass the INACTIVE slot. The active slot is never touched.
 * A torn write is rejected by length/CRC on boot. No rename-overwrite semantics
 * are required from the filesystem. Success includes durable sync + readback. */
bool coffee_ota_journal_write(const char *inactive_path,
                              const coffee_ota_record_t *record);

#ifdef COFFEE_OTA_JOURNAL_TESTING
typedef enum {
    COFFEE_OTA_JOURNAL_TEST_FAIL_NONE = 0,
    COFFEE_OTA_JOURNAL_TEST_FAIL_OPEN,
    COFFEE_OTA_JOURNAL_TEST_FAIL_READ,
    COFFEE_OTA_JOURNAL_TEST_FAIL_CLOSE,
} coffee_ota_journal_test_failure_t;

void coffee_ota_journal_test_fail_next(
    coffee_ota_journal_test_failure_t failure, int error_number,
    uint32_t read_bytes_before_error);
#endif

#ifdef __cplusplus
}

struct StorageJournal {
    coffee_ota_journal_slots_t workspace;
    coffee_ota_journal_load_result_t diagnostic;
    char error[96];
    uint8_t slot;
    bool available;

    coffee_ota_record_t &selected() { return workspace.slots[slot]; }
    StorageJournal() = default;
    StorageJournal(const StorageJournal &) = delete;
    StorageJournal &operator=(const StorageJournal &) = delete;
};
#endif
#endif
