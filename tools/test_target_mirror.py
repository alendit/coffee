"""Exercise the production native target mirror and pre-worker NVS fallback."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.data_plane_test_source import data_plane_source_for_test


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
DATA_PLANE = NATIVE / "data_plane.cpp"


def extract(source, first, following):
    start = source.index(first)
    end = source.index(following, start)
    return source[start:end]


class TargetMirrorNativeTests(unittest.TestCase):
    def test_production_fallback_and_mirror_are_read_only_and_atomic(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = data_plane_source_for_test(__file__, 'test_production_fallback_and_mirror_are_read_only_and_atomic')
        helpers = "\n".join((
            extract(source, "coffee_data_job_slot_t *new_job_locked(",
                    "uint32_t new_job("),
            extract(source, "const char *load_target_from_nvs() {",
                    "bool display_ui_storage_initialize()"),
            extract(source, 'extern "C" bool coffee_data_plane_set_target_profile(',
                    'extern "C" uint32_t coffee_data_plane_set_target('),
            extract(source, 'extern "C" uint32_t coffee_data_plane_set_target(',
                    'extern "C" size_t coffee_data_plane_log_files('),
            extract(source, 'extern "C" bool coffee_data_plane_job(',
                    'extern "C" bool coffee_data_plane_job_payload('),
        ))
        harness = r'''
#include "data_plane.h"
#include "data_job_slot.h"
#include "pump_strength_protocol.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>
#include <thread>

typedef int nvs_handle_t;
typedef int esp_err_t;
static const int ESP_OK = 0;
static const int ESP_ERR_NVS_NOT_FOUND = -1;
static const int NVS_READONLY = 0;
static std::mutex s_lock;
#define portENTER_CRITICAL(mux) ((mux)->lock())
#define portEXIT_CRITICAL(mux) ((mux)->unlock())
static const size_t kJobSlots = 8;
coffee_data_job_slot_t s_jobs[kJobSlots] = {};
coffee_machine_snapshot_t s_snapshot = {};
uint32_t s_next_job_id = 10;
uint8_t s_next_job_slot = 0;
bool s_started = false;
float s_target_c = 94.0f;
float s_steam_target_c = 140.0f;
bool s_target_profile_configured = false;
static void heap_caps_free(void *memory) { std::free(memory); }

static int nvs_open_result = ESP_OK;
static int nvs_get_result = ESP_OK;
static int32_t nvs_target_tenths = 965;
static int nvs_open_calls = 0;
static int nvs_get_calls = 0;
static int nvs_close_calls = 0;
static int nvs_open_mode = -1;
static void (*nvs_read_hook)(void) = nullptr;

extern "C" bool coffee_data_plane_set_target_profile(float);
static void install_python_profile_during_read(void) {
    assert(coffee_data_plane_set_target_profile(103.2f));
}

static esp_err_t nvs_open(const char *name_space, int mode,
                          nvs_handle_t *handle) {
    ++nvs_open_calls;
    assert(std::strcmp(name_space, "coffee") == 0);
    nvs_open_mode = mode;
    if (nvs_open_result == ESP_OK) *handle = 1;
    return nvs_open_result;
}

static esp_err_t nvs_get_i32(nvs_handle_t handle, const char *key,
                             int32_t *value) {
    ++nvs_get_calls;
    assert(handle == 1 && std::strcmp(key, "target_tenths") == 0);
    if (nvs_read_hook != nullptr) nvs_read_hook();
    if (nvs_get_result == ESP_OK) *value = nvs_target_tenths;
    return nvs_get_result;
}

static void nvs_close(nvs_handle_t handle) {
    assert(handle == 1);
    ++nvs_close_calls;
}

static void reset_nvs(void) {
    nvs_open_result = ESP_OK;
    nvs_get_result = ESP_OK;
    nvs_target_tenths = 965;
    nvs_open_calls = 0;
    nvs_get_calls = 0;
    nvs_close_calls = 0;
    nvs_open_mode = -1;
    nvs_read_hook = nullptr;
}
''' + helpers + r'''
int main() {
    // A Python target installed before data-plane startup wins without an NVS read.
    reset_nvs();
    assert(coffee_data_plane_set_target_profile(101.2f));
    assert(std::strcmp(load_target_from_nvs(), "python_profile") == 0);
    assert(s_target_c == 101.2f && s_target_profile_configured);
    assert(nvs_open_calls == 0 && nvs_get_calls == 0);

    // With no Python profile, the legacy fallback is read-only and range checked.
    reset_nvs();
    s_target_c = 94.0f;
    s_target_profile_configured = false;
    nvs_target_tenths = 965;
    assert(std::strcmp(load_target_from_nvs(), "legacy_nvs") == 0);
    assert(s_target_c == 96.5f && !s_target_profile_configured);
    assert(nvs_open_calls == 1 && nvs_get_calls == 1 && nvs_close_calls == 1);
    assert(nvs_open_mode == NVS_READONLY);

    reset_nvs();
    s_target_c = 94.0f;
    s_target_profile_configured = false;
    nvs_open_result = ESP_ERR_NVS_NOT_FOUND;
    assert(std::strcmp(load_target_from_nvs(), "default_target") == 0);
    assert(s_target_c == 94.0f && nvs_get_calls == 0 && nvs_close_calls == 0);

    reset_nvs();
    s_target_c = 94.0f;
    s_target_profile_configured = false;
    nvs_get_result = ESP_ERR_NVS_NOT_FOUND;
    assert(std::strcmp(load_target_from_nvs(), "default_target") == 0);
    assert(s_target_c == 94.0f && nvs_close_calls == 1);

    reset_nvs();
    s_target_c = 94.0f;
    s_target_profile_configured = false;
    nvs_target_tenths = 1501;
    assert(std::strcmp(load_target_from_nvs(), "default_target") == 0);
    assert(s_target_c == 94.0f);

    // A profile installed while NVS is open is rechecked before fallback writes.
    reset_nvs();
    s_target_c = 94.0f;
    s_target_profile_configured = false;
    nvs_target_tenths = 900;
    nvs_read_hook = install_python_profile_during_read;
    assert(std::strcmp(load_target_from_nvs(), "python_profile") == 0);
    assert(s_target_c == 103.2f && s_target_profile_configured);
    assert(nvs_close_calls == 1);

    // Before native start, set_target retains its old rejected/not-ready result.
    assert(coffee_data_plane_set_target(99.0f) == 0);
    assert(coffee_data_plane_set_target(151.0f) == 0);
    assert(coffee_data_plane_set_target(
        std::numeric_limits<float>::quiet_NaN()) == 0);
    assert(s_target_c == 103.2f);

    // Once started, the mirror and completed receipt are one atomic update.
    s_started = true;
    uint32_t first_id = coffee_data_plane_set_target(98.2f);
    assert(first_id != 0);
    coffee_data_job_t first = {};
    assert(coffee_data_plane_job(first_id, &first));
    assert(first.kind == 1 && first.state == 2 && first.target_tenths == 982);
    assert(s_target_c == 98.2f && s_target_profile_configured);
    uint32_t repeated_id = coffee_data_plane_set_target(98.2f);
    assert(repeated_id != 0 && repeated_id != first_id);
    coffee_data_job_t repeated = {};
    assert(coffee_data_plane_job(repeated_id, &repeated));
    assert(repeated.kind == 1 && repeated.state == 2 &&
           repeated.target_tenths == 982);

    // Concurrent callers keep unique receipt identity and the matching target
    // value in each job, while the shared mirror reflects one complete update.
    const std::array<float, 8> targets = {
        90.0f, 90.1f, 90.2f, 90.3f, 91.0f, 91.1f, 91.2f, 91.3f};
    std::array<uint32_t, 8> ids = {};
    std::array<std::thread, 4> threads;
    for (size_t worker = 0; worker < threads.size(); ++worker) {
        threads[worker] = std::thread([worker, &targets, &ids]() {
            for (size_t repeat = 0; repeat < 2; ++repeat) {
                const size_t index = worker * 2 + repeat;
                ids[index] = coffee_data_plane_set_target(targets[index]);
            }
        });
    }
    for (std::thread &thread : threads) thread.join();
    std::set<uint32_t> unique(ids.begin(), ids.end());
    assert(unique.size() == ids.size());
    bool mirror_matches_completed_job = false;
    for (size_t index = 0; index < ids.size(); ++index) {
        assert(ids[index] != 0);
        coffee_data_job_t job = {};
        assert(coffee_data_plane_job(ids[index], &job));
        const int16_t expected = static_cast<int16_t>(
            lrintf(targets[index] * 10.0f));
        assert(job.kind == 1 && job.state == 2 &&
               job.target_tenths == expected);
        if (s_target_c == static_cast<float>(expected) / 10.0f)
            mirror_matches_completed_job = true;
    }
    assert(mirror_matches_completed_job);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-target-mirror-") as work:
            work = Path(work)
            source_file = work / "target_mirror.cpp"
            binary = work / "target_mirror"
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-pthread", "-I", str(NATIVE), str(source_file),
                "-o", str(binary)], cwd=ROOT, text=True,
                capture_output=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], cwd=ROOT, text=True,
                                       capture_output=True, timeout=30)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_startup_loads_python_target_before_native_workers(self):
        main = (ROOT / "firmware/main.py").read_text(encoding="utf-8")
        target_load = main.index("target_profile = _BREW_TEMP.initial_target_profile()")
        target_install = main.index("_TRANSPORT.set_target_profile(target_profile)",
                                    target_load)
        data_start = main.index("_TRANSPORT.start_data_plane()")
        self.assertLess(target_load, target_install)
        self.assertLess(target_install, data_start)


if __name__ == "__main__":
    unittest.main()
