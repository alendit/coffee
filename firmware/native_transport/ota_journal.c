#include "coffee_text.h"
#include "ota_journal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef COFFEE_OTA_JOURNAL_TESTING
static coffee_ota_journal_test_failure_t s_test_failure;
static int s_test_error_number;
static uint32_t s_test_read_bytes;
static bool s_test_read_error_pending;

void coffee_ota_journal_test_fail_next(
    coffee_ota_journal_test_failure_t failure, int error_number,
    uint32_t read_bytes_before_error) {
    s_test_failure = failure;
    s_test_error_number = error_number;
    s_test_read_bytes = read_bytes_before_error;
    s_test_read_error_pending = false;
}

static FILE *journal_open(const char *path, const char *mode) {
    if (s_test_failure == COFFEE_OTA_JOURNAL_TEST_FAIL_OPEN) {
        s_test_failure = COFFEE_OTA_JOURNAL_TEST_FAIL_NONE;
        errno = s_test_error_number;
        return NULL;
    }
    return fopen(path, mode);
}

static size_t journal_read(void *buffer, size_t size, size_t count,
                           FILE *file) {
    if (s_test_failure == COFFEE_OTA_JOURNAL_TEST_FAIL_READ) {
        const size_t partial = s_test_read_bytes < count ?
            s_test_read_bytes : count;
        const size_t actual = fread(buffer, size, partial, file);
        s_test_failure = COFFEE_OTA_JOURNAL_TEST_FAIL_NONE;
        s_test_read_error_pending = true;
        errno = s_test_error_number;
        return actual;
    }
    return fread(buffer, size, count, file);
}

static int journal_error(FILE *file) {
    if (s_test_read_error_pending) {
        s_test_read_error_pending = false;
        return 1;
    }
    return ferror(file);
}

static int journal_close(FILE *file) {
    const bool inject =
        s_test_failure == COFFEE_OTA_JOURNAL_TEST_FAIL_CLOSE;
    const int error_number = s_test_error_number;
    if (inject) s_test_failure = COFFEE_OTA_JOURNAL_TEST_FAIL_NONE;
    const int result = fclose(file);
    if (inject && result == 0) {
        errno = error_number;
        return EOF;
    }
    return result;
}
#else
#define journal_open fopen
#define journal_read fread
#define journal_error ferror
#define journal_close fclose
#endif

const char *coffee_ota_journal_read_status_name(
    coffee_ota_journal_read_status_t status) {
    switch (status) {
        case COFFEE_OTA_JOURNAL_READ_OK: return "ok";
        case COFFEE_OTA_JOURNAL_READ_MISSING: return "missing";
        case COFFEE_OTA_JOURNAL_READ_OPEN_ERROR: return "open";
        case COFFEE_OTA_JOURNAL_READ_ERROR: return "read";
        case COFFEE_OTA_JOURNAL_READ_SHORT: return "short";
        case COFFEE_OTA_JOURNAL_READ_TRAILING: return "trailing";
        case COFFEE_OTA_JOURNAL_READ_CLOSE_ERROR: return "close";
        case COFFEE_OTA_JOURNAL_READ_INVALID_RECORD: return "record";
        case COFFEE_OTA_JOURNAL_READ_INVALID_ARGUMENT: return "argument";
    }
    return "unknown";
}

const char *coffee_ota_journal_selection_name(
    coffee_ota_journal_selection_t selection) {
    switch (selection) {
        case COFFEE_OTA_JOURNAL_SELECTION_NOT_RUN: return "not-run";
        case COFFEE_OTA_JOURNAL_SELECTION_NO_VALID_SLOT: return "no-valid";
        case COFFEE_OTA_JOURNAL_SELECTION_SLOT0: return "slot0";
        case COFFEE_OTA_JOURNAL_SELECTION_SLOT1: return "slot1";
        case COFFEE_OTA_JOURNAL_SELECTION_CONFLICT: return "conflict";
        case COFFEE_OTA_JOURNAL_SELECTION_INVALID_ARGUMENT: return "argument";
    }
    return "unknown";
}

