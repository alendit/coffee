"""Exercise production PSRAM-backed job and telemetry owners."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.data_plane_test_source import data_plane_source_for_test


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
DATA_PLANE = NATIVE / "data_plane.cpp"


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
    raise AssertionError(f"unterminated production function: {signature}")


def extract_struct(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for position in range(opening, len(source)):
        if source[position] == "{":
            depth += 1
        elif source[position] == "}":
            depth -= 1
            if depth == 0:
                end = source.index(";", position) + 1
                return source[start:end]
    raise AssertionError(f"unterminated production type: {signature}")


def compile_and_run(test, name, source, extra_sources=()):
    compiler = shutil.which("c++") or shutil.which("clang++") or \
        shutil.which("g++")
    test.assertIsNotNone(compiler, "a C++ compiler is required")
    with tempfile.TemporaryDirectory(prefix=f"coffee-{name}-",
                                     dir="/tmp") as directory:
        root = Path(directory)
        caller = root / f"{name}.cpp"
        binary = root / name
        caller.write_text(source, encoding="utf-8")
        built = subprocess.run([
            compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "-I", str(NATIVE), str(caller),
            *(str(path) for path in extra_sources), "-o", str(binary),
        ], cwd=ROOT, text=True, capture_output=True, check=False, timeout=120)
        test.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        completed = subprocess.run([str(binary)], cwd=ROOT, text=True,
                                   capture_output=True, check=False, timeout=10)
        test.assertEqual(completed.returncode, 0,
                         completed.stdout + completed.stderr)
        return completed.stdout


class InternalRamBufferTests(unittest.TestCase):
    def test_job_payloads_are_psram_owned_copied_and_retired_outside_lock(self):
        source = data_plane_source_for_test(__file__, 'test_job_payloads_are_psram_owned_copied_and_retired_outside_lock')
        functions = "\n\n".join((
            extract_function(source, "void set_job("),
            extract_function(source, "bool complete_job_payload("),
            extract_function(source, "void complete_json_job("),
            extract_function(source, "coffee_data_job_slot_t *new_job_locked("),
            extract_function(source, "uint32_t new_job("),
            extract_function(source, 'extern "C" bool coffee_data_plane_job('),
        ))
        harness = r'''
#include "data_plane.h"
#include "data_job_slot.h"
#include "coffee_text.h"
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

#define MALLOC_CAP_SPIRAM 1U
#define MALLOC_CAP_8BIT 2U
static unsigned lock_depth = 0;
#define portENTER_CRITICAL(lock) ((void)(lock), ++lock_depth)
#define portEXIT_CRITICAL(lock) ((void)(lock), --lock_depth)
static int s_lock = 0;
static bool fail_next_allocation = false;
static unsigned allocations = 0;
static unsigned frees = 0;
static std::unordered_set<void *> live_allocations;

static void *heap_caps_malloc(size_t bytes, uint32_t capabilities) {
    assert(lock_depth == 0);
    assert(capabilities == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ++allocations;
    if (fail_next_allocation) {
        fail_next_allocation = false;
        return nullptr;
    }
    void *memory = std::malloc(bytes);
    if (memory != nullptr) live_allocations.insert(memory);
    return memory;
}

static void heap_caps_free(void *memory) {
    assert(lock_depth == 0);
    assert(memory != nullptr && live_allocations.erase(memory) == 1);
    ++frees;
    std::free(memory);
}

constexpr size_t kJobSlots = 8;
coffee_data_job_slot_t s_jobs[kJobSlots] = {};
uint32_t s_next_job_id = 1;
uint8_t s_next_job_slot = 0;
static uint64_t s_now_us = 100;
static uint64_t now_us() { return ++s_now_us; }
''' + functions + r'''
static void clear_slots() {
    for (auto &slot : s_jobs) {
        if (slot.bytes != nullptr) heap_caps_free(slot.bytes);
    }
    std::memset(s_jobs, 0, sizeof(s_jobs));
}

static bool present(uint32_t id) {
    coffee_data_job_t copy = {};
    return coffee_data_plane_job(id, &copy);
}

int main() {
    static_assert(sizeof(coffee_data_job_t) > COFFEE_LOG_PAGE_MAX,
                  "public receipt payload shape changed");
    assert(sizeof(s_jobs) < 2048);

    s_next_job_id = UINT32_MAX;
    s_next_job_slot = static_cast<uint8_t>(kJobSlots - 1U);
    const uint32_t first_id = new_job(2, 1);
    const uint32_t second_id = new_job(5, 0);
    assert(first_id == UINT32_MAX && second_id == 1);
    assert(s_next_job_slot == 1 && s_jobs[7].id == first_id &&
           s_jobs[0].id == second_id);

    const char first_payload[] = "{\"page\":1,\"items\":[4,5]}";
    complete_json_job(first_id, first_payload, sizeof(first_payload) - 1,
                      8, false);
    assert(s_jobs[7].bytes != nullptr && s_jobs[7].length ==
           sizeof(first_payload) - 1);
    coffee_data_job_t first_copy = {};
    coffee_data_job_t repeated_copy = {};
    assert(coffee_data_plane_job(first_id, &first_copy));
    assert(coffee_data_plane_job(first_id, &repeated_copy));
    assert(first_copy.id == first_id && first_copy.kind == 2 &&
           first_copy.state == 2 && first_copy.next_offset == 8 &&
           first_copy.eof == 0 && first_copy.length == sizeof(first_payload) - 1);
    assert(std::memcmp(first_copy.bytes, first_payload, first_copy.length) == 0);
    assert(std::memcmp(repeated_copy.bytes, first_payload,
                       repeated_copy.length) == 0);
    assert(present(second_id));

    // A replacement completion frees the prior payload after the slot swap.
    const char replacement[] = "{\"page\":2}";
    complete_json_job(first_id, replacement, sizeof(replacement) - 1, 16, true);
    assert(frees == 1 && live_allocations.size() == 1);
    assert(coffee_data_plane_job(first_id, &first_copy));
    assert(first_copy.length == sizeof(replacement) - 1 && first_copy.eof == 1);
    assert(std::memcmp(first_copy.bytes, replacement, first_copy.length) == 0);

    // Reusing a slot retires its bytes; the old receipt ID becomes stale.
    s_next_job_slot = 7;
    const uint32_t reused_id = new_job(6, 1);
    assert(reused_id == 2 && frees == 2 && live_allocations.empty());
    assert(!present(first_id));
    assert(s_jobs[7].bytes == nullptr && s_jobs[7].length == 0);

    // A late completion after eviction allocates, detects the stale identity,
    // then frees its uncommitted payload instead of attaching it to a new job.
    s_next_job_slot = 0;
    const uint32_t stale_id = new_job(2, 1);
    for (size_t i = 0; i < kJobSlots; ++i) new_job(2, 1);
    assert(!present(stale_id));
    const unsigned frees_before_stale = frees;
    complete_json_job(stale_id, first_payload, sizeof(first_payload) - 1);
    assert(frees == frees_before_stale + 1 && live_allocations.empty());

    const uint32_t failed_id = new_job(2, 1);
    uint8_t *oversized = static_cast<uint8_t *>(heap_caps_malloc(
        COFFEE_SHOT_JOB_RESULT_MAX + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(oversized != nullptr);
    assert(!complete_job_payload(failed_id, oversized,
                                 COFFEE_SHOT_JOB_RESULT_MAX + 1U, 0, true));
    heap_caps_free(oversized);
    coffee_data_job_t still_pending = {};
    assert(coffee_data_plane_job(failed_id, &still_pending));
    assert(still_pending.state == 1 && still_pending.length == 0);

    fail_next_allocation = true;
    const unsigned allocations_before_failure = allocations;
    complete_json_job(failed_id, first_payload, sizeof(first_payload) - 1);
    assert(allocations == allocations_before_failure + 1);
    coffee_data_job_t failed = {};
    assert(coffee_data_plane_job(failed_id, &failed));
    assert(failed.state == 3 && failed.length == 0 &&
           std::strcmp(failed.error,
                       "shot query result PSRAM unavailable") == 0);
    assert(live_allocations.empty());

    clear_slots();
    assert(live_allocations.empty());
    return 0;
}
'''
        output = compile_and_run(self, "data-job-payloads", harness)
        self.assertEqual(output, "")

    def test_brew_decision_scratch_has_separate_psram_startup_lifetime(self):
        source = data_plane_source_for_test(
            __file__, 'test_brew_decision_scratch_has_separate_psram_startup_lifetime')
        telemetry_type = extract_struct(source, "struct TelemetryState {")
        create = extract_function(source, "TelemetryState *create_telemetry_state()")
        destroy = extract_function(source, "void destroy_telemetry_state(")
        create_brew = extract_function(
            source, "bool create_brew_pump_decision_scratch()")
        destroy_brew = extract_function(
            source, "void destroy_brew_pump_decision_scratch()")
        harness = r'''
#include "data_plane.h"
#include "gicar_egress_parser.hpp"
#include "builtin_protocol.h"
#include "brew_runtime.h"
#include "brew_pump_decision.hpp"
#include "coffee_ble.h"
#include "pump_flow_controller.hpp"
#include "pump_strength_state.hpp"
#include "pump_strength_protocol.h"
#include "shot_recorder.h"
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

#define MALLOC_CAP_SPIRAM 1U
#define MALLOC_CAP_8BIT 2U
static bool fail_allocation = false;
static unsigned allocations = 0;
static unsigned frees = 0;
static BrewPumpDecisionScratch *s_brew_pump_decision = nullptr;
static void *heap_caps_malloc(size_t bytes, uint32_t capabilities) {
    assert(capabilities == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ++allocations;
    return fail_allocation ? nullptr : std::malloc(bytes);
}
static void heap_caps_free(void *memory) {
    assert(memory != nullptr);
    ++frees;
    std::free(memory);
}
''' + telemetry_type + \
            "\n" + create + "\n" + destroy + "\n" + create_brew + \
            "\n" + destroy_brew + r'''
int main() {
    TelemetryState *state = create_telemetry_state();
    assert(state != nullptr && allocations == 1 && frees == 0);
    assert(state->brew_active == -1 && state->steam_mode_known &&
           !state->steam_mode && std::isnan(state->temperature_c) &&
           std::isnan(state->sensor_c));
    for (size_t i = 0; i < 1024; ++i) {
        assert(state->heater_times[i] == 0 && !state->heater_values[i]);
    }

    fail_allocation = true;
    assert(!create_brew_pump_decision_scratch());
    assert(s_brew_pump_decision == nullptr && allocations == 2 && frees == 0);

    fail_allocation = false;
    assert(create_brew_pump_decision_scratch());
    assert(s_brew_pump_decision != nullptr &&
           static_cast<void *>(s_brew_pump_decision) !=
               static_cast<void *>(state) && allocations == 3);
    assert(s_brew_pump_decision->flow_model_revision_seen == UINT32_MAX &&
           s_brew_pump_decision->flow_settings_revision_seen == UINT32_MAX &&
           s_brew_pump_decision->flow_debug_slot_index == -1);
    destroy_brew_pump_decision_scratch();
    assert(s_brew_pump_decision == nullptr && frees == 1);
    destroy_telemetry_state(state);
    assert(frees == 2);

    assert(create_brew_pump_decision_scratch());
    fail_allocation = true;
    assert(create_telemetry_state() == nullptr);
    destroy_brew_pump_decision_scratch();
    assert(s_brew_pump_decision == nullptr && allocations == 5 && frees == 3);
    assert(!create_brew_pump_decision_scratch());
    assert(s_brew_pump_decision == nullptr && allocations == 6 && frees == 3);
    return 0;
}
'''
        output = compile_and_run(
            self, "telemetry-state-psram", harness,
            (NATIVE / "shot_recorder.cpp",))
        self.assertEqual(output, "")

        start = extract_function(source,
                                 'extern "C" bool coffee_data_plane_start(void)')
        task = extract_function(source, "void telemetry_task(void *context)")
        self.assertIn('record_data_plane_start_allocation_failure(\n'
                      '            "brew pump decision scratch PSRAM"', start)
        self.assertLess(start.index("create_brew_pump_decision_scratch()"),
                        start.index("create_telemetry_state()"))
        self.assertIn('record_data_plane_start_allocation_failure(\n'
                      '            "telemetry state PSRAM"', start)
        self.assertIn("heap_caps_free(shot_result);", start)
        self.assertIn("heap_caps_free(shot_json);", start)
        self.assertIn("xTaskCreate(telemetry_task, \"coffee_telemetry\", 4096,\n"
                      "                              telemetry_state,", start)
        self.assertIn("destroy_telemetry_state(telemetry_state);", start)
        self.assertEqual(start.count("destroy_brew_pump_decision_scratch();"), 2)
        self.assertIn("TelemetryState &telemetry = *static_cast<TelemetryState *>(context);",
                      task)
        self.assertNotIn("static TelemetryState telemetry", task)


if __name__ == "__main__":
    unittest.main()
