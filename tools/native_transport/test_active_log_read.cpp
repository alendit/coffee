// The production Rust writer, catalog and read queue see stale FAT
// directory sizes until the platform performs a successful sync.
#include "shot_storage.hpp"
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
constexpr size_t kJobSlots = 8;
static StorageFiles storage;
static FILE *s_log_file;
static char s_active_name[COFFEE_LOG_NAME_BYTES];
static uint32_t job_ids[kJobSlots];
static coffee_data_plane_status_t s_status;
static bool locked;
static coffee_log_request_t queued;
extern "C" bool coffee_log_start(void *);
extern "C" void coffee_log_close(void *);
extern "C" void coffee_log_scan(void *);
extern "C" bool coffee_log_prune_oldest();
extern "C" bool coffee_log_range(void *,void *,bool);
extern "C" bool coffee_log_available(){return true;}
extern "C" bool coffee_log_send(const coffee_log_request_t *req) {
    assert(!locked);
    if (queued.job_id) return false;
    queued=*req;
    return true;
}
extern "C" bool coffee_log_receive(coffee_log_request_t *out) {
    assert(!locked);
    if (!queued.job_id) return false;
    *out=queued;
    queued={};
    return true;
}
extern "C" void coffee_slot_lock(bool enter) {assert(locked != enter); locked=enter;}
extern "C" void coffee_storage_operation(const char *op) {assert(!locked && !strcmp(op,"log-range"));}
extern "C" bool coffee_record_wall(int64_t *seconds,int32_t *){*seconds=1709183043;return true;}
extern "C" const char *coffee_host_sd_path(const char *path){assert(!locked);return path;}
static void refresh_catalog(){
    coffee_log_scan(storage.bytes);
    coffee_slot_lock(true);
    coffee_log_snapshot_locked(&s_status);
    coffee_slot_lock(false);
}
static unsigned largest_allocation;
static bool fail_psram_allocation = false;
static unsigned psram_allocations = 0;

extern "C" void *coffee_slot_alloc(uint32_t bytes) {
    assert(!locked);
    if (bytes>largest_allocation) largest_allocation=bytes;
    ++psram_allocations;
    return fail_psram_allocation ? nullptr : malloc(bytes);
}
extern "C" void coffee_slot_free(void *memory) { assert(!locked); free(memory); }
#define portENTER_CRITICAL(lock) coffee_slot_lock(true)
#define portEXIT_CRITICAL(lock) coffee_slot_lock(false)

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

static int fixture_access(const char *,int);
#define access(path, mode) fixture_access(path, mode)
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

#include "resource_history.cpp"
// COFFEE_FUNCTIONS

#undef access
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

extern "C" void coffee_sd_error(const char *message) {
    snprintf(last_status_error, sizeof(last_status_error), "%s", message);
}

extern "C" uint64_t coffee_slot_clock() {
    static uint64_t clock = 0;
    return ++clock;
}

static std::string host_path(const char *virtual_path) {
    const char prefix[] = "/sd/coffee-logs/";
    assert(strncmp(virtual_path, prefix, sizeof(prefix) - 1U) == 0);
    return log_directory + "/" + (virtual_path + sizeof(prefix) - 1U);
}

