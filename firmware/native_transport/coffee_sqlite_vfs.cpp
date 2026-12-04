#include "coffee_text.h"
#include "coffee_sqlite_vfs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <sys/time.h>

#if defined(ESP_PLATFORM)
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

namespace {

enum : int { kRoleOther = 0, kRoleMain = 1, kRoleJournal = 2 };
constexpr size_t kPathBytes = 512;

struct CoffeeFile {
    sqlite3_file base;
    int fd;
    int role;
    int lock_level;
};

sqlite3_vfs s_vfs = {};
bool s_registered = false;
bool s_main_open = false;
char s_main_path[kPathBytes] = {};
char s_last_error[128] = {};
bool s_error_scope_active = false;
bool s_error_scope_recorded = false;

#ifdef COFFEE_SQLITE_VFS_TESTING
int s_fail_sequence[2] = {};
unsigned s_fail_count = 0;
unsigned s_fail_index = 0;
unsigned s_fail_consumed = 0;
size_t s_test_read_bytes = 0;
coffee_sqlite_vfs_test_io_stats_t s_test_io_stats = {};

bool inject_failure(int operation) {
    if (s_fail_index >= s_fail_count ||
        s_fail_sequence[s_fail_index] != operation) return false;
    ++s_fail_index;
    ++s_fail_consumed;
    return true;
}
#endif

bool can_remember_error() {
    return !s_error_scope_active || !s_error_scope_recorded;
}

void mark_error_recorded() {
    if (s_error_scope_active) s_error_scope_recorded = true;
}

char role_code(const CoffeeFile *file) {
    if (file == nullptr) return '?';
    if (file->role == kRoleMain) return 'M';
    if (file->role == kRoleJournal) return 'J';
    return 'O';
}

void remember_error(const char *operation, int error_number) {
    if (!can_remember_error()) return;
    {
        coffee_text_t output_text = coffee_text_begin(s_last_error, sizeof(s_last_error));
        coffee_text_append(&output_text, operation);
        coffee_text_append(&output_text, ": errno ");
        coffee_text_signed(&output_text, error_number);
    }
    mark_error_recorded();
}

void remember_file_error(const char *operation, const CoffeeFile *file,
                         sqlite3_int64 offset, int amount,
                         int error_number) {
    if (!can_remember_error()) return;
    if (amount >= 0) {
        {
            coffee_text_t output_text = coffee_text_begin(s_last_error, sizeof(s_last_error));
            coffee_text_append(&output_text, operation);
            coffee_text_append(&output_text, " fd");
            coffee_text_signed(&output_text, file == nullptr ? -1 : file->fd);
            coffee_text_append(&output_text, " r");
            coffee_text_character(&output_text, role_code(file));
            coffee_text_append(&output_text, " off");
            coffee_text_signed(&output_text, static_cast<long long>(offset));
            coffee_text_append(&output_text, " n");
            coffee_text_signed(&output_text, amount);
            coffee_text_append(&output_text, " e");
            coffee_text_signed(&output_text, error_number);
        }
    } else {
        {
            coffee_text_t output_text = coffee_text_begin(s_last_error, sizeof(s_last_error));
            coffee_text_append(&output_text, operation);
            coffee_text_append(&output_text, " fd");
            coffee_text_signed(&output_text, file == nullptr ? -1 : file->fd);
            coffee_text_append(&output_text, " r");
            coffee_text_character(&output_text, role_code(file));
            coffee_text_append(&output_text, " e");
            coffee_text_signed(&output_text, error_number);
        }
    }
    mark_error_recorded();
}

int file_close(sqlite3_file *base) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    int result = SQLITE_OK;
    bool injected_close = false;
#ifdef COFFEE_SQLITE_VFS_TESTING
    injected_close = inject_failure(COFFEE_SQLITE_VFS_FAIL_CLOSE);
#endif
    if (file->fd >= 0 && close(file->fd) != 0) {
        remember_file_error("close", file, -1, -1, errno);
        result = SQLITE_IOERR_CLOSE;
    } else if (injected_close) {
        remember_file_error("injected-close", file, -1, -1, EIO);
        result = SQLITE_IOERR_CLOSE;
    }
    file->fd = -1;
    if (file->role == kRoleMain) {
        s_main_open = false;
        s_main_path[0] = '\0';
    }
    file->role = kRoleOther;
    file->lock_level = SQLITE_LOCK_NONE;
    file->base.pMethods = nullptr;
    return result;
}

