// Inserts production capture sync/catalog/range-read functions with a FATFS-like file fixture.
#include "data_plane.h"
#include "data_job_slot.h"
#include "resource_history.h"
#include "coffee_text.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <stdlib.h>
#include <string>

constexpr char kLogDirectory[] = "/sd/coffee-logs";
constexpr uint64_t kMaxFileBytes = 8ULL * 1024ULL * 1024ULL;
constexpr size_t kJobSlots = 8;
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
struct LogRequest {
    uint32_t job_id;
    uint32_t offset;
    uint16_t length;
    char name[COFFEE_LOG_NAME_BYTES];
};

FILE *s_log_file = nullptr;
char s_active_name[COFFEE_LOG_NAME_BYTES] = {};
coffee_data_job_slot_t s_jobs[kJobSlots] = {};
coffee_log_file_t s_files[COFFEE_LOG_MAX_FILES] = {};
size_t s_file_count = 0;
uint64_t s_total_log_bytes = 0;
uint32_t s_capture_file_count = 0;
uint64_t s_active_file_bytes = 0;
uint32_t s_pruned_files = 0;
coffee_data_plane_status_t s_status = {};
uint64_t s_last_flush_at_us = 0;
int s_lock = 0;
static bool fail_psram_allocation = false;
static unsigned psram_allocations = 0;