static int fixture_access(const char *path,int mode) {
    return ::access(host_path(path).c_str(),mode);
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
    if (file && mode[0] == 'a') {
        s_log_file=file;
        snprintf(s_active_name,sizeof(s_active_name),"%s",path+sizeof(kLogDirectory));
    }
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

extern "C" int coffee_host_fflush(FILE *file) {return fixture_fflush(file);}
extern "C" int coffee_host_fsync(int fd) {return fixture_fsync(fd);}

static void request_page(uint32_t id, const char *name, uint32_t offset) {
    assert(id && id<=kJobSlots);
    job_ids[id-1]=coffee_data_plane_request_log_range(name,offset,COFFEE_LOG_PAGE_MAX);
    assert(job_ids[id-1] && coffee_log_range(storage.capture,storage.bytes,true));
}

static coffee_data_job_t job(uint32_t id) {
    coffee_data_job_t out;
    assert(coffee_data_plane_job(job_ids[id - 1U], &out));
    return out;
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
    const auto result = job(id);
    assert(result.state == 2);
    assert(result.length == length);
    assert(result.next_offset == next_offset);
    assert(result.eof == 1);
    assert(memcmp(result.bytes, bytes, length) == 0);
}

static void assert_failed(uint32_t id, const char *error) {
    const auto result = job(id);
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
    const std::string bad=log_directory+"/capture-20261014A100000Z.jsonl";
    FILE *invalid=::fopen(bad.c_str(),"wb");
    assert(invalid && !::fclose(invalid));
    assert(coffee_log_start(storage.capture));
    assert(strcmp(s_active_name, active_name) == 0);
    refresh_catalog();
    assert(!strcmp(s_status.active_path,active_name));
    assert(listed_size(active_name) == 0);
    assert(listed_size(closed_name) == sizeof(closed_bytes) - 1U);
    assert(s_status.log_files == 4);
    assert(s_status.log_total_bytes == sizeof(closed_bytes) - 1U);
    assert(s_status.resource_history_files == 2);
    assert(s_status.resource_history_total_bytes ==
           2U * (sizeof(resource_bytes) - 1U));
    assert(listed_size(resource_name) == sizeof(resource_bytes) - 1U);
    assert(listed_size(previous_resource_name) == sizeof(resource_bytes) - 1U);
    for (const char *name: {"../resource-history.jsonl","capture-20261014A100000Z.jsonl",
                             "capture-20261014T100000Z.txt","capture-20261014T100000Z/other.jsonl",
                             "capture-20261014T100000Z.jsonl"}) {
        assert(!coffee_data_plane_request_log_range(name,0,1));
    }
    char oversized[COFFEE_LOG_NAME_BYTES+1];
    memset(oversized,'x',sizeof(oversized)-1);
    oversized[COFFEE_LOG_NAME_BYTES]=0;
    assert(!coffee_data_plane_request_log_range(oversized,0,1));
    assert(!coffee_data_plane_request_log_range(active_name,0,0));
    assert(!coffee_data_plane_request_log_range(active_name,0,COFFEE_LOG_PAGE_MAX+1));
    job_ids[0]=coffee_data_plane_request_log_range(previous_resource_name,0,1);
    job_ids[1]=coffee_data_plane_request_log_range(active_name,0,1);
    assert_failed(2,"log request queue is full");
    assert(coffee_log_range(storage.capture,storage.bytes,false));
    assert_failed(1,"storage is unavailable");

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
    assert(s_status.log_files == COFFEE_LOG_MAX_FILES);
    assert(listed_size(resource_name) == sizeof(resource_bytes)-1);
    assert(listed_size(previous_resource_name) == sizeof(resource_bytes)-1);
    assert(truncate(closed_path.c_str(),COFFEE_LOG_PAGE_MAX+1)==0);
    request_page(1,closed_name,0);
    assert(largest_allocation==COFFEE_LOG_PAGE_MAX && !job(1).eof);
    assert(job(1).next_offset==COFFEE_LOG_PAGE_MAX);
    assert(!strcmp(job(1).file_name,closed_name));

    const char extra_capture[] = "capture-20261016T000000Z.jsonl";
    FILE *extra = ::fopen((log_directory + "/" + extra_capture).c_str(), "wb");
    assert(extra != nullptr && ::fclose(extra) == 0);
    refresh_catalog();
    assert(s_status.resource_history_files==2 && s_status.log_files==COFFEE_LOG_MAX_FILES);
    assert(!coffee_data_plane_request_log_range(extra_capture,0,1));
    assert(coffee_log_prune_oldest());
    assert(::access((log_directory + "/" + extra_capture).c_str(), F_OK) != 0);
    refresh_catalog();
    assert(s_status.log_files == COFFEE_LOG_MAX_FILES);
    assert(::access((log_directory + "/" + resource_name).c_str(), F_OK) == 0);
    assert(::access((log_directory + "/" + previous_resource_name).c_str(), F_OK) == 0);
    assert(s_status.resource_history_total_bytes ==
           2U * (sizeof(resource_bytes) - 1U));

    coffee_log_close(storage.capture);
    s_log_file = nullptr;
    assert(::unlink(active_path.c_str()) == 0);
    ::unlink(closed_path.c_str());
    assert(::unlink((log_directory + "/" + resource_name).c_str()) == 0);
    assert(::unlink((log_directory + "/" + previous_resource_name).c_str()) == 0);
    for (const std::string &capture : additional_captures)
        assert(::unlink(capture.c_str()) == 0);
    assert(!::unlink(bad.c_str()));
    // A restart in the same UTC second must not reopen an 8 MiB file.
    const std::string full=log_directory+"/capture-20240229T050403Z.jsonl";
    FILE *seed=::fopen(full.c_str(),"wb");
    assert(seed && !::fclose(seed) && !truncate(full.c_str(),8*1024*1024));
    assert(coffee_log_start(storage.capture));
    refresh_catalog();
    assert(!strcmp(s_status.active_path,"capture-20240229T050403Z-001.jsonl"));
    assert(listed_size("capture-20240229T050403Z.jsonl")==8*1024*1024);
    coffee_log_close(storage.capture);
    assert(!::unlink(full.c_str()));
    assert(!::unlink((log_directory+"/"+s_status.active_path).c_str()));
    assert(::rmdir(log_directory.c_str()) == 0);
    for (size_t i = 0; i < kJobSlots; ++i) coffee_job_fixture(2, 1);
    puts("PASS active log read barrier, incremental ranges, and failed receipts");
}