int file_read(sqlite3_file *base, void *buffer, int amount,
              sqlite3_int64 offset) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
#ifdef COFFEE_SQLITE_VFS_TESTING
    if (amount > 0) {
        s_test_read_bytes += static_cast<size_t>(amount);
        ++s_test_io_stats.read_calls;
        s_test_io_stats.read_bytes += static_cast<uint64_t>(amount);
    }
    if (inject_failure(COFFEE_SQLITE_VFS_FAIL_READ)) {
        remember_file_error("injected-read", file, offset, amount, EIO);
        memset(buffer, 0, static_cast<size_t>(amount));
        return SQLITE_IOERR_READ;
    }
    if (inject_failure(COFFEE_SQLITE_VFS_FAIL_SEEK)) {
        remember_file_error("injected-seek-r", file, offset, amount, EIO);
        memset(buffer, 0, static_cast<size_t>(amount));
        return SQLITE_IOERR_SEEK;
    }
#endif
    if (offset < 0) {
        remember_file_error("seek-r", file, offset, amount, EINVAL);
        memset(buffer, 0, static_cast<size_t>(amount));
        return SQLITE_IOERR_SEEK;
    }
    if (lseek(file->fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
        remember_file_error("seek-r", file, offset, amount, errno);
        memset(buffer, 0, static_cast<size_t>(amount));
        return SQLITE_IOERR_SEEK;
    }
    int done = 0;
    while (done < amount) {
        ssize_t count = read(file->fd,
                             static_cast<unsigned char *>(buffer) + done,
                             static_cast<size_t>(amount - done));
        if (count > 0) {
            done += static_cast<int>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            remember_file_error("read", file, offset, amount, errno);
            memset(static_cast<unsigned char *>(buffer) + done, 0,
                   static_cast<size_t>(amount - done));
            return SQLITE_IOERR_READ;
        }
        memset(static_cast<unsigned char *>(buffer) + done, 0,
               static_cast<size_t>(amount - done));
        return SQLITE_IOERR_SHORT_READ;
    }
    return SQLITE_OK;
}

int file_write(sqlite3_file *base, const void *buffer, int amount,
               sqlite3_int64 offset) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
#ifdef COFFEE_SQLITE_VFS_TESTING
    ++s_test_io_stats.write_calls;
    if (amount > 0)
        s_test_io_stats.write_bytes += static_cast<uint64_t>(amount);
    if (inject_failure(COFFEE_SQLITE_VFS_FAIL_WRITE)) {
        remember_file_error("injected-write", file, offset, amount, EIO);
        return SQLITE_IOERR_WRITE;
    }
    if (inject_failure(COFFEE_SQLITE_VFS_FAIL_SEEK)) {
        remember_file_error("injected-seek-w", file, offset, amount, EIO);
        return SQLITE_IOERR_SEEK;
    }
#endif
    if (offset < 0) {
        remember_file_error("seek-w", file, offset, amount, EINVAL);
        return SQLITE_IOERR_SEEK;
    }
    if (lseek(file->fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
        remember_file_error("seek-w", file, offset, amount, errno);
        return SQLITE_IOERR_SEEK;
    }
    int done = 0;
    while (done < amount) {
        ssize_t count = write(file->fd,
                              static_cast<const unsigned char *>(buffer) + done,
                              static_cast<size_t>(amount - done));
        if (count > 0) {
            done += static_cast<int>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        remember_file_error("write", file, offset, amount,
                            count == 0 ? EIO : errno);
        return SQLITE_IOERR_WRITE;
    }
    return SQLITE_OK;
}

int file_truncate(sqlite3_file *base, sqlite3_int64 size) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
#ifdef COFFEE_SQLITE_VFS_TESTING
    ++s_test_io_stats.truncate_calls;
    if (inject_failure(COFFEE_SQLITE_VFS_FAIL_TRUNCATE)) {
        remember_file_error("injected-truncate", file, size, -1, EIO);
        return SQLITE_IOERR_TRUNCATE;
    }
#endif
    if (size < 0) {
        remember_file_error("truncate", file, size, -1, EINVAL);
        return SQLITE_IOERR_TRUNCATE;
    }
    if (ftruncate(file->fd, static_cast<off_t>(size)) != 0) {
        remember_file_error("truncate", file, size, -1, errno);
        return SQLITE_IOERR_TRUNCATE;
    }
    return SQLITE_OK;
}

