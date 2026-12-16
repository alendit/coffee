"""Host witness for production BLE startup queue allocation and rollback."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]
BLE_SOURCE = ROOT / "firmware/native_transport/coffee_ble.c"


def extract_function(source, signature):
    start = source.index(signature)
    body_start = source.index("{", start)
    depth = 0
    for index in range(body_start, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start:index + 1]
    raise AssertionError("unterminated production function: " + signature)


class BleStartupQueueTests(unittest.TestCase):
    def test_controller_start_rejects_insufficient_dma_memory(self):
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("cc is required for the native BLE startup witness")
        source_text = read_native_source(BLE_SOURCE)
        memory_type = re.search(
            r"typedef struct \{[^}]*\}\s*nimble_init_memory_t;", source_text).group()
        production = extract_function(source_text, "static int start_nimble(")
        guard = extract_function(source_text, "bool IRAM_ATTR coffee_radio_starting_here(")
        harness = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#define IRAM_ATTR
typedef void *TaskHandle_t;
static int owner, other;
static TaskHandle_t radio_starting, active = &owner;
static bool isr;
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return active; }
static bool xPortInIsrContext(void) { return isr; }
''' + guard + r'''
typedef struct { int filled; } wifi_ap_record_t;
#define ESP_OK 0
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t *);
#include "display_wifi.h"
#include "wifi_coex_log.h"
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t *record) {
    const int before = logged;
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    assert(logged == before);
    isr = true;
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    isr = false;
    active = &owner;
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    active = &other;
    assert(logged == before + 2);
    return record->filled ? ESP_OK : -1;
}
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_DMA 2
#define MALLOC_CAP_8BIT 4
#define ESP_ERR_NO_MEM 0x101
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
static int owner_mux;
''' + memory_type + r'''
static nimble_init_memory_t nimble_init_memory;
static uint32_t available, largest;
static int calls;
static uint32_t heap_caps_get_free_size(uint32_t caps) {
    assert(caps == 7); return available;
}
static uint32_t heap_caps_get_largest_free_block(uint32_t caps) {
    assert(caps == 7); return largest;
}
static int nimble_port_init(void) {
    assert(nimble_init_memory.attempted && !nimble_init_memory.complete);
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    assert(logged == 0);
    active = &other;
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    active = &owner;
    isr = true;
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    isr = false;
    assert(logged == 2);
    calls++; available -= 12345; largest = 8192; return 123;
}
''' + production + r'''
int main(void) {
    available = 40 * 1024 - 1; largest = 32 * 1024;
    assert(start_nimble() == ESP_ERR_NO_MEM && calls == 0);
    assert(!nimble_init_memory.attempted && nimble_init_memory.complete);
    assert(nimble_init_memory.before_free == available);
    assert(nimble_init_memory.result == ESP_ERR_NO_MEM);
    available = 64 * 1024; largest = 16 * 1024 - 1;
    assert(start_nimble() == ESP_ERR_NO_MEM && calls == 0);
    available = 40 * 1024; largest = 16 * 1024;
    assert(start_nimble() == 123 && calls == 1);
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    assert(logged == 3);
    active = &other;
    wifi_ap_record_t record = {0};
    assert(!coffee_display_wifi(&record));
    assert(!coffee_display_querying_here());
    record.filled = 1;
    assert(coffee_display_wifi(&record));
    assert(!coffee_display_querying_here());
    coffee_wifi_log(1, "wifi", "fault %d", 3);
    assert(logged == 8);
    assert(nimble_init_memory.attempted && nimble_init_memory.complete);
    assert(nimble_init_memory.before_free == 40 * 1024);
    assert(nimble_init_memory.before_largest == 16 * 1024);
    assert(nimble_init_memory.after_free == 40 * 1024 - 12345);
    assert(nimble_init_memory.after_largest == 8192);
    assert(nimble_init_memory.result == 123);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "controller_start.c"
            executable = Path(directory) / "controller_start"
            source.write_text(harness)
            (source.parent / "esp_attr.h").write_text("")
            (source.parent / "esp_log.h").write_text(r'''
typedef int esp_log_level_t;
static int logged;
static void esp_log_writev(int level, const char *tag, const char *fmt, va_list ap) {
    char buffer[32];
    assert(level == 1 && strcmp(tag, "wifi") == 0);
    assert(vsnprintf(buffer, sizeof(buffer), fmt, ap) == 7);
    assert(strcmp(buffer, "fault 3") == 0);
    ++logged;
}
''')
            subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(source.parent),
                            "-I", str(BLE_SOURCE.parent),
                            str(source), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)

    def test_production_queue_allocation_rolls_back_and_can_retry(self):
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("cc is required for the native BLE startup witness")
        source = read_native_source(BLE_SOURCE)
        start = extract_function(source, "static mp_obj_t coffee_ble_start(")
        allocate_at = start.index("if (!create_scale_queues(")
        publish_at = start.index("callback_queue = callback_candidate;")
        self.assertLess(allocate_at, publish_at,
                        "queue globals are published only after both allocations/queues succeed")
        self.assertIn("reset_retryable_start_error(ESP_ERR_NO_MEM);", start)
        self.assertGreaterEqual(start.count("release_published_scale_queues();"), 3,
                                "timer/task resource failures release both queue buffers")
        production = "\n".join((
            extract_function(source, "static void release_scale_queues("),
            extract_function(source, "static bool create_scale_queues("),
            extract_function(source, "static void release_published_scale_queues("),
            extract_function(source, "static void reset_retryable_start_error("),
        ))
        harness = r'''#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bookoo_scale_lifecycle.h"

#define COFFEE_BLE_CALLBACK_QUEUE_DEPTH 16U
#define COFFEE_BLE_REQUEST_QUEUE_DEPTH 4U
#define MALLOC_CAP_SPIRAM 0x01
#define MALLOC_CAP_8BIT 0x02
#define portBYTE_ALIGNMENT 16U
#define ESP_ERR_NO_MEM 0x101
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))

typedef struct { uint8_t bytes[88]; } callback_event_t;
typedef struct { uint8_t bytes[24]; } owner_request_t;
typedef struct {
    size_t depth;
    size_t item_size;
    uint8_t *storage;
    bool created;
} StaticQueue_t;
typedef StaticQueue_t *QueueHandle_t;
typedef int portMUX_TYPE;
typedef void *TaskHandle_t;

static StaticQueue_t callback_queue_control;
static StaticQueue_t request_queue_control;
static portMUX_TYPE owner_mux;
static coffee_scale_lifecycle_t lifecycle;
static QueueHandle_t callback_queue, request_queue;
static uint8_t *callback_queue_storage, *request_queue_storage;
static int32_t last_runtime_error;
static coffee_scale_owner_stage_t last_runtime_stage;
static uint64_t startup_started_us;
static uint64_t stage_started_us;
static TaskHandle_t manager_task_handle;
static int alloc_call, fail_alloc_call, alloc_frees, outstanding_allocations;
static int queue_call, fail_queue_call, queue_deletes;
static size_t allocated_sizes[4];
static size_t allocated_alignments[4];
static int allocated_caps[4];
uint64_t esp_timer_get_time(void) { return 789; }

void *heap_caps_aligned_alloc(size_t alignment, size_t bytes, int caps) {
    alloc_call++;
    if (alloc_call == fail_alloc_call) return NULL;
    void *memory = malloc(bytes);
    if (memory != NULL) {
        outstanding_allocations++;
        allocated_sizes[alloc_call - 1] = bytes;
        allocated_alignments[alloc_call - 1] = alignment;
        allocated_caps[alloc_call - 1] = caps;
    }
    return memory;
}
void heap_caps_free(void *memory) {
    if (memory != NULL) {
        alloc_frees++;
        outstanding_allocations--;
        free(memory);
    }
}
QueueHandle_t xQueueCreateStatic(size_t depth, size_t item_size,
                                 uint8_t *storage, StaticQueue_t *control) {
    queue_call++;
    if (queue_call == fail_queue_call) return NULL;
    control->depth = depth;
    control->item_size = item_size;
    control->storage = storage;
    control->created = true;
    return control;
}
void vQueueDelete(QueueHandle_t queue) {
    if (queue != NULL) {
        queue_deletes++;
        queue->created = false;
    }
}

@@PRODUCTION@@

static void reset_attempt(void) {
    alloc_call = fail_alloc_call = alloc_frees = outstanding_allocations = 0;
    queue_call = fail_queue_call = queue_deletes = 0;
    memset(allocated_sizes, 0, sizeof(allocated_sizes));
    memset(allocated_alignments, 0, sizeof(allocated_alignments));
    memset(allocated_caps, 0, sizeof(allocated_caps));
    memset(&callback_queue_control, 0, sizeof(callback_queue_control));
    memset(&request_queue_control, 0, sizeof(request_queue_control));
    callback_queue = request_queue = NULL;
    callback_queue_storage = request_queue_storage = NULL;
}

static int allocation_failure_tests(void) {
    QueueHandle_t callback = (QueueHandle_t)1;
    QueueHandle_t request = (QueueHandle_t)1;
    uint8_t *callback_storage = (uint8_t *)1;
    uint8_t *request_storage = (uint8_t *)1;

    reset_attempt(); fail_alloc_call = 1;
    if (create_scale_queues(&callback, &request, &callback_storage,
                            &request_storage)) return 1;
    if (callback || request || callback_storage || request_storage ||
        outstanding_allocations || queue_call) return 2;

    reset_attempt(); fail_alloc_call = 2;
    if (create_scale_queues(&callback, &request, &callback_storage,
                            &request_storage)) return 3;
    if (callback || request || callback_storage || request_storage ||
        outstanding_allocations || alloc_frees != 1 || queue_call) return 4;

    reset_attempt(); fail_queue_call = 1;
    if (create_scale_queues(&callback, &request, &callback_storage,
                            &request_storage)) return 5;
    if (callback || request || callback_storage || request_storage ||
        outstanding_allocations || alloc_frees != 2 || queue_deletes ||
        callback_queue_control.created || request_queue_control.created) return 6;

    reset_attempt(); fail_queue_call = 2;
    if (create_scale_queues(&callback, &request, &callback_storage,
                            &request_storage)) return 7;
    if (callback || request || callback_storage || request_storage ||
        outstanding_allocations || alloc_frees != 2 || queue_deletes != 1 ||
        callback_queue_control.created || request_queue_control.created) return 8;
    return 0;
}

static int success_and_retry_tests(void) {
    QueueHandle_t callback = NULL, request = NULL;
    uint8_t *callback_storage = NULL, *request_storage = NULL;
    reset_attempt();
    if (!create_scale_queues(&callback, &request, &callback_storage,
                             &request_storage)) return 10;
    if (!callback || !request || !callback_storage || !request_storage ||
        outstanding_allocations != 2 || alloc_frees || queue_call != 2) return 11;
    if (allocated_caps[0] != (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) ||
        allocated_caps[1] != (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) ||
        allocated_alignments[0] != portBYTE_ALIGNMENT ||
        allocated_alignments[1] != portBYTE_ALIGNMENT ||
        allocated_sizes[0] != COFFEE_BLE_CALLBACK_QUEUE_DEPTH * sizeof(callback_event_t) ||
        allocated_sizes[1] != COFFEE_BLE_REQUEST_QUEUE_DEPTH * sizeof(owner_request_t)) return 12;
    if (callback_queue_control.depth != COFFEE_BLE_CALLBACK_QUEUE_DEPTH ||
        callback_queue_control.item_size != sizeof(callback_event_t) ||
        request_queue_control.depth != COFFEE_BLE_REQUEST_QUEUE_DEPTH ||
        request_queue_control.item_size != sizeof(owner_request_t)) return 13;
    callback_queue = callback;
    request_queue = request;
    callback_queue_storage = callback_storage;
    request_queue_storage = request_storage;
    release_published_scale_queues();
    if (callback_queue || request_queue || callback_queue_storage ||
        request_queue_storage) return 15;
    if (outstanding_allocations || alloc_frees != 2 || queue_deletes != 2) return 14;

    coffee_scale_lifecycle_init(&lifecycle);
    if (!coffee_scale_lifecycle_request_start(&lifecycle)) return 16;
    startup_started_us = 123;
    stage_started_us = 456;
    manager_task_handle = (TaskHandle_t)1;
    reset_retryable_start_error(ESP_ERR_NO_MEM);
    if (lifecycle.state != COFFEE_SCALE_DISABLED || lifecycle.start_requested ||
        lifecycle.stage != COFFEE_SCALE_STAGE_MANAGER_TASK ||
        lifecycle.error_code != ESP_ERR_NO_MEM ||
        last_runtime_error != ESP_ERR_NO_MEM ||
        last_runtime_stage != COFFEE_SCALE_STAGE_MANAGER_TASK ||
        startup_started_us || stage_started_us != 789 || manager_task_handle) return 17;
    if (!coffee_scale_lifecycle_request_start(&lifecycle)) return 18;
    return 0;
}

int main(void) {
    int result = allocation_failure_tests();
    if (result != 0) return result;
    result = success_and_retry_tests();
    if (result != 0) return result;
    return 0;
}
'''.replace("@@PRODUCTION@@", production)
        with tempfile.TemporaryDirectory(prefix="coffee-ble-startup-queue-") as temp:
            tmp = Path(temp)
            harness_path = tmp / "ble-queue-test.c"
            executable = tmp / "ble-queue-test"
            harness_path.write_text(harness, encoding="utf-8")
            built = subprocess.run(
                [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "firmware/native_transport"),
                 str(harness_path),
                 *rust_link_args(),
                 "-o", str(executable)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(executable)], text=True, capture_output=True,
                                 check=False)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