size_t coffee_ota_journal_format_load_error(
    const coffee_ota_journal_load_result_t *result,
    uint32_t stack_min_free_bytes, uint32_t internal_heap_free_bytes,
    uint32_t largest_internal_block_bytes, char *output, size_t capacity) {
    if (result == NULL || output == NULL || capacity == 0) return 0;
    coffee_text_t written_text = coffee_text_begin(output, capacity);
    coffee_text_append(&written_text, "journal s0=");
    coffee_text_append(&written_text, coffee_ota_journal_read_status_name(result->slots[0].status));
    coffee_text_append(&written_text, "/");
    coffee_text_signed(&written_text, result->slots[0].error_number);
    coffee_text_append(&written_text, "/");
    coffee_text_unsigned(&written_text, (unsigned long)result->slots[0].bytes_read, 10, 0, 0);
    coffee_text_append(&written_text, " s1=");
    coffee_text_append(&written_text, coffee_ota_journal_read_status_name(result->slots[1].status));
    coffee_text_append(&written_text, "/");
    coffee_text_signed(&written_text, result->slots[1].error_number);
    coffee_text_append(&written_text, "/");
    coffee_text_unsigned(&written_text, (unsigned long)result->slots[1].bytes_read, 10, 0, 0);
    coffee_text_append(&written_text, " sel=");
    coffee_text_append(&written_text, coffee_ota_journal_selection_name(result->selection));
    coffee_text_append(&written_text, " stack_min=");
    coffee_text_unsigned(&written_text, (unsigned long)stack_min_free_bytes, 10, 0, 0);
    coffee_text_append(&written_text, " heap=");
    coffee_text_unsigned(&written_text, (unsigned long)internal_heap_free_bytes, 10, 0, 0);
    coffee_text_append(&written_text, "/");
    coffee_text_unsigned(&written_text, (unsigned long)largest_internal_block_bytes, 10, 0, 0);
    int written = (int)written_text.length;
    return written < 0 ? 0 : (size_t)written;
}

bool coffee_ota_journal_read_detailed(
    const char *path, coffee_ota_record_t *record,
    coffee_ota_journal_read_result_t *result) {
    if (result == NULL) {
        errno = EINVAL;
        return false;
    }
    result->status = COFFEE_OTA_JOURNAL_READ_INVALID_ARGUMENT;
    result->error_number = EINVAL;
    result->bytes_read = 0;
    if (path == NULL || record == NULL) return false;

    errno = 0;
    FILE *file = journal_open(path, "rb");
    if (file == NULL) {
        result->error_number = errno;
        result->status = errno == ENOENT ? COFFEE_OTA_JOURNAL_READ_MISSING :
                                           COFFEE_OTA_JOURNAL_READ_OPEN_ERROR;
        return false;
    }

    result->status = COFFEE_OTA_JOURNAL_READ_OK;
    result->error_number = 0;
    errno = 0;
    const size_t count = journal_read(record, 1, sizeof(*record), file);
    result->bytes_read = (uint32_t)count;
    const int read_error = errno;
    if (count != sizeof(*record)) {
        if (journal_error(file)) {
            result->status = COFFEE_OTA_JOURNAL_READ_ERROR;
            result->error_number = read_error;
        } else {
            result->status = COFFEE_OTA_JOURNAL_READ_SHORT;
        }
    } else {
        errno = 0;
        const int trailing = fgetc(file);
        const int trailing_error = errno;
        if (trailing != EOF) {
            ++result->bytes_read;
            result->status = COFFEE_OTA_JOURNAL_READ_TRAILING;
        } else if (journal_error(file)) {
            result->status = COFFEE_OTA_JOURNAL_READ_ERROR;
            result->error_number = trailing_error;
        }
    }

    errno = 0;
    const int close_result = journal_close(file);
    const int close_error = errno;
    if (close_result != 0 && result->status == COFFEE_OTA_JOURNAL_READ_OK) {
        result->status = COFFEE_OTA_JOURNAL_READ_CLOSE_ERROR;
        result->error_number = close_error;
    }
    if (result->status == COFFEE_OTA_JOURNAL_READ_OK &&
        !coffee_ota_record_valid(record)) {
        result->status = COFFEE_OTA_JOURNAL_READ_INVALID_RECORD;
    }
    return result->status == COFFEE_OTA_JOURNAL_READ_OK;
}