int file_sync(sqlite3_file *base, int) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
#ifdef COFFEE_SQLITE_VFS_TESTING
    ++s_test_io_stats.sync_calls;
    if (inject_failure(COFFEE_SQLITE_VFS_FAIL_SYNC)) {
        remember_file_error("injected-sync", file, -1, -1, EIO);
        return SQLITE_IOERR_FSYNC;
    }
#endif
    int result;
    do {
        result = fsync(file->fd);
    } while (result != 0 && errno == EINTR);
    if (result != 0) {
        remember_file_error("sync", file, -1, -1, errno);
        return SQLITE_IOERR_FSYNC;
    }
    return SQLITE_OK;
}

int file_size(sqlite3_file *base, sqlite3_int64 *size) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    struct stat info = {};
    if (fstat(file->fd, &info) != 0) {
        remember_file_error("stat", file, -1, -1, errno);
        return SQLITE_IOERR_FSTAT;
    }
    if (info.st_size < 0) {
        remember_file_error("stat", file, -1, -1, EIO);
        return SQLITE_IOERR_FSTAT;
    }
    *size = static_cast<sqlite3_int64>(info.st_size);
    return SQLITE_OK;
}

int file_lock(sqlite3_file *base, int requested) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    if (file->role != kRoleMain || requested < SQLITE_LOCK_SHARED ||
        requested > SQLITE_LOCK_EXCLUSIVE) {
        return SQLITE_IOERR_LOCK;
    }
    if (requested > file->lock_level) file->lock_level = requested;
    return SQLITE_OK;
}

int file_unlock(sqlite3_file *base, int requested) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    if (file->role != kRoleMain || requested < SQLITE_LOCK_NONE ||
        requested > SQLITE_LOCK_SHARED) {
        return SQLITE_IOERR_UNLOCK;
    }
    if (requested < file->lock_level) file->lock_level = requested;
    return SQLITE_OK;
}

int file_check_reserved(sqlite3_file *base, int *reserved) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    *reserved = file->lock_level >= SQLITE_LOCK_RESERVED ? 1 : 0;
    return SQLITE_OK;
}

int file_control(sqlite3_file *base, int operation, void *argument) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    if (operation == SQLITE_FCNTL_LOCKSTATE && argument != nullptr) {
        *static_cast<int *>(argument) = file->lock_level;
        return SQLITE_OK;
    }
    return SQLITE_NOTFOUND;
}

int file_sector_size(sqlite3_file *) { return 512; }
int file_device_characteristics(sqlite3_file *) { return 0; }
int file_fetch(sqlite3_file *, sqlite3_int64, int, void **mapped) {
    *mapped = nullptr;
    return SQLITE_OK;
}
int file_unfetch(sqlite3_file *, sqlite3_int64, void *) { return SQLITE_OK; }

const sqlite3_io_methods kIoMethods = {
    3,
    file_close,
    file_read,
    file_write,
    file_truncate,
    file_sync,
    file_size,
    file_lock,
    file_unlock,
    file_check_reserved,
    file_control,
    file_sector_size,
    file_device_characteristics,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    file_fetch,
    file_unfetch,
};

bool copy_path(const char *source, char *destination, size_t capacity) {
    if (source == nullptr || source[0] == '\0') return false;
    size_t length = strlen(source);
    if (length >= capacity) return false;
    memcpy(destination, source, length + 1);
    return true;
}