static void *heap_caps_malloc(size_t bytes, uint32_t capabilities) {
    assert(capabilities == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ++psram_allocations;
    return fail_psram_allocation ? nullptr : malloc(bytes);
}
static void heap_caps_free(void *memory) { free(memory); }

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

void status_error(const char *message);
void set_job(uint32_t id, uint8_t state, const char *error = nullptr);
uint64_t now_us();

DIR *fixture_opendir(const char *path);
int fixture_stat(const char *path, struct stat *info);
FILE *fixture_fopen(const char *path, const char *mode);
int fixture_fclose(FILE *file);
int fixture_fflush(FILE *file);
int fixture_fsync(int descriptor);
int fixture_fseek(FILE *file, long offset, int origin);
size_t fixture_fread(void *bytes, size_t size, size_t count, FILE *file);
int fixture_ferror(FILE *file);
int fixture_remove(const char *path);

#define opendir(path) fixture_opendir(path)
#define stat(path, info) fixture_stat((path), (info))
#define fopen(path, mode) fixture_fopen((path), (mode))
#define fclose(file) fixture_fclose(file)
#define fflush(file) fixture_fflush(file)
#define fsync(descriptor) fixture_fsync(descriptor)
#define fseek(file, offset, origin) fixture_fseek((file), (offset), (origin))
#define fread(bytes, size, count, file) \
    fixture_fread((bytes), (size), (count), (file))
#define ferror(file) fixture_ferror(file)
#define remove(path) fixture_remove(path)

// COFFEE_FUNCTIONS

#undef opendir
#undef stat
#undef fopen
#undef fclose
#undef fflush
#undef fsync
#undef fseek
#undef fread
#undef ferror
#undef remove

static std::string log_directory;
static off_t visible_active_size = 0;
static unsigned flush_calls = 0;
static unsigned fsync_calls = 0;
static unsigned reader_opens = 0;
static bool fail_flush = false;
static bool fail_fsync = false;
static bool fail_read = false;
static bool read_attempted = false;
static char last_status_error[80] = {};

void status_error(const char *message) {
    snprintf(last_status_error, sizeof(last_status_error), "%s", message);
}

void set_job(uint32_t id, uint8_t state, const char *error) {
    for (size_t i = 0; i < kJobSlots; ++i) {
        if (s_jobs[i].id == id) {
            s_jobs[i].state = state;
            if (error != nullptr) {
                snprintf(s_jobs[i].error, sizeof(s_jobs[i].error), "%s", error);
            }
            return;
        }
    }
    assert(false && "job ID must exist in test fixture");
}

uint64_t now_us() {
    static uint64_t clock = 0;
    return ++clock;
}

static std::string host_path(const char *virtual_path) {
    const char prefix[] = "/sd/coffee-logs/";
    assert(strncmp(virtual_path, prefix, sizeof(prefix) - 1U) == 0);
    return log_directory + "/" + (virtual_path + sizeof(prefix) - 1U);
}

DIR *fixture_opendir(const char *path) {
    assert(strcmp(path, kLogDirectory) == 0);
    return ::opendir(log_directory.c_str());
}

int fixture_stat(const char *path, struct stat *info) {
    std::string local_path = host_path(path);
    if (::stat(local_path.c_str(), info) != 0) return -1;
    if (strcmp(path + sizeof(kLogDirectory), s_active_name) == 0) {
        info->st_size = visible_active_size;
    }
    return 0;
}

FILE *fixture_fopen(const char *path, const char *mode) {
    FILE *file = ::fopen(host_path(path).c_str(), mode);
    if (file != nullptr && mode[0] == 'r') ++reader_opens;
    return file;
}

int fixture_fclose(FILE *file) {
    return ::fclose(file);
}

int fixture_fflush(FILE *file) {
    ++flush_calls;
    if (fail_flush) {
        errno = EIO;
        return EOF;
    }
    return ::fflush(file);
}

int fixture_fsync(int descriptor) {
    ++fsync_calls;
    if (fail_fsync) {
        errno = EIO;
        return -1;
    }
    struct stat info = {};
    if (::fstat(descriptor, &info) != 0) return -1;
    visible_active_size = info.st_size;
    return 0;
}

int fixture_fseek(FILE *file, long offset, int origin) {
    return ::fseek(file, offset, origin);
}

size_t fixture_fread(void *bytes, size_t size, size_t count, FILE *file) {
    read_attempted = true;
    if (fail_read) return 0;
    return ::fread(bytes, size, count, file);
}

int fixture_ferror(FILE *file) {
    return (fail_read && read_attempted) || ::ferror(file);
}

int fixture_remove(const char *path) {
    return ::remove(host_path(path).c_str());
}

static void prepare_job(uint32_t id) {
    assert(id > 0 && id <= kJobSlots);
    if (s_jobs[id - 1U].bytes != nullptr)
        heap_caps_free(s_jobs[id - 1U].bytes);
    memset(&s_jobs[id - 1U], 0, sizeof(s_jobs[id - 1U]));
    s_jobs[id - 1U].id = id;
}

static void request_page(uint32_t id, const char *name, uint32_t offset) {
    prepare_job(id);
    LogRequest request = {};
    request.job_id = id;
    request.offset = offset;
    request.length = COFFEE_LOG_PAGE_MAX;
    assert(snprintf(request.name, sizeof(request.name), "%s", name) > 0);
    complete_log_request(request);
}

static coffee_data_job_slot_t &job(uint32_t id) {
    return s_jobs[id - 1U];
}

static uint64_t listed_size(const char *name) {
    coffee_log_file_t files[COFFEE_LOG_MAX_FILES] = {};
    size_t count = coffee_data_plane_log_files(files, COFFEE_LOG_MAX_FILES);
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(files[i].name, name) == 0) return files[i].size_bytes;
    }
    assert(false && "expected file in production catalog");
    return 0;
}

static void assert_page(uint32_t id, const char *bytes, size_t length,
                        uint32_t next_offset) {
    coffee_data_job_slot_t &result = job(id);
    assert(result.state == 2);
    assert(result.length == length);
    assert(result.next_offset == next_offset);
    assert(result.eof == 1);
    assert(memcmp(result.bytes, bytes, length) == 0);
}

static void assert_failed(uint32_t id, const char *error) {
    coffee_data_job_slot_t &result = job(id);
    assert(result.state == 3);
    assert(result.length == 0);
    assert(result.eof == 0);
    assert(strcmp(result.error, error) == 0);
}