bool coffee_ota_journal_load_detailed(
    const char *slot0_path, const char *slot1_path,
    coffee_ota_journal_slots_t *workspace,
    coffee_ota_journal_load_result_t *result) {
    if (result == NULL) {
        errno = EINVAL;
        return false;
    }
    memset(result, 0, sizeof(*result));
    if (slot0_path == NULL || slot1_path == NULL || workspace == NULL) {
        result->selection = COFFEE_OTA_JOURNAL_SELECTION_INVALID_ARGUMENT;
        for (size_t i = 0; i < 2; ++i) {
            result->slots[i].status =
                COFFEE_OTA_JOURNAL_READ_INVALID_ARGUMENT;
            result->slots[i].error_number = EINVAL;
        }
        return false;
    }

    coffee_ota_record_t *slots = workspace->slots;
    memset(workspace, 0, sizeof(*workspace));
    coffee_ota_journal_read_detailed(slot0_path, &slots[0], &result->slots[0]);
    coffee_ota_journal_read_detailed(slot1_path, &slots[1], &result->slots[1]);
    const bool valid0 = result->slots[0].status == COFFEE_OTA_JOURNAL_READ_OK;
    const bool valid1 = result->slots[1].status == COFFEE_OTA_JOURNAL_READ_OK;
    if (!valid0 && !valid1) {
        result->selection = COFFEE_OTA_JOURNAL_SELECTION_NO_VALID_SLOT;
        return false;
    }

    unsigned selected_slot = 0;
    if (!coffee_ota_record_select(valid0 ? &slots[0] : NULL,
                                  valid1 ? &slots[1] : NULL,
                                  NULL, &selected_slot)) {
        result->selection = COFFEE_OTA_JOURNAL_SELECTION_CONFLICT;
        return false;
    }
    result->selected_slot = (uint8_t)selected_slot;
    result->selection = selected_slot == 0 ?
        COFFEE_OTA_JOURNAL_SELECTION_SLOT0 :
        COFFEE_OTA_JOURNAL_SELECTION_SLOT1;
    return true;
}

bool coffee_ota_journal_read(const char *path, coffee_ota_record_t *record) {
    coffee_ota_journal_read_result_t result = {0};
    return coffee_ota_journal_read_detailed(path, record, &result);
}

bool coffee_ota_journal_write(const char *inactive_path,
                              const coffee_ota_record_t *record) {
    if (record == NULL || !coffee_ota_record_valid(record)) {
        errno = EINVAL;
        return false;
    }
    FILE *file = fopen(inactive_path, "wb");
    if (file == NULL) return false;
    bool ok = fwrite(record, 1, sizeof(*record), file) == sizeof(*record);
    if (ok) ok = fflush(file) == 0;
    if (ok) ok = fsync(fileno(file)) == 0;
    int saved_errno = errno;
    if (fclose(file) != 0) {
        ok = false;
        saved_errno = errno;
    }
    if (!ok) {
        errno = saved_errno ? saved_errno : EIO;
        return false;
    }
    coffee_ota_record_t readback = {0};
    if (!coffee_ota_journal_read(inactive_path, &readback) ||
        memcmp(&readback, record, sizeof(readback)) != 0) {
        errno = EIO;
        return false;
    }
    return true;
}
