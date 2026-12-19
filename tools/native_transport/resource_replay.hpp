// Real task, actual file operations. Only remap the SD directory,
// PSRAM allocation and the board clock.
#pragma once
#include "resource_history.h"
#include "boot_commands.h"
#include <string>

namespace resource_test {
static std::string current, previous;
constexpr size_t limit = 4U * 1024U * 1024U;
constexpr char row[] = "{\"sample\":1}\n";
constexpr size_t length = sizeof(row) - 1;
static std::string root;
static constexpr char oversized_log[]="capture-20000101T010000Z.jsonl";

static void seed(const std::string &name, const std::string &bytes) {
    FILE *file = fopen(name.c_str(), "wb");
    assert(file && fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size());
    assert(fclose(file) == 0);
}
static std::string read(const std::string &name) {
    FILE *file = fopen(name.c_str(), "rb");
    assert(file && fseek(file, 0, SEEK_END) == 0);
    long n = ftell(file);
    assert(n > 0 && fseek(file, 0, SEEK_SET) == 0);
    std::string bytes(static_cast<size_t>(n), '\0');
    assert(fread(&bytes[0], 1, bytes.size(), file) == bytes.size());
    assert(fclose(file) == 0);
    return bytes;
}

static void start(const char *directory) {
    root=directory;
    current = std::string(directory) + "/" COFFEE_RESOURCE_LOG_CURRENT_NAME;
    previous = std::string(directory) + "/" COFFEE_RESOURCE_LOG_PREVIOUS_NAME;
    coffee_data_plane_status_t snapshot = {};
    // The second allocation fails. Storage may continue without the
    // optional queue, and boot retries with no outstanding allocation.
    check_pool = true;
    CoffeeBoot boot;
    // Keep platform reservations opaque. The production startup owner
    // must release the optional rows when creating the storage task fails.
    static uint8_t handles[COFFEE_BOOT_TELEMETRY + 1];
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        CoffeeBootCommand command = {};
        bool ok = true;
        for (unsigned i = 0; i < 64; ++i) {
            const auto op = coffee_boot_next(&boot, &command, ok);
            ok = true;
            if (op >= COFFEE_BOOT_CAPTURE_ITEMS && op <= COFFEE_BOOT_TELEMETRY) {
                command.resource = &handles[op];
            } else if (op == COFFEE_BOOT_STORAGE) {
                assert(coffee_data_plane_status(&snapshot));
                if (!attempt) {
                    assert(snapshot.resource_history_state == 2);
                    assert(snapshot.resource_history_errors == 1 && pool_blocks == 0);
                } else {
                    assert(pool_blocks == 2);
                    if (attempt == 1)
                        assert(coffee_data_plane_resource_submit(row, length) == 0);
                }
                ok = attempt == 2;
            } else if (op == COFFEE_BOOT_FAILED || op == COFFEE_BOOT_PUBLISH) {
                assert(op == (attempt == 2 ? COFFEE_BOOT_PUBLISH : COFFEE_BOOT_FAILED));
                assert(pool_blocks == (attempt == 2 ? 2U : 0U));
                break;
            }
            assert(i != 63);
        }
    }
    check_pool = false;
    assert(coffee_data_plane_resource_submit(row, length) == 1);
}