int main() {
    static_assert(COFFEE_LOG_PAGE_MAX == 4096, "log page bound changed");
    char directory_template[] = "/tmp/coffee-active-log-XXXXXX";
    char *created_directory = mkdtemp(directory_template);
    assert(created_directory != nullptr);
    log_directory = created_directory;

    const char active_name[] = "capture-20261017T000001Z.jsonl";
    const char closed_name[] = "capture-20261017T000000Z.jsonl";
    const char resource_name[] = COFFEE_RESOURCE_LOG_CURRENT_NAME;
    const char previous_resource_name[] = COFFEE_RESOURCE_LOG_PREVIOUS_NAME;
    std::string active_path = log_directory + "/" + active_name;
    std::string closed_path = log_directory + "/" + closed_name;
    FILE *closed = ::fopen(closed_path.c_str(), "wb");
    assert(closed != nullptr);
    const char closed_bytes[] = "closed-capture\n";
    assert(::fwrite(closed_bytes, 1, sizeof(closed_bytes) - 1U, closed) ==
           sizeof(closed_bytes) - 1U);
    assert(::fclose(closed) == 0);
    const char resource_bytes[] = "{\"schema\":\"coffee-resource-v1\"}\n";
    FILE *resource = ::fopen((log_directory + "/" + resource_name).c_str(), "wb");
    assert(resource != nullptr);
    assert(::fwrite(resource_bytes, 1, sizeof(resource_bytes) - 1U, resource) ==
           sizeof(resource_bytes) - 1U);
    assert(::fclose(resource) == 0);
    FILE *previous_resource = ::fopen(
        (log_directory + "/" + previous_resource_name).c_str(), "wb");
    assert(previous_resource != nullptr);
    assert(::fwrite(resource_bytes, 1, sizeof(resource_bytes) - 1U,
                    previous_resource) == sizeof(resource_bytes) - 1U);
    assert(::fclose(previous_resource) == 0);

    FILE *active_seed = ::fopen(active_path.c_str(), "wb");
    assert(active_seed != nullptr && ::fclose(active_seed) == 0);
    assert(open_current_log());
    assert(strcmp(s_active_name, active_name) == 0);
    refresh_catalog();
    assert(catalog_contains(active_name));
    assert(listed_size(active_name) == 0);
    assert(listed_size(closed_name) == sizeof(closed_bytes) - 1U);
    assert(s_file_count == 4 && s_capture_file_count == 2);
    assert(s_status.log_files == 2);
    assert(s_status.log_total_bytes == sizeof(closed_bytes) - 1U);
    assert(s_status.resource_history_files == 2);
    assert(s_status.resource_history_total_bytes ==
           2U * (sizeof(resource_bytes) - 1U));
    assert(listed_size(resource_name) == sizeof(resource_bytes) - 1U);
    assert(listed_size(previous_resource_name) == sizeof(resource_bytes) - 1U);
    assert(safe_log_name(resource_name));
    assert(safe_log_name(previous_resource_name));
    assert(!safe_log_name("../resource-history.jsonl"));

    request_page(1, closed_name, 0);
    assert_page(1, closed_bytes, sizeof(closed_bytes) - 1U,
                sizeof(closed_bytes) - 1U);
    assert(fsync_calls == 0); // Closed-file reads retain their prior flush-only path.
    request_page(2, closed_name, sizeof(closed_bytes) - 1U);
    assert(job(2).state == 2 && job(2).length == 0 && job(2).eof == 1);
    request_page(8, resource_name, 0);
    assert_page(8, resource_bytes, sizeof(resource_bytes) - 1U,
                sizeof(resource_bytes) - 1U);
    assert(fsync_calls == 0); // Resource rows were synced by their writer.

    const char first[] = "entry-one\n";
    assert(::fwrite(first, 1, sizeof(first) - 1U, s_log_file) == sizeof(first) - 1U);
    refresh_catalog(); // A periodic stat still sees the stale FAT directory size.
    assert(listed_size(active_name) == 0);
    request_page(3, active_name, 0);
    assert_page(3, first, sizeof(first) - 1U, sizeof(first) - 1U);
    assert(reader_opens == 4);
    assert(fsync_calls == 1);
    assert(listed_size(active_name) == sizeof(first) - 1U);

    const char second[] = "entry-two\n";
    assert(::fwrite(second, 1, sizeof(second) - 1U, s_log_file) == sizeof(second) - 1U);
    refresh_catalog();
    assert(listed_size(active_name) == sizeof(first) - 1U);
    request_page(4, active_name, sizeof(first) - 1U);
    assert_page(4, second, sizeof(second) - 1U,
                sizeof(first) + sizeof(second) - 2U);
    assert(fsync_calls == 2);
    assert(listed_size(active_name) == sizeof(first) + sizeof(second) - 2U);

    const char third[] = "flush-fail\n";
    assert(::fwrite(third, 1, sizeof(third) - 1U, s_log_file) == sizeof(third) - 1U);
    refresh_catalog();
    size_t previous_size = sizeof(first) + sizeof(second) - 2U;
    assert(listed_size(active_name) == previous_size);
    fail_flush = true;
    request_page(5, active_name, previous_size);
    assert_failed(5, "log sync failed");
    assert(fsync_calls == 2);
    assert(listed_size(active_name) == previous_size);
    assert(strcmp(last_status_error, "SD sync failed") == 0);
    fail_flush = false;

    fail_fsync = true;
    request_page(6, active_name, previous_size);
    assert_failed(6, "log sync failed");
    assert(fsync_calls == 3);
    assert(listed_size(active_name) == previous_size);
    fail_fsync = false;

    request_page(7, active_name, previous_size);
    assert_page(7, third, sizeof(third) - 1U,
                previous_size + sizeof(third) - 1U);
    assert(fsync_calls == 4);
    assert(listed_size(active_name) == previous_size + sizeof(third) - 1U);

    fail_read = true;
    read_attempted = false;
    request_page(8, active_name, 0);
    assert_failed(8, "log range read failed");

    fail_read = false;
    fail_psram_allocation = true;
    request_page(1, closed_name, 0);
    assert_failed(1, "log result PSRAM unavailable");
    unsigned allocations_before_empty_page = psram_allocations;
    request_page(1, closed_name, sizeof(closed_bytes) - 1U);
    assert(job(1).state == 2 && job(1).length == 0 && job(1).eof == 1);
    assert(psram_allocations == allocations_before_empty_page);
    fail_psram_allocation = false;

    std::string additional_captures[14];
    for (unsigned i = 0; i < 14; ++i) {
        char name[COFFEE_LOG_NAME_BYTES] = {};
        snprintf(name, sizeof(name), "capture-20261018T000%02uZ.jsonl", i);
        additional_captures[i] = log_directory + "/" + name;
        FILE *capture = ::fopen(additional_captures[i].c_str(), "wb");
        assert(capture != nullptr && ::fclose(capture) == 0);
    }
    refresh_catalog();
    assert(s_file_count == COFFEE_LOG_MAX_FILES);
    assert(s_capture_file_count == COFFEE_LOG_CAPTURE_MAX_FILES);
    assert(catalog_contains(resource_name));
    assert(catalog_contains(previous_resource_name));

    const char extra_capture[] = "capture-20261016T000000Z.jsonl";
    FILE *extra = ::fopen((log_directory + "/" + extra_capture).c_str(), "wb");
    assert(extra != nullptr && ::fclose(extra) == 0);
    refresh_catalog();
    assert(s_capture_file_count == COFFEE_LOG_CAPTURE_MAX_FILES + 1U &&
           s_status.resource_history_files == 2);
    assert(remove_oldest_log_file());
    assert(::access((log_directory + "/" + extra_capture).c_str(), F_OK) != 0);
    refresh_catalog();
    assert(s_file_count == COFFEE_LOG_MAX_FILES);
    assert(s_capture_file_count == COFFEE_LOG_CAPTURE_MAX_FILES);
    assert(::access((log_directory + "/" + resource_name).c_str(), F_OK) == 0);
    assert(::access((log_directory + "/" + previous_resource_name).c_str(), F_OK) == 0);
    assert(s_status.resource_history_total_bytes ==
           2U * (sizeof(resource_bytes) - 1U));

    assert(::fclose(s_log_file) == 0);
    s_log_file = nullptr;
    assert(::unlink(active_path.c_str()) == 0);
    ::unlink(closed_path.c_str());
    assert(::unlink((log_directory + "/" + resource_name).c_str()) == 0);
    assert(::unlink((log_directory + "/" + previous_resource_name).c_str()) == 0);
    for (const std::string &capture : additional_captures)
        assert(::unlink(capture.c_str()) == 0);
    assert(::rmdir(log_directory.c_str()) == 0);
    for (auto &slot : s_jobs) {
        if (slot.bytes != nullptr) heap_caps_free(slot.bytes);
    }
    puts("PASS active log read barrier, incremental ranges, and failed receipts");
}
