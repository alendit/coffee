"""Inject first capture and SQLite failures through production diagnostics."""

from pathlib import Path
import shutil
import sys
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import read_native_source

from tools.stage_sqlite import stage


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"
SQLITE_STAGE = Path(tempfile.gettempdir()) / "coffee-sqlite-3.54.1"


def extract(source, first, following):
    start = source.index(first)
    end = source.index(following, start)
    return source[start:end]


def extract_function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for position in range(opening, len(source)):
        if source[position] == "{":
            depth += 1
        elif source[position] == "}":
            depth -= 1
            if depth == 0:
                return source[start:position + 1]
    raise AssertionError("unterminated production function: " + signature)


class StorageFailureDiagnosticTests(unittest.TestCase):
    def test_first_capture_and_sqlite_failures_are_retained(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(c_compiler)
        sqlite_dir = stage(SQLITE_STAGE)
        source = read_native_source("data_plane.cpp")
        diagnostics = extract(source, "struct StorageFailureContext {",
                              "void storage_stage_error(")
        snapshot = extract_function(source,
            'extern "C" __attribute__((noinline)) bool\n'
            "coffee_data_plane_storage_failure_diagnostics(")
        shot_failure = extract_function(source, 'extern "C" void coffee_storage_failure(')
        harness = r'''#include "data_plane.h"
#include "shot_store.h"
#include "coffee_sqlite_vfs.h"
#include <sqlite3.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int esp_err_t;
#define ESP_OK 0
struct FakeQueue { uint32_t depth; };
typedef FakeQueue *QueueHandle_t;
static int s_lock;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
coffee_data_plane_status_t s_status = {};
coffee_capture_storage_failure_t s_first_capture_failure = {};
coffee_shot_store_storage_failure_t s_first_shot_store_failure = {};
#include "shot_storage.hpp"
ShotStorage storage = {};
QueueHandle_t s_shot_event_queue = nullptr;
static FakeQueue s_queue = {4};
static uint32_t s_capture_depth = 9;
static uint32_t s_capture_high_water = 32;
static uint32_t s_capture_dropped = 77;
static uint32_t s_sd_info_calls = 0;
static uint64_t s_clock_us = 100000;
static int s_write_errno = ENOSPC;
static size_t s_write_count = 7;
static bool s_stream_error = true;
static bool s_write_fails = true;
static char line[1536];
static char log_directory[]="/tmp/coffee-log-diagnostics-XXXXXX";
static char path_to_log[128];
extern "C" bool coffee_log_start(void *);
extern "C" void coffee_log_close(void *);
extern "C" bool coffee_log_capture(void *,void *,void *,bool);
static bool capture(bool mounted) {
    return coffee_log_capture(storage.files.capture, storage.files.bytes, line, mounted);
}
extern "C" const char *coffee_host_sd_path(const char *path) {
    if (!strcmp(path,"/sd/coffee-logs")) return log_directory;
    snprintf(path_to_log,sizeof(path_to_log),"%s/%s",log_directory,strrchr(path,'/')+1);
    return path_to_log;
}
extern "C" int coffee_host_fflush(FILE *file) {return fflush(file);}
extern "C" int coffee_host_fsync(int fd) {return fsync(fd);}
extern "C" void coffee_slot_lock(bool enter) {
    if (enter) portENTER_CRITICAL(&s_lock);
    else portEXIT_CRITICAL(&s_lock);
}
extern "C" bool coffee_record_wall(int64_t *seconds,int32_t *){*seconds=1709183043;return true;}
extern "C" void coffee_sd_error(const char *error){assert(!strcmp(error,"capture log write failed"));}
extern "C" void coffee_log_identity(char *,char *,char *,char *){}
extern "C" void coffee_uart_storage_queue_snapshot(uint32_t *depth,
        uint32_t *high_water, uint32_t *dropped) {
    if (depth) *depth = s_capture_depth;
    if (high_water) *high_water = s_capture_high_water;
    if (dropped) *dropped = s_capture_dropped;
}
static uint32_t uxQueueMessagesWaiting(QueueHandle_t queue) {
    return queue == nullptr ? 0 : queue->depth;
}
static int esp_vfs_fat_info(const char *, uint64_t *total, uint64_t *free) {
    ++s_sd_info_calls;
    *total = 32000000000ULL;
    *free = 48000ULL;
    return ESP_OK;
}
static uint64_t now_us() { s_clock_us += 100; return s_clock_us; }
extern "C" uint64_t coffee_slot_clock(){return now_us();}
static size_t diagnostic_fwrite(const void *, size_t, size_t count, FILE *) {
    if (s_write_fails) {
        errno = s_write_errno;
        return s_write_count < count ? s_write_count : count - 1;
    }
    return count;
}
static int diagnostic_ferror(FILE *) { return s_stream_error ? 1 : 0; }
''' + diagnostics + snapshot + r'''
#define fwrite diagnostic_fwrite
#define ferror diagnostic_ferror
#include "resource_history.cpp"
#undef fwrite
#undef ferror
extern "C" bool coffee_uart_storage_pop(coffee_capture_record_t *record) {
    *record = {};
    record->length=1;
    return true;
}
extern "C" void coffee_storage_operation(const char *operation) {
    assert(!strcmp(operation, "capture-write"));
}
''' + shot_failure + r'''

int main() {
    static_assert(sizeof(coffee_capture_storage_failure_t) +
                  sizeof(coffee_shot_store_storage_failure_t) <= 256,
                  "diagnostic records must stay within their bounded snapshot budget");
    assert(mkdtemp(log_directory) && coffee_log_start(storage.files.capture));
    s_status.shot_queue_dropped = 7;
    s_status.shot_queue_high_water = 6;
    s_shot_event_queue = &s_queue;
    assert(capture(false) && !s_first_capture_failure.valid);
    assert(capture(true));
    coffee_storage_failure_diagnostics_t snapshot_copy = {};
    assert(coffee_data_plane_storage_failure_diagnostics(&snapshot_copy));
    const coffee_capture_storage_failure_t first_capture =
        snapshot_copy.first_capture_failure;
    assert(first_capture.valid && first_capture.error_number == ENOSPC);
    assert(first_capture.stream_error == 1);
    assert(first_capture.bytes_written == 7 && first_capture.bytes_requested == strlen(line) && strlen(line)>7);
    assert(first_capture.failed_latency_us == 100);
    assert(strcmp(first_capture.path, "capture-20240229T050403Z.jsonl") == 0);
    assert(first_capture.capture_queue_depth == 9);
    assert(first_capture.capture_queue_high_water == 32);
    assert(first_capture.capture_queue_dropped == 77);
    assert(first_capture.shot_queue_depth == 4);
    assert(first_capture.shot_queue_high_water == 6);
    assert(first_capture.shot_queue_dropped == 7);
    assert(first_capture.sd_info_valid && first_capture.sd_total_bytes == 32000000000ULL);
    assert(first_capture.sd_free_bytes == 48000ULL && s_sd_info_calls == 1);

    s_write_errno = EIO;
    s_write_count = 3;
    assert(capture(true));
    assert(s_first_capture_failure.error_number == ENOSPC);
    assert(s_first_capture_failure.bytes_written == 7);
    assert(s_sd_info_calls == 1);
    s_write_fails = false;
    s_stream_error = false;
    assert(capture(true));
    coffee_log_snapshot_locked(&s_status);
    assert(s_status.log_total_bytes == first_capture.bytes_requested);
    assert(!strcmp(first_capture.path,s_status.active_path));
    coffee_log_close(storage.files.capture);
    assert(!unlink(path_to_log) && !rmdir(log_directory));
    assert(s_status.last_write_us == 100);
    assert(s_first_capture_failure.error_number == ENOSPC);
    assert(s_sd_info_calls == 1);

    char directory[] = "/tmp/coffee-first-sqlite-error-XXXXXX";
    assert(mkdtemp(directory) != nullptr);
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    assert(coffee_shot_store_open(&storage.db, path) == SQLITE_OK);
    auto *db = static_cast<sqlite3 *>(coffee_shot_store_test_db(&storage.db));
    assert(db);
    assert(sqlite3_exec(db, "CREATE TABLE t(value)", nullptr, nullptr,
                        nullptr) == SQLITE_OK);
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_WRITE);
    const int rc = sqlite3_exec(db, "INSERT INTO t VALUES(1)", nullptr,
                                 nullptr, nullptr);
    assert((rc & 0xff) == SQLITE_IOERR);
    coffee_storage_failure(&storage.db, rc);
    assert(coffee_data_plane_storage_failure_diagnostics(&snapshot_copy));
    const coffee_shot_store_storage_failure_t first_sqlite =
        snapshot_copy.first_shot_store_failure;
    assert(first_sqlite.valid && first_sqlite.result_code == (uint32_t)rc);
    assert(first_sqlite.extended_result_code ==
           (uint32_t)sqlite3_extended_errcode(db));
    assert(first_sqlite.vfs_error_valid);
    assert(strstr(first_sqlite.vfs_error, "injected-write fd") ==
           first_sqlite.vfs_error);
    assert(strstr(first_sqlite.vfs_error, " off") != nullptr);
    assert(strstr(first_sqlite.vfs_error, " n") != nullptr);
    assert(strstr(first_sqlite.vfs_error, " e5") != nullptr);
    assert(strlen(first_sqlite.vfs_error) < sizeof(first_sqlite.vfs_error));
    assert(first_sqlite.capture_queue_depth == 9 && first_sqlite.shot_queue_depth == 4);
    assert(first_sqlite.sd_info_valid && first_sqlite.sd_free_bytes == 48000ULL);

    const uint32_t original_result = first_sqlite.result_code;
    const uint64_t original_time = first_sqlite.occurred_monotonic_us;
    record_first_shot_store_failure(SQLITE_FULL, SQLITE_FULL);
    assert(s_first_shot_store_failure.result_code == original_result);
    assert(s_first_shot_store_failure.occurred_monotonic_us == original_time);
    assert(s_sd_info_calls == 2);
    s_first_shot_store_failure = {};
    record_first_shot_store_failure(SQLITE_FULL, SQLITE_FULL);
    assert(s_first_shot_store_failure.valid);
    assert(s_first_shot_store_failure.result_code == SQLITE_FULL);
    assert(!s_first_shot_store_failure.vfs_error_valid);
    assert(s_sd_info_calls == 3);
    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    puts("PASS first capture and SQLite failures retained; success path unchanged");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-storage-diag-",
                                         dir="/tmp") as work:
            work = Path(work)
            source_file = work / "test-storage-diagnostics.cpp"
            sqlite_object = work / "sqlite3.o"
            executable = work / "test-storage-diagnostics"
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                c_compiler, "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                "-I", str(sqlite_dir), "-c",
                str(NATIVE / "coffee_sqlite3.c"), "-o", str(sqlite_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            built = subprocess.run([
                compiler, "-std=c++11", "-D_POSIX_C_SOURCE=200809L",
                "-D_DARWIN_C_SOURCE=1", "-DCOFFEE_SQLITE_VFS_TESTING=1",
                "-Wall", "-Wextra", "-Werror", "-I", str(sqlite_dir),
                "-I", str(NATIVE), str(source_file),
                str(NATIVE / "coffee_sqlite_vfs.cpp"), str(sqlite_object),
                str(NATIVE / "shot_store.cpp"), ("-Wl,-dead_strip" if sys.platform=="darwin" else "-Wl,--gc-sections"),
                *rust_link_args(feature="logs-host,sqlite-host"),
                "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn(
                "PASS first capture and SQLite failures retained; success path unchanged",
                result.stdout)

    def test_diagnostics_use_only_explicit_health_snapshot_path(self):
        uart = read_native_source((NATIVE / "coffee_uart.c"))
        connection = (ROOT / "firmware" / "connection.py").read_text(
            encoding="utf-8")
        config_routes = (ROOT / "firmware" / "connection_routes_config.py").read_text(
            encoding="utf-8")
        transport = (ROOT / "firmware" / "native_transport_profile.py").read_text(
            encoding="utf-8")
        connection_state = (ROOT / "firmware" / "connection_state.py").read_text(
            encoding="utf-8")
        header = (NATIVE / "data_plane.h").read_text(encoding="utf-8")
        data_status = extract(uart, "static mp_obj_t coffee_uart_data_status(void)",
                              "static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_data_status_obj")
        live_status = extract(uart, "static mp_obj_t coffee_uart_live_data_status(void)",
                              "static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_live_data_status_obj")
        diagnostic_status = extract(uart,
            "coffee_uart_storage_failure_diagnostics(void)",
            "static MP_DEFINE_CONST_FUN_OBJ_0(\n    coffee_uart_storage_failure_diagnostics_obj")
        common_status = extract(header, "typedef struct {\n    uint8_t storage_state;",
                                "} coffee_data_plane_status_t;")
        self.assertNotIn("first_capture_failure", data_status)
        self.assertNotIn("first_shot_store_failure", data_status)
        self.assertIn("MP_QSTR_first_capture_failure", diagnostic_status)
        self.assertIn("MP_QSTR_first_shot_store_failure", diagnostic_status)
        self.assertIn("MP_QSTR_storage_failure_diagnostics", uart)
        self.assertRegex(uart,
            r"MP_ROM_QSTR\(MP_QSTR_storage_failure_diagnostics\),\s*"
            r"MP_ROM_PTR\(&coffee_uart_storage_failure_diagnostics_obj\)")
        self.assertNotIn("coffee_capture_storage_failure_t", common_status)
        self.assertNotIn("storage_failure_diagnostics", data_status)
        self.assertNotIn("first_capture_failure", live_status)
        self.assertNotIn("first_shot_store_failure", live_status)
        self.assertIn("MP_QSTR_shot_history_revision", live_status)
        live_fields = extract(connection_state,
                              "_LIVE_DATA_PLANE_FIELDS = (", "\n)")
        self.assertIn("shot_history_revision", live_fields)
        self.assertNotIn("first_capture_failure", live_fields)
        self.assertNotIn("first_shot_store_failure", live_fields)
        health_route = extract(config_routes,
            'if request.method == "GET" and path == "/v1/health":',
            'if request.method == "POST" and path == "/v1/display/captures":')
        self.assertIn("storage_failure_diagnostics", health_route)
        self.assertIn('getattr(native, "storage_failure_diagnostics", None)',
                      health_route)
        self.assertIn('getattr(self._require_driver(),', transport)
        self.assertIn('"storage_failure_diagnostics", None)', transport)
        transport_data_status = extract(transport, "    def data_status(self):",
            "    def storage_failure_diagnostics(self):")
        self.assertNotIn("storage_failure_diagnostics", transport_data_status)


if __name__ == "__main__":
    unittest.main()