int vfs_open(sqlite3_vfs *, sqlite3_filename name, sqlite3_file *base,
             int flags, int *out_flags) {
    CoffeeFile *file = reinterpret_cast<CoffeeFile *>(base);
    memset(file, 0, sizeof(*file));
    file->fd = -1;
    file->role = kRoleOther;
    file->lock_level = SQLITE_LOCK_NONE;
    const bool main_db = (flags & SQLITE_OPEN_MAIN_DB) != 0;
    const bool main_journal = (flags & SQLITE_OPEN_MAIN_JOURNAL) != 0;
    char path[kPathBytes] = {};
    if (name == nullptr || !copy_path(name, path, sizeof(path))) {
        remember_error("invalid open path", EINVAL);
        return SQLITE_CANTOPEN;
    }
    if (main_db) {
        if (s_main_open) {
            remember_error("second database owner", EBUSY);
            return SQLITE_CANTOPEN;
        }
        if (!copy_path(path, s_main_path, sizeof(s_main_path))) {
            remember_error("database path too long", ENAMETOOLONG);
            return SQLITE_CANTOPEN;
        }
        s_main_open = true;
        file->role = kRoleMain;
    } else if (main_journal) {
        char expected[kPathBytes] = {};
        const size_t path_length = strlen(s_main_path);
        if (!s_main_open || path_length + sizeof("-journal") > sizeof(expected)) {
            remember_error("journal without database owner", EBUSY);
            return SQLITE_CANTOPEN;
        }
        memcpy(expected, s_main_path, path_length);
        memcpy(expected + path_length, "-journal", sizeof("-journal"));
        if (strcmp(expected, path) != 0) {
            remember_error("foreign journal path", EBUSY);
            return SQLITE_CANTOPEN;
        }
        file->role = kRoleJournal;
    } else {
        remember_error("unsupported temporary file", EINVAL);
        return SQLITE_CANTOPEN;
    }

    int open_flags = (flags & SQLITE_OPEN_READONLY) != 0 ? O_RDONLY : O_RDWR;
    if ((flags & SQLITE_OPEN_CREATE) != 0) open_flags |= O_CREAT;
#ifdef O_BINARY
    open_flags |= O_BINARY;
#endif
    file->fd = open(path, open_flags, 0660);
    if (file->fd < 0) {
        remember_error("open", errno);
        if (file->role == kRoleMain) {
            s_main_open = false;
            s_main_path[0] = '\0';
        }
        file->role = kRoleOther;
        return SQLITE_CANTOPEN;
    }
    file->base.pMethods = &kIoMethods;
    if (out_flags != nullptr) *out_flags = flags;
    return SQLITE_OK;
}

int sync_parent_directory(const char *path) {
    char parent[kPathBytes] = {};
    if (!copy_path(path, parent, sizeof(parent))) return SQLITE_IOERR_DIR_FSYNC;
    char *slash = strrchr(parent, '/');
    if (slash == nullptr) {
        strcpy(parent, ".");
    } else if (slash == parent) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    int fd = open(parent, O_RDONLY);
    if (fd < 0) {
        remember_error("open parent directory", errno);
        return SQLITE_IOERR_DIR_FSYNC;
    }
    int result;
#ifdef COFFEE_SQLITE_VFS_TESTING
    ++s_test_io_stats.directory_sync_calls;
#endif
    do {
        result = fsync(fd);
    } while (result != 0 && errno == EINTR);
    int saved = errno;
    if (close(fd) != 0 && result == 0) {
        saved = errno;
        result = -1;
    }
    if (result != 0) {
        remember_error("sync parent directory", saved);
        return SQLITE_IOERR_DIR_FSYNC;
    }
    return SQLITE_OK;
}

int vfs_delete(sqlite3_vfs *, const char *name, int sync_directory) {
    if (name == nullptr || unlink(name) != 0) {
        if (errno == ENOENT) return SQLITE_OK;
        remember_error("delete", errno);
        return SQLITE_IOERR_DELETE;
    }
    return sync_directory ? sync_parent_directory(name) : SQLITE_OK;
}

