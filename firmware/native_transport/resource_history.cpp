#include "coffee_text.h"
#include "resource_history.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr size_t kPathBytes = 160U;
static_assert(2U * COFFEE_RESOURCE_LOG_FILE_MAX_BYTES <=
              COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES,
              "resource-history files must fit their independent byte budget");

bool make_path(char *path, size_t capacity, const char *directory,
               const char *name) {
    if (path == nullptr || directory == nullptr || name == nullptr) return false;
    size_t length = coffee_text_join(path, capacity, directory, "/", name);
    return length > 0 && length < capacity;
}

void set_error(coffee_resource_history_result_t *result, const char *error) {
    if (result == nullptr) return;
    coffee_text_copy(result->error, sizeof(result->error), error);
}

__attribute__((noinline))
bool resource_history_sync_and_close(FILE *file) {
    if (file == nullptr) return true;
    bool okay = fflush(file) == 0;
    int descriptor = fileno(file);
    if (okay && descriptor >= 0) okay = fsync(descriptor) == 0;
    if (fclose(file) != 0) okay = false;
    return okay;
}

__attribute__((noinline))
bool resource_history_recover_partial_tail(
    const char *path, bool *recovered,
    coffee_resource_history_result_t *result) {
    FILE *file = fopen(path, "r+b");
    if (file == nullptr) {
        if (errno == ENOENT) return true;
        set_error(result, "resource tail open failed");
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        set_error(result, "resource tail seek failed");
        return false;
    }
    long end = ftell(file);
    if (end < 0) {
        fclose(file);
        set_error(result, "resource tail size failed");
        return false;
    }
    if (end == 0 || fseek(file, end - 1, SEEK_SET) != 0) {
        if (end == 0) {
            fclose(file);
            return true;
        }
        fclose(file);
        set_error(result, "resource tail seek failed");
        return false;
    }
    int last = fgetc(file);
    if (last == '\n') {
        fclose(file);
        return true;
    }
    // A reset can leave one bounded final JSONL row without its delimiter.
    // Terminate it so future rows remain independently readable; the offline
    // parser reports and skips the malformed row if its JSON was incomplete.
    bool recovered_ok = fseek(file, 0, SEEK_END) == 0;
    if (recovered_ok) recovered_ok = fputc('\n', file) != EOF;
    if (!resource_history_sync_and_close(file) || !recovered_ok) {
        set_error(result, "resource tail recovery failed");
        return false;
    }
    if (recovered != nullptr) *recovered = true;
    return true;
}

__attribute__((noinline))
bool resource_history_file_size(const char *path, uint64_t *size) {
    struct stat info = {};
    if (stat(path, &info) != 0) {
        if (errno == ENOENT) {
            if (size != nullptr) *size = 0;
            return true;
        }
        return false;
    }
    if (!S_ISREG(info.st_mode) || info.st_size < 0) return false;
    if (size != nullptr) *size = static_cast<uint64_t>(info.st_size);
    return true;
}

__attribute__((noinline))
bool resource_history_rotate_current(
    const char *current, const char *previous,
    coffee_resource_history_result_t *result) {
    uint64_t current_bytes = 0;
    if (!resource_history_file_size(current, &current_bytes)) {
        set_error(result, "resource current stat failed");
        return false;
    }
    if (remove(previous) != 0 && errno != ENOENT) {
        set_error(result, "resource previous remove failed");
        return false;
    }
    if (current_bytes == 0) return true;
    if (rename(current, previous) != 0) {
        set_error(result, "resource rotation rename failed");
        return false;
    }
    if (result != nullptr) result->rotated = true;
    return true;
}

}  // namespace

extern "C" bool coffee_resource_history_name_valid(const char *name) {
    return name != nullptr &&
        (strcmp(name, COFFEE_RESOURCE_LOG_CURRENT_NAME) == 0 ||
         strcmp(name, COFFEE_RESOURCE_LOG_PREVIOUS_NAME) == 0);
}

extern "C" __attribute__((noinline))
coffee_resource_history_result_t coffee_resource_history_append(
    const char *directory, const uint8_t *line, size_t length) {
    coffee_resource_history_result_t result = {};
    if (directory == nullptr || line == nullptr || length == 0 ||
        length > COFFEE_RESOURCE_LOG_LINE_MAX_BYTES || line[length - 1] != '\n') {
        set_error(&result, "resource row is outside bounds");
        return result;
    }
    char current[kPathBytes] = {};
    char previous[kPathBytes] = {};
    if (!make_path(current, sizeof(current), directory,
                   COFFEE_RESOURCE_LOG_CURRENT_NAME) ||
        !make_path(previous, sizeof(previous), directory,
                   COFFEE_RESOURCE_LOG_PREVIOUS_NAME)) {
        set_error(&result, "resource path is outside bounds");
        return result;
    }
    if (!resource_history_recover_partial_tail(
            current, &result.recovered_tail, &result)) {
        return result;
    }
    uint64_t current_bytes = 0;
    if (!resource_history_file_size(current, &current_bytes)) {
        set_error(&result, "resource current stat failed");
        return result;
    }
    uint64_t previous_bytes = 0;
    if (!resource_history_file_size(previous, &previous_bytes)) {
        set_error(&result, "resource previous stat failed");
        return result;
    }
    if (current_bytes > COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES ||
        length > COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES - current_bytes) {
        set_error(&result, "resource ring exceeds its byte budget");
        return result;
    }
    const bool file_limit = current_bytes > COFFEE_RESOURCE_LOG_FILE_MAX_BYTES ||
        current_bytes + length > COFFEE_RESOURCE_LOG_FILE_MAX_BYTES;
    const bool total_limit = previous_bytes >
        COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES - current_bytes - length;
    if (file_limit || total_limit) {
        if (!resource_history_rotate_current(current, previous, &result))
            return result;
    }
    FILE *file = fopen(current, "ab");
    if (file == nullptr) {
        set_error(&result, "resource current open failed");
        return result;
    }
    const size_t written = fwrite(line, 1, length, file);
    const bool durable = resource_history_sync_and_close(file);
    if (written != length || !durable) {
        set_error(&result, "resource row write or sync failed");
        return result;
    }
    result.okay = true;
    return result;
}
