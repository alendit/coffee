"""Exercise production PSRAM-backed job and telemetry owners."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
DATA_PLANE = NATIVE / "data_plane.cpp"


def compile_and_run(test, name, source, extra_sources=(), *, feature=None):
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
            *(str(path) for path in extra_sources),
            *rust_link_args(feature=feature, discard_unused=feature == "machine-host"), "-o", str(binary),
        ], cwd=ROOT, text=True, capture_output=True, check=False, timeout=120)
        test.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        completed = subprocess.run([str(binary)], cwd=ROOT, text=True,
                                   capture_output=True, check=False, timeout=10)
        test.assertEqual(completed.returncode, 0,
                         completed.stdout + completed.stderr)
        return completed.stdout


class InternalRamBufferTests(unittest.TestCase):
    def test_job_payloads_are_psram_owned_copied_and_retired_outside_lock(self):
        source = read_native_source("data_plane.cpp")
        functions = "\n\n".join((
            extract_function(source, 'extern "C" void coffee_slot_lock('),
            extract_function(source, 'extern "C" void coffee_slot_free('),
            extract_function(source, 'extern "C" void *coffee_slot_alloc('),
            extract_function(source, 'extern "C" uint64_t coffee_slot_clock('),
            extract_function(source, 'extern "C" bool coffee_data_plane_job_payload('),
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
static void (*on_allocate)() = nullptr;
static unsigned allocations = 0;
static unsigned frees = 0;
static std::unordered_set<void *> live_allocations;

static void *heap_caps_malloc(size_t bytes, uint32_t capabilities) {
    assert(lock_depth == 0);
    assert(capabilities == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ++allocations;
    if (on_allocate) {
        auto run = on_allocate;
        on_allocate = nullptr;
        run();
    }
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
static uint64_t s_now_us = 100;
static uint64_t now_us() { assert(lock_depth == 0); return ++s_now_us; }
''' + functions + r'''
static void publish(uint32_t id, const char *bytes, uint32_t length, uint32_t next = 0,
        bool eof = true, uint32_t queued = 0, uint32_t sql = 0, uint32_t json = 0,
        uint32_t limit = COFFEE_LOG_PAGE_MAX) {
    coffee_job_delivery_t reply = {};
    reply.storage_queue_us = queued;
    reply.length = length;
    reply.next_offset = next;
    reply.sqlite_us = sql;
    reply.c_json_us = json;
    reply.eof = eof;
    coffee_job_json(id, bytes, &reply, limit);
}
static void clear_slots() {
    for (size_t i = 0; i < kJobSlots; ++i) coffee_job_fixture(2, 1);
}

static bool present(uint32_t id) {
    coffee_data_job_t copy = {};
    return coffee_data_plane_job(id, &copy);
}

int main() {
    coffee_job_counter(UINT32_MAX);
    const uint32_t first_id = coffee_job_fixture(2, 1);
    const uint32_t second_id = coffee_job_fixture(5, 0);
    assert(first_id == UINT32_MAX && second_id == 1);
    const char first_payload[] = "{\"page\":1,\"items\":[4,5]}";
    publish(first_id, first_payload, sizeof(first_payload) - 1,
                      8, false);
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
    publish(first_id, replacement, sizeof(replacement) - 1, 16, true);
    assert(frees == 1 && live_allocations.size() == 1);
    assert(coffee_data_plane_job(first_id, &first_copy));
    assert(first_copy.length == sizeof(replacement) - 1 && first_copy.eof == 1);
    assert(std::memcmp(first_copy.bytes, replacement, first_copy.length) == 0);

    // Reusing a slot retires its bytes; the old receipt ID becomes stale.
    for (size_t i = 2; i < kJobSlots; ++i) coffee_job_fixture(2, 1);
    const uint32_t reused_id = coffee_job_fixture(6, 1);
    assert(reused_id != 0 && frees == 2 && live_allocations.empty());
    assert(!present(first_id));
    assert(coffee_data_plane_job(reused_id, &first_copy));
    assert(first_copy.length == 0 && first_copy.bytes[0] == 0);

    // Rotate the ring during allocation, before Rust tries to publish.
    const uint32_t stale_id = coffee_job_fixture(2, 1);
    assert(present(stale_id));
    const unsigned frees_before_stale = frees;
    on_allocate = clear_slots;
    publish(stale_id, first_payload, sizeof(first_payload) - 1);
    assert(!present(stale_id));
    assert(frees == frees_before_stale + 1 && live_allocations.empty());

    const uint32_t failed_id = coffee_job_fixture(2, 1);
    coffee_data_job_t still_pending = {};
    assert(coffee_data_plane_job(failed_id, &still_pending));
    assert(still_pending.state == 1 && still_pending.length == 0);

    const unsigned before_limit = allocations;
    publish(failed_id, first_payload, sizeof(first_payload) - 1, 0, true, 0, 0, 0, 1);
    assert(allocations == before_limit && coffee_data_plane_job(failed_id, &still_pending));
    assert(still_pending.state == 3 &&
           !strcmp(still_pending.error, "shot query result exceeds its bound"));

    fail_next_allocation = true;
    const unsigned allocations_before_failure = allocations;
    publish(failed_id, first_payload, sizeof(first_payload) - 1);
    assert(allocations == allocations_before_failure + 1);
    coffee_data_job_t failed = {};
    assert(coffee_data_plane_job(failed_id, &failed));
    assert(failed.state == 3 && failed.length == 0 &&
           std::strcmp(failed.error,
                       "shot query result PSRAM unavailable") == 0);
    assert(live_allocations.empty());

    // Oversized results are read through bounded pages only. A stale
    // reader cannot see the next occupant's bytes.
    const uint32_t large = coffee_job_fixture(6, 1);
    char body[COFFEE_SHOT_JOB_RESULT_MAX];
    for (size_t i = 0; i < sizeof(body); ++i) body[i] = static_cast<char>(i % 119 + 1);
    publish(large, body, sizeof(body), 19, true, 12, 31, 5, sizeof(body));
    assert(coffee_data_plane_job(large, &first_copy));
    assert(first_copy.length == sizeof(body) && first_copy.bytes[0] == 0);
    assert(first_copy.storage_queue_us == 12 && first_copy.sqlite_us == 31 &&
           first_copy.c_json_us == 5 && first_copy.payload_copy_us == 1);
    uint8_t page[4000];
    uint16_t length, total;
    uint32_t offset = 0;
    for (;;) {
        assert(coffee_data_plane_job_payload(large, offset, page, sizeof(page), &length, &total));
        assert(total == sizeof(body) && length <= sizeof(page));
        if (!length) break;
        assert(offset + length <= total && std::memcmp(page, body + offset, length) == 0);
        offset += length;
    }
    assert(offset == sizeof(body));
    assert(!coffee_data_plane_job_payload(large, offset+1, page, sizeof(page), &length, &total));
    assert(length == 0 && total == 0);
    clear_slots();
    assert(!coffee_data_plane_job_payload(large, 0, page, sizeof(page), &length, &total));
    assert(live_allocations.empty());
    return 0;
}
'''
        output = compile_and_run(self, "data-job-payloads", harness, feature="jobs-host")
        self.assertEqual(output, "")

    def test_startup_rolls_back_each_failed_reservation_and_can_retry(self):
        run_startup(self)


def run_startup(test, *, milestones=False):
    source = read_native_source("data_plane.cpp")
    types = source[source.index("enum TelemetryInputKind"):
                   source.index("QueueHandle_t s_telemetry_queue")]
    constants = "\n".join(line for line in source.splitlines()
                          if line.startswith("constexpr size_t k") and
                          ("QueueDepth =" in line or "kShotJobJsonBytes =" in line))
    mode = "#define EXERCISE_MILESTONES 1\n" if milestones else ""
    harness = mode + r'''
#include "data_plane.h"
#include "recipe_book.h"
#include "builtin_protocol.h"
#include "brew_runtime.h"
#include "brew_pump_decision.hpp"
#include "coffee_ble.h"
#include "pump_strength_protocol.h"
#include "shot_recorder.h"
#include "resource_history.h"
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <new>
#include <map>

#define DRAM_ATTR
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
struct StaticQueue_t { size_t length, size; uint8_t *items; };
using QueueHandle_t = StaticQueue_t *;
struct InternalHeapSample {};
static const char *failure;
static int attempt, fail_at, live_queues;
static std::map<void *, size_t> allocations;
void *heap_caps_malloc(size_t size, int caps) {
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (++attempt == fail_at) return nullptr;
    void *p = std::malloc(size);
    assert(p);
    allocations[p] = size;
    return p;
}
void *heap_caps_calloc(size_t count, size_t size, int caps) {
    void *p = heap_caps_malloc(count * size, caps);
    if (p) memset(p, 0, count * size);
    return p;
}
void heap_caps_free(void *p) {
    assert(allocations.erase(p) == 1);
    std::free(p);
}
QueueHandle_t xQueueCreateStatic(size_t n, size_t size, uint8_t *items,
                                 StaticQueue_t *control) {
    assert(allocations.at(items) == n * size && !allocations.count(control));
    if (++attempt == fail_at) return nullptr;
    ++live_queues;
    *control = {n, size, items};
    return control;
}
QueueHandle_t xQueueCreate(size_t n, size_t size) {
    if (++attempt == fail_at) return nullptr;
    ++live_queues;
    return new StaticQueue_t{n, size, nullptr};
}
void vQueueDelete(QueueHandle_t q) {
    --live_queues;
    if (q->items) assert(allocations.count(q->items));
    else delete q;
}
''' + constants + "\n" + types + r'''
#include "data_plane_telemetry_state.inc.hpp"
#include "shot_storage.hpp"
#include "boot_resources.h"
#include "data_plane_startup.inc.hpp"
#include "startup_diagnostics.h"
extern "C" void *coffee_boot_take_brew(void);

static QueueHandle_t queues[5];
static TelemetryState *reader;
static ShotStorage *storage;
static unsigned storage_count, published, telemetry_count, touch_count, pump_count;
static unsigned beginnings, started, ui_attempts, layouts, ring_calls;
static unsigned waits, flushes, wakes, touches, target_reads, announcements;
static bool bound, locked, have_target, ready_queues, touch_ready;
enum class Fault { None, Capture, Ring, Wake, Storage, Gate, Reader, Display };
static Fault failure_at;
static unsigned rows;
alignas(16) static uint8_t history[2][2048];

extern "C" void coffee_slot_lock(bool enter) { assert(locked != enter); locked = enter; }
extern "C" void *coffee_slot_alloc(uint32_t n) {
    assert(!locked && n == 2048 && rows < 2);
    return history[rows++];
}
extern "C" void coffee_slot_free(uint8_t *row) {
    assert(!locked && rows && (row == history[0] || row == history[1]));
    --rows;
}
extern "C" void coffee_start_heap(InternalHeapSample *out) { *out = {}; }
extern "C" const char *coffee_start_failure(const char *stage, const InternalHeapSample *) {
    assert(!locked);
    failure = stage;
    return stage;
}
extern "C" bool coffee_startup_diagnostics_begin() {
    assert(!locked && !started);
    ++beginnings;
    return false; // diagnostic persistence is optional
}
extern "C" void coffee_startup_diagnostics_checkpoint(
        const char *stage, const char *task, const char *status, const char *error) {
    assert(!locked && !started && !strcmp(task, "main"));
    if (!strcmp(stage, "target_fallback_read_returned")) {
        assert(have_target && !strcmp(status, "legacy_nvs"));
    } else if (!strcmp(stage, "startup_queues_enter")) {
        assert(have_target && !bound);
        ready_queues = true;
    } else if (!strcmp(stage, "touch_task_create_returned")) {
        assert(!strcmp(status, "degraded") && error && wakes == 1 && !touch_ready);
        ++announcements;
    } else if (!strcmp(stage, "storage_task_created")) {
        assert(published == 1);
    }
}
extern "C" void coffee_startup_diagnostics_flush() { assert(!locked && waits == ++flushes); }
extern "C" void coffee_startup_diagnostics_started() {
    assert(!locked && coffee_data_plane_started() && !started++);
}
extern "C" void coffee_start_initialize() { have_target = ready_queues = false; }
extern "C" bool coffee_start_capture_lock() { return failure_at != Fault::Capture; }
extern "C" void *coffee_layout_allocate(size_t) { ++layouts; return nullptr; }
extern "C" void coffee_test_panel_status(coffee_data_plane_status_t *);
extern "C" bool coffee_start_ui_lock() { ++ui_attempts; return started; }
extern "C" bool coffee_data_plane_control_owner_wake_init() { return failure_at != Fault::Wake; }
extern "C" bool coffee_start_ring() { ++ring_calls; return failure_at != Fault::Ring; }
extern "C" int32_t coffee_start_target() {
    assert(!locked && !bound && !storage_count);
    ++target_reads;
    have_target = true;
    return 940;
}
static bool capture_held;
extern "C" bool coffee_display_capture_lock(uint32_t wait) {
    assert(have_target && !capture_held && wait == UINT32_MAX);
    capture_held = true;
    return true;
}
extern "C" void coffee_display_capture_unlock() {
    assert(capture_held);
    capture_held = false;
}
extern "C" void coffee_start_bind(void *events, void *jobs, void *logs, void *ota) {
    assert(!bound && have_target && ready_queues);
    queues[1] = static_cast<QueueHandle_t>(events);
    queues[2] = static_cast<QueueHandle_t>(jobs);
    queues[3] = static_cast<QueueHandle_t>(logs);
    queues[4] = static_cast<QueueHandle_t>(ota);
    bound = true;
}
extern "C" void coffee_start_unbind() {
    assert(bound && !storage_count && live_queues == 5 && !rows);
    bound = false;
}
extern "C" bool coffee_start_storage(void *context) {
    assert(bound && !storage_count && rows == 2 && !locked);
    assert(!coffee_data_plane_start() && !coffee_data_plane_started());
    if (failure_at == Fault::Storage) return false;
    ++storage_count;
    storage = static_cast<ShotStorage *>(context);
    return true;
}
extern "C" void coffee_start_publish(void *queue) {
    assert(storage_count == 1 && !published++);
    queues[0] = static_cast<QueueHandle_t>(queue);
}
extern "C" bool coffee_start_gate() { assert(published); return failure_at != Fault::Gate; }
extern "C" bool coffee_start_reader(void *context) {
    assert(published && !telemetry_count);
    if (reader) assert(reader == context);
    reader = static_cast<TelemetryState *>(context);
    if (failure_at == Fault::Reader) return false;
    ++telemetry_count;
    return true;
}
extern "C" bool coffee_start_wait() { assert(telemetry_count && ++waits <= 2); return true; }
extern "C" bool coffee_start_touch() { assert(flushes == 2); ++touch_count; return false; }
extern "C" void coffee_start_touch_ready(bool ok) { touch_ready = ok; ++touches; }
extern "C" bool coffee_wake_ready() { return true; }
extern "C" void coffee_wake_give() { assert(!locked && touches); ++wakes; }
extern "C" bool coffee_start_display() { assert(announcements); return failure_at != Fault::Display; }
extern "C" void *coffee_start_pump() { ++pump_count; return nullptr; }
extern "C" bool coffee_start_pump_ready(void *task) { assert(!task); return false; }
extern "C" void coffee_data_plane_pump_strength_startup_notify() { std::abort(); }

static bool start(Fault fault = Fault::None) {
    failure_at = fault;
    failure = nullptr;
    return coffee_data_plane_start();
}

int main() {
#ifdef EXERCISE_MILESTONES
    assert(!start(Fault::Capture) && !strcmp(failure, "display capture mutex"));
    assert(!start(Fault::Wake) && !failure);
    assert(!start(Fault::Ring) && !strcmp(failure, "machine event PSRAM ring"));
    assert(!target_reads && !bound);
    assert(start());
    assert(touches == 1 && touch_count == 1 && wakes == 1 && announcements == 1);
    assert(beginnings == 4 && started == 1 && ring_calls == 2 && target_reads == 1);
    coffee_data_plane_status_t panel = {};
    coffee_test_panel_status(&panel);
    assert(!panel.display_ui_storage_available && panel.display_ui_errors == 4);
    assert(ui_attempts == 3 && layouts == 1);
    assert(start() && start());
    coffee_test_panel_status(&panel);
    assert(!panel.display_ui_storage_available && panel.display_ui_errors == 4);
    assert(ui_attempts == 4 && layouts == 1);
    assert(target_reads == 1 && ring_calls == 2 && beginnings == 4 && started == 1);
#else
    const char *stages[] = {
        "telemetry PSRAM buffer", "telemetry static queue",
        "shot event PSRAM buffer", "shot event static queue",
        "shot job queue", "shot job queue", "storage log queue", "OTA queue",
        "shot query PSRAM buffers", "shot query PSRAM buffers",
        "brew pump decision scratch PSRAM", "telemetry state PSRAM"
    };
    for (const char *stage : stages) {
        ++fail_at;
        attempt = 0;
        failure = nullptr;
        assert(!start() && failure && !strcmp(stage, failure));
        assert(allocations.empty() && live_queues == 0);
    }
    fail_at = 0;
    assert(!start(Fault::Storage) && !bound && !rows && !strcmp(failure, "storage task"));
    assert(allocations.empty() && live_queues == 0);
    assert(!start(Fault::Gate) && !strcmp(failure, "telemetry startup"));
    const auto live = allocations;
    assert(storage_count == 1 && published == 1 && live_queues == 5);
    assert(!start(Fault::Reader) && !strcmp(failure, "telemetry task"));
    assert(!start(Fault::Display) && !strcmp(failure, "display task"));
    assert(!coffee_boot_take_brew());
    assert(start() && start());
    assert(live == allocations && bound && live_queues == 5);
    assert(telemetry_count == 1 && touch_count == 1 && pump_count == 1);
    assert(ring_calls == 1 && started == 1 && layouts == 1);
#endif
    auto *brew = static_cast<BrewPumpDecisionScratch *>(coffee_boot_take_brew());
    assert(brew && !coffee_boot_take_brew());
    assert(queues[0]->length == 128 && queues[0]->size == sizeof(TelemetryInput));
    assert(queues[1]->length == 128 && queues[1]->size == sizeof(coffee_shot_event_t));
    assert(queues[2]->length == 8 && queues[2]->size == sizeof(coffee_shot_request_t));
    assert(reader->cycle->brew_active == -1 && std::isnan(reader->cycle->sensor_c));
    assert(brew->flow_model_revision_seen == UINT32_MAX && brew->flow_debug_slot_index == -1);
    assert(allocations.at(storage) == sizeof(ShotStorage));
    assert(allocations.at(storage->json) == kShotJobJsonBytes);
    assert(!storage->db.ready && !storage->db.error[0]);
    for (auto *q : queues) {
        auto *items = q->items;
        vQueueDelete(q);
        if (items) heap_caps_free(items);
    }
    boot_release<TelemetryState>(reader);
    boot_release<BrewPumpDecisionScratch>(brew);
    heap_caps_free(storage->json);
    boot_release<ShotStorage>(storage);
    assert(allocations.empty() && live_queues == 0);
}
'''
    compile_and_run(test, "worker-startup", harness, (NATIVE / "shot_recorder.cpp",),
                    feature="machine-host")


if __name__ == "__main__":
    unittest.main()