int vfs_access(sqlite3_vfs *, const char *name, int flags, int *exists) {
    if (name == nullptr || exists == nullptr) return SQLITE_IOERR_ACCESS;
    if (flags == SQLITE_ACCESS_EXISTS) {
        struct stat info = {};
        if (stat(name, &info) == 0) {
            *exists = 1;
            return SQLITE_OK;
        }
        if (errno == ENOENT || errno == ENOTDIR) {
            *exists = 0;
            return SQLITE_OK;
        }
        remember_error("access stat", errno);
        return SQLITE_IOERR_ACCESS;
    }
    if (flags == SQLITE_ACCESS_READWRITE) {
        *exists = access(name, R_OK | W_OK) == 0 ? 1 : 0;
        return SQLITE_OK;
    }
    *exists = access(name, R_OK) == 0 ? 1 : 0;
    return SQLITE_OK;
}

int vfs_full_path(sqlite3_vfs *, const char *name, int capacity,
                  char *output) {
    if (name == nullptr || capacity <= 0 || output == nullptr) {
        return SQLITE_CANTOPEN;
    }
    if (name[0] == '/') {
        size_t length = strlen(name);
        if (length >= static_cast<size_t>(capacity)) return SQLITE_CANTOPEN;
        memcpy(output, name, length + 1);
        return SQLITE_OK;
    }
    char cwd[kPathBytes] = {};
    if (getcwd(cwd, sizeof(cwd)) == nullptr) {
        remember_error("get current directory", errno);
        return SQLITE_CANTOPEN;
    }
    size_t written = coffee_text_join(output, static_cast<size_t>(capacity),
                                       cwd, "/", name);
    return written < static_cast<size_t>(capacity) ? SQLITE_OK : SQLITE_CANTOPEN;
}

void *vfs_dl_open(sqlite3_vfs *, const char *) { return nullptr; }
void vfs_dl_error(sqlite3_vfs *, int capacity, char *message) {
    if (capacity > 0) message[0] = '\0';
}
void (*vfs_dl_sym(sqlite3_vfs *, void *, const char *))(void) { return nullptr; }
void vfs_dl_close(sqlite3_vfs *, void *) {}

int vfs_randomness(sqlite3_vfs *, int amount, char *output) {
#if defined(ESP_PLATFORM)
    esp_fill_random(output, static_cast<size_t>(amount));
    return amount;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return 0;
    int done = 0;
    while (done < amount) {
        ssize_t count = read(fd, output + done,
                             static_cast<size_t>(amount - done));
        if (count > 0) {
            done += static_cast<int>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        break;
    }
    close(fd);
    return done;
#endif
}

int vfs_sleep(sqlite3_vfs *, int microseconds) {
#if defined(ESP_PLATFORM)
    if (microseconds <= 0) return 0;
    const int64_t requested_ticks =
        (static_cast<int64_t>(microseconds) * configTICK_RATE_HZ + 999999) /
        1000000;
    // vTaskDelay() is relative to the next tick; one extra tick preserves
    // SQLite's minimum-sleep contract even when called just before a tick.
    const int64_t delay_ticks = requested_ticks + 1;
    vTaskDelay(static_cast<TickType_t>(delay_ticks));
    // Report a conservative whole-microsecond lower bound on that delay.
    const int64_t minimum_sleep_us =
        ((delay_ticks - 1) * 1000000) / configTICK_RATE_HZ;
    return minimum_sleep_us > INT_MAX ? INT_MAX :
        static_cast<int>(minimum_sleep_us);
#else
    struct timespec delay = {microseconds / 1000000,
                             (microseconds % 1000000) * 1000L};
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
    return microseconds;
#endif
}

int vfs_current_time(sqlite3_vfs *, double *julian_day) {
    struct timeval now = {};
    if (gettimeofday(&now, nullptr) != 0) {
        remember_error("get time", errno);
        return SQLITE_ERROR;
    }
    *julian_day = 2440587.5 +
        (static_cast<double>(now.tv_sec) + now.tv_usec / 1000000.0) / 86400.0;
    return SQLITE_OK;
}

int vfs_current_time_i64(sqlite3_vfs *, sqlite3_int64 *julian_milliseconds) {
    struct timeval now = {};
    if (gettimeofday(&now, nullptr) != 0) {
        remember_error("get time", errno);
        return SQLITE_ERROR;
    }
    *julian_milliseconds = static_cast<sqlite3_int64>(210866760000000LL) +
        static_cast<sqlite3_int64>(now.tv_sec) * 1000 + now.tv_usec / 1000;
    return SQLITE_OK;
}

int vfs_last_error(sqlite3_vfs *, int capacity, char *message) {
    if (capacity <= 0 || message == nullptr) return 0;
    size_t length = strlen(s_last_error);
    if (length >= static_cast<size_t>(capacity)) length = capacity - 1;
    memcpy(message, s_last_error, length);
    message[length] = '\0';
    return static_cast<int>(length);
}

}  // namespace

