#include "resource_history.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>

#include <string>

static std::string path(const char *directory, const char *name) {
    return std::string(directory) + "/" + name;
}

static std::string read_file(const std::string &name) {
    FILE *file = fopen(name.c_str(), "rb");
    assert(file != nullptr);
    assert(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    assert(length >= 0);
    assert(fseek(file, 0, SEEK_SET) == 0);
    std::string result(static_cast<size_t>(length), '\0');
    assert(result.empty() || fread(&result[0], 1, result.size(), file) ==
                             result.size());
    assert(fclose(file) == 0);
    return result;
}

static void seed_file(const std::string &name, const uint8_t *bytes,
                      size_t length) {
    FILE *file = fopen(name.c_str(), "wb");
    assert(file != nullptr);
    assert(length == 0 || fwrite(bytes, 1, length, file) == length);
    assert(fclose(file) == 0);
}

int main() {
    assert(coffee_resource_history_name_valid(COFFEE_RESOURCE_LOG_CURRENT_NAME));
    assert(coffee_resource_history_name_valid(COFFEE_RESOURCE_LOG_PREVIOUS_NAME));
    assert(!coffee_resource_history_name_valid("../resource-history.jsonl"));
    assert(2ULL * COFFEE_RESOURCE_LOG_FILE_MAX_BYTES <=
           COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES);

    char directory_template[] = "/tmp/coffee-resource-history-XXXXXX";
    char *directory = mkdtemp(directory_template);
    assert(directory != nullptr);
    const uint8_t first[] = "{\"sample\":1}\n";
    const uint8_t second[] = "{\"sample\":2}\n";
    auto result = coffee_resource_history_append(directory, first,
                                                  sizeof(first) - 1U);
    assert(result.okay && !result.recovered_tail && !result.rotated);
    assert(read_file(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME)) ==
           std::string(reinterpret_cast<const char *>(first), sizeof(first) - 1U));

    // A reboot between fwrite and its row delimiter leaves one partial line.
    const uint8_t partial[] = "{\"sample\":3";
    FILE *current = fopen(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME).c_str(),
                          "ab");
    assert(current != nullptr);
    assert(fwrite(partial, 1, sizeof(partial) - 1U, current) ==
           sizeof(partial) - 1U);
    assert(fclose(current) == 0);
    result = coffee_resource_history_append(directory, second,
                                             sizeof(second) - 1U);
    assert(result.okay && result.recovered_tail && !result.rotated);
    std::string recovered = read_file(
        path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME));
    assert(recovered.find("{\"sample\":3\n") != std::string::npos);
    assert(recovered.rfind(reinterpret_cast<const char *>(second)) !=
           std::string::npos);

    // Fill current at the exact per-file limit. Rotation removes only the old
    // resource predecessor, never capture files, then starts a fresh current.
    const uint8_t old_previous[] = "older resource history\n";
    seed_file(path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME),
              old_previous, sizeof(old_previous) - 1U);
    std::string full(COFFEE_RESOURCE_LOG_FILE_MAX_BYTES, 'x');
    seed_file(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME),
              reinterpret_cast<const uint8_t *>(full.data()), full.size());
    result = coffee_resource_history_append(directory, first,
                                             sizeof(first) - 1U);
    assert(result.okay && result.recovered_tail && result.rotated);
    std::string previous = read_file(
        path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME));
    assert(previous.size() == COFFEE_RESOURCE_LOG_FILE_MAX_BYTES + 1U);
    assert(previous.back() == '\n');
    assert(previous.find("older resource history") == std::string::npos);
    assert(read_file(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME)) ==
           std::string(reinterpret_cast<const char *>(first), sizeof(first) - 1U));
    struct stat current_info = {}, previous_info = {};
    assert(stat(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME).c_str(),
                &current_info) == 0);
    assert(stat(path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME).c_str(),
                &previous_info) == 0);
    assert(static_cast<uint64_t>(current_info.st_size) +
           static_cast<uint64_t>(previous_info.st_size) <=
           COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES);

    // Also rotate when neither current append nor file size reaches its
    // individual limit, but the two retained files would exceed 8 MiB.
    std::string near_full(COFFEE_RESOURCE_LOG_FILE_MAX_BYTES -
                          (sizeof(first) - 1U), 'q');
    near_full.back() = '\n';
    seed_file(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME),
              reinterpret_cast<const uint8_t *>(near_full.data()),
              near_full.size());
    std::string oversized_previous(
        COFFEE_RESOURCE_LOG_FILE_MAX_BYTES + 1U, 'p');
    oversized_previous.back() = '\n';
    seed_file(path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME),
              reinterpret_cast<const uint8_t *>(oversized_previous.data()),
              oversized_previous.size());
    result = coffee_resource_history_append(directory, first,
                                             sizeof(first) - 1U);
    assert(result.okay && result.rotated && !result.recovered_tail);
    assert(read_file(path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME)) ==
           near_full);
    assert(read_file(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME)) ==
           std::string(reinterpret_cast<const char *>(first), sizeof(first) - 1U));
    assert(stat(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME).c_str(),
                &current_info) == 0);
    assert(stat(path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME).c_str(),
                &previous_info) == 0);
    assert(static_cast<uint64_t>(current_info.st_size) +
           static_cast<uint64_t>(previous_info.st_size) ==
           COFFEE_RESOURCE_LOG_FILE_MAX_BYTES);

    uint8_t oversized[COFFEE_RESOURCE_LOG_LINE_MAX_BYTES + 1U] = {};
    oversized[sizeof(oversized) - 1U] = '\n';
    result = coffee_resource_history_append(directory, oversized,
                                             sizeof(oversized));
    assert(!result.okay && strcmp(result.error, "resource row is outside bounds") == 0);
    result = coffee_resource_history_append("/no/such/resource-directory",
                                             first, sizeof(first) - 1U);
    assert(!result.okay && strcmp(result.error,
                                   "resource current open failed") == 0);

    remove(path(directory, COFFEE_RESOURCE_LOG_CURRENT_NAME).c_str());
    remove(path(directory, COFFEE_RESOURCE_LOG_PREVIOUS_NAME).c_str());
    assert(rmdir(directory) == 0);
    puts("PASS resource history rotation and tail recovery");
    return 0;
}
