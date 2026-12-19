#include <stdbool.h>
#include <stdint.h>
#ifdef COFFEE_OTA_JOURNAL_TESTING
#include "ota_journal.h"
#endif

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

// Each call completes synchronously. A failed close still consumes FILE.
#ifdef COFFEE_JOURNAL_MAP
extern const char *coffee_host_journal_path(const char *path, bool write);
#endif
FILE *coffee_journal_open(const char *path, bool write, int32_t *error, bool *missing) {
    errno = 0;
#ifdef COFFEE_JOURNAL_MAP
    path = coffee_host_journal_path(path, write);
#endif
    FILE *file = path == NULL ? NULL :
        write ? fopen(path, "wb") : journal_open(path, "rb");
    *error = errno;
    *missing = *error == ENOENT;
    return file;
}

uint32_t coffee_journal_read(FILE *file, void *out, uint32_t size,
                             int32_t *error, bool *failed) {
    errno = 0;
    size_t bytes = journal_read(out, 1, size, file);
    *error = errno;
    *failed = bytes != size && journal_error(file);
    return bytes;
}

int32_t coffee_journal_tail(FILE *file, int32_t *error) {
    errno = 0;
    int byte = fgetc(file);
    *error = errno;
    if (byte != EOF) return 1;
    return journal_error(file) ? -1 : 0;
}

int32_t coffee_journal_write(FILE *file, const void *bytes, uint32_t size) {
    return fwrite(bytes, 1, size, file) == size ? 0 : (errno ? errno : EIO);
}

int32_t coffee_journal_flush(FILE *file) {
    return fflush(file) == 0 ? 0 : (errno ? errno : EIO);
}

int32_t coffee_journal_sync(FILE *file) {
#ifdef COFFEE_OTA_JOURNAL_TESTING
    if (s_test_failure == COFFEE_OTA_JOURNAL_TEST_FAIL_SYNC) {
        s_test_failure = COFFEE_OTA_JOURNAL_TEST_FAIL_NONE;
        return s_test_error_number;
    }
#endif
    return fsync(fileno(file)) == 0 ? 0 : (errno ? errno : EIO);
}

bool coffee_journal_close(FILE *file, int32_t *error) {
    errno = 0;
    int result = journal_close(file);
    *error = errno;
    return result == 0;
}