static void turn(const coffee_data_plane_status_t &status, unsigned step) {
    switch (step) {
    case 1:
        assert(status.resource_history_errors == 2 && status.resource_history_dropped == 2);
        assert(!strcmp(status.resource_history_error, "storage is unavailable"));
        assert(!status.resource_history_queue_depth);
        break;
    case 5: {
        assert(!status.resource_history_rows);
        seed(current, "{\"sample\":3");
        assert(!status.resource_history_files);
        assert(coffee_data_plane_resource_submit(row, length - 1) == 2);
        std::string oversized(2049, '\n');
        assert(coffee_data_plane_resource_submit(oversized.data(), oversized.size()) == 2);
        char mutable_row[sizeof(row)];
        memcpy(mutable_row, row, sizeof(row));
        assert(coffee_data_plane_resource_submit(mutable_row, length) == 1);
        mutable_row[2] = 'X';
        assert(coffee_data_plane_resource_submit(mutable_row, length) == 1);
        assert(coffee_data_plane_resource_submit(row, length) == 0);
        break;
    }
    case 6:
    case 7:
        // Active pump, then a pending brew request. No SD work yet.
        assert(status.resource_history_queue_depth == 2 && !status.resource_history_rows);
        assert(status.resource_history_queue_high_water == 2 && status.resource_history_dropped == 3);
        assert(read(current) == "{\"sample\":3" && !status.resource_history_files);
        break;
    case 8:
        assert(status.resource_history_rows == 1 && status.resource_history_queue_depth == 1);
        assert(!status.resource_history_error[0] && status.resource_history_state == 1);
        assert(status.resource_history_recovered_tails == 1 && status.resource_history_files == 1);
        assert(read(current) == std::string("{\"sample\":3\n") + row);
        // A real directory is not a valid predecessor. The task must
        // reject this row, retain the previous data and release the loan.
        assert(mkdir(previous.c_str(), 0700) == 0);
        break;
    case 9:
        assert(status.resource_history_rows == 1 && status.resource_history_errors == 3);
        assert(status.resource_history_dropped == 4 && !status.resource_history_queue_depth);
        assert(!strcmp(status.resource_history_error, "resource previous stat failed"));
        assert(read(current) == std::string("{\"sample\":3\n") + row);
        assert(status.resource_history_files == 1 && rmdir(previous.c_str()) == 0);
        seed(current, std::string(limit, 'x'));
        seed(previous, "older resource history\n");
        assert(coffee_data_plane_resource_submit(row, length) == 1);
        assert(coffee_data_plane_resource_submit(row, length) == 1);
        break;
    case 10:
        assert(status.resource_history_files == 2);
        assert(status.resource_history_rows == 2 && status.resource_history_recovered_tails == 2);
        assert(read(previous) == std::string(limit, 'x') + '\n' && read(current) == row);
        // Only the aggregate file limit requires rotation this time.
        seed(current, std::string(limit - length - 1, 'q') + '\n');
        break;
    case 11:
        assert(status.resource_history_rows == 3 && !status.resource_history_error[0]);
        assert(read(previous) == std::string(limit - length - 1, 'q') + '\n');
        assert(read(current) == row);
        assert(coffee_data_plane_resource_submit(std::string(2048, '\n').data(), 2048) == 1);
        break;
    case 12:
        assert(status.resource_history_rows == 4 && !status.resource_history_queue_depth);
        assert(read(current) == row + std::string(2048, '\n'));
        assert(unlink(current.c_str()) == 0 && unlink(previous.c_str()) == 0);
        puts("PASS resource history boot rollback, admission, recovery and rotation");
        break;
    }
}
} // namespace resource_test

extern "C" const char *coffee_host_sd_path(const char *path) {
    using namespace resource_test;
    if (!strcmp(path,kLogDirectory)) return root.c_str();
    assert(!strncmp(path,"/sd/coffee-logs/",sizeof(kLogDirectory)));
    const char *name=path+sizeof(kLogDirectory);
    if (!strcmp(name,COFFEE_RESOURCE_LOG_CURRENT_NAME)) return current.c_str();
    if (!strcmp(name,COFFEE_RESOURCE_LOG_PREVIOUS_NAME)) return previous.c_str();
    static std::string mapped;
    mapped=root + (cold_start && strcmp(name,oversized_log) ? "/missing/" : "/") + name;
    return mapped.c_str();
}
extern "C" int coffee_host_fflush(FILE *file) {
    int result = fflush(file);
    if (!result && !strcmp(storage_status().storage_operation, "log-flush")) ++flushes;
    return result;
}
extern "C" int coffee_host_fsync(int fd) {return fsync(fd);}