extern "C" int coffee_sqlite_vfs_copy_last_error(char *destination,
                                                     size_t capacity) {
    if (destination == nullptr || capacity == 0) return -1;
    size_t length = strlen(s_last_error);
    if (length >= capacity) length = capacity - 1;
    memcpy(destination, s_last_error, length);
    destination[length] = '\0';
    return static_cast<int>(length);
}

extern "C" void coffee_sqlite_vfs_error_scope_begin(void) {
    s_last_error[0] = '\0';
    s_error_scope_recorded = false;
    s_error_scope_active = true;
}

extern "C" void coffee_sqlite_vfs_error_scope_end(void) {
    s_error_scope_active = false;
    s_error_scope_recorded = false;
}

extern "C" int coffee_sqlite_vfs_register(void) {
    if (s_registered) return SQLITE_OK;
    s_vfs.iVersion = 2;
    s_vfs.szOsFile = sizeof(CoffeeFile);
    s_vfs.mxPathname = kPathBytes - 1;
    s_vfs.zName = "coffee";
    s_vfs.xOpen = vfs_open;
    s_vfs.xDelete = vfs_delete;
    s_vfs.xAccess = vfs_access;
    s_vfs.xFullPathname = vfs_full_path;
    s_vfs.xDlOpen = vfs_dl_open;
    s_vfs.xDlError = vfs_dl_error;
    s_vfs.xDlSym = vfs_dl_sym;
    s_vfs.xDlClose = vfs_dl_close;
    s_vfs.xRandomness = vfs_randomness;
    s_vfs.xSleep = vfs_sleep;
    s_vfs.xCurrentTime = vfs_current_time;
    s_vfs.xGetLastError = vfs_last_error;
    s_vfs.xCurrentTimeInt64 = vfs_current_time_i64;
    int result = sqlite3_vfs_register(&s_vfs, 1);
    if (result == SQLITE_OK) s_registered = true;
    return result;
}

extern "C" int sqlite3_os_init(void) {
    return coffee_sqlite_vfs_register();
}

extern "C" int sqlite3_os_end(void) {
    if (!s_registered) return SQLITE_OK;
    int result = sqlite3_vfs_unregister(&s_vfs);
    if (result == SQLITE_OK) s_registered = false;
    return result;
}

#ifdef COFFEE_SQLITE_VFS_TESTING
extern "C" void coffee_sqlite_vfs_fail_next(int operation) {
    s_fail_sequence[0] = operation;
    s_fail_count = 1;
    s_fail_index = 0;
    s_fail_consumed = 0;
}

extern "C" void coffee_sqlite_vfs_fail_sequence(int first, int second) {
    s_fail_sequence[0] = first;
    s_fail_sequence[1] = second;
    s_fail_count = 2;
    s_fail_index = 0;
    s_fail_consumed = 0;
}

extern "C" unsigned coffee_sqlite_vfs_test_failures_consumed(void) {
    return s_fail_consumed;
}

extern "C" size_t coffee_sqlite_vfs_test_take_read_bytes(void) {
    const size_t bytes = s_test_read_bytes;
    s_test_read_bytes = 0;
    return bytes;
}

extern "C" void coffee_sqlite_vfs_test_reset_io_stats(void) {
    memset(&s_test_io_stats, 0, sizeof(s_test_io_stats));
}

extern "C" void coffee_sqlite_vfs_test_get_io_stats(
    coffee_sqlite_vfs_test_io_stats_t *stats) {
    if (stats != nullptr) *stats = s_test_io_stats;
}
#endif
