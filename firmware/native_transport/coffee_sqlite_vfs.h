#ifndef COFFEE_SQLITE_VFS_H
#define COFFEE_SQLITE_VFS_H

#include <sqlite3.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int coffee_sqlite_vfs_register(void);
int coffee_sqlite_vfs_copy_last_error(char *destination, size_t capacity);
void coffee_sqlite_vfs_error_scope_begin(void);
void coffee_sqlite_vfs_error_scope_end(void);

#ifdef COFFEE_SQLITE_VFS_TESTING
enum {
    COFFEE_SQLITE_VFS_FAIL_NONE = 0,
    COFFEE_SQLITE_VFS_FAIL_READ = 1,
    COFFEE_SQLITE_VFS_FAIL_WRITE = 2,
    COFFEE_SQLITE_VFS_FAIL_TRUNCATE = 3,
    COFFEE_SQLITE_VFS_FAIL_SYNC = 4,
    COFFEE_SQLITE_VFS_FAIL_CLOSE = 5,
    COFFEE_SQLITE_VFS_FAIL_SEEK = 6,
};
void coffee_sqlite_vfs_fail_next(int operation);
void coffee_sqlite_vfs_fail_sequence(int first, int second);
unsigned coffee_sqlite_vfs_test_failures_consumed(void);
size_t coffee_sqlite_vfs_test_take_read_bytes(void);
typedef struct {
    uint64_t read_calls;
    uint64_t read_bytes;
    uint64_t write_calls;
    uint64_t write_bytes;
    uint64_t sync_calls;
    uint64_t directory_sync_calls;
    uint64_t truncate_calls;
} coffee_sqlite_vfs_test_io_stats_t;
void coffee_sqlite_vfs_test_reset_io_stats(void);
void coffee_sqlite_vfs_test_get_io_stats(
    coffee_sqlite_vfs_test_io_stats_t *stats);
#endif

#ifdef __cplusplus
}
#endif

#endif
