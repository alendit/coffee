"""Exercise the production shot-query queue's PSRAM allocation and rollback."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from tools.test_ble_startup_queue import extract_function
from tools.data_plane_test_source import data_plane_source_for_test


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


class ShotJobQueueTests(unittest.TestCase):
    def test_production_allocation_preserves_request_capacity_and_can_retry(self):
        compiler = shutil.which("c++")
        if compiler is None:
            self.skipTest("C++ compiler required")
        source = data_plane_source_for_test(__file__, 'test_production_allocation_preserves_request_capacity_and_can_retry')
        depth = re.search(r"constexpr size_t kShotJobQueueDepth = [^;]+;", source).group()
        production = "\n".join(extract_function(source, signature) for signature in (
            "QueueHandle_t create_shot_job_queue()",
            "void delete_shot_job_queue("))
        witness = r'''
#include <cassert>
#include <cstdlib>
#include <stdio.h>
#include "data_plane.h"
struct BaselineCoffeeShotRequest {
    uint8_t kind;
    uint8_t include_archived;
    uint16_t limit;
    uint8_t recording_columns;
    uint8_t exclude_drafts;
    uint32_t job_id;
    uint32_t revision;
    uint32_t offset;
    uint64_t submitted_at_us;
    char id[COFFEE_SHOT_ID_BYTES];
    coffee_shot_recipe_input_t recipe;
    coffee_stop_learning_update_t stop_learning;
    char temperature_learning_profile_key[
        COFFEE_STOP_LEARNING_PROFILE_KEY_BYTES];
};
static_assert(sizeof(coffee_shot_request_t) <=
              sizeof(BaselineCoffeeShotRequest),
              "shot queries must fit the existing queue item budget");
static_assert(offsetof(coffee_shot_request_t, recipe) ==
              offsetof(BaselineCoffeeShotRequest, recipe),
              "statistics payload must not overlap recipe ownership");
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
struct StaticQueue_t { unsigned length; size_t item_bytes; uint8_t *storage; };
using QueueHandle_t = StaticQueue_t *;
static StaticQueue_t s_shot_job_queue_control = {};
static uint8_t *s_shot_job_queue_storage;
static bool fail_allocation, fail_queue;
static int allocations, frees, queue_deletes;
static size_t allocated_bytes;
static void *heap_caps_malloc(size_t bytes, int caps) {
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (fail_allocation) return nullptr;
    ++allocations; allocated_bytes = bytes; return malloc(bytes);
}
static void heap_caps_free(void *storage) { assert(storage); ++frees; free(storage); }
static QueueHandle_t xQueueCreateStatic(unsigned count, size_t item_bytes,
                                      uint8_t *storage, StaticQueue_t *control) {
    if (fail_queue) return nullptr;
    control->length = count; control->item_bytes = item_bytes;
    control->storage = storage; return control;
}
static void vQueueDelete(QueueHandle_t queue) {
    assert(queue == &s_shot_job_queue_control); ++queue_deletes;
}
''' + depth + "\n" + production + r'''
int main() {
    printf("SHOT_REQUEST_BYTES baseline=%zu current=%zu\n",
           sizeof(BaselineCoffeeShotRequest),
           sizeof(coffee_shot_request_t));
    fail_allocation = true;
    assert(create_shot_job_queue() == nullptr && allocations == 0);
    fail_allocation = false; fail_queue = true;
    assert(create_shot_job_queue() == nullptr && allocations == 1 && frees == 1);
    assert(s_shot_job_queue_storage == nullptr);
    fail_queue = false;
    auto queue = create_shot_job_queue();
    assert(queue && queue->length == 8);
    assert(queue->item_bytes == sizeof(coffee_shot_request_t));
    assert(allocated_bytes == 8 * sizeof(coffee_shot_request_t));
    assert(queue->storage == s_shot_job_queue_storage);
    auto active_storage = queue->storage;
    int allocated_before = allocations;
    assert(create_shot_job_queue() == nullptr && allocations == allocated_before);
    assert(queue->storage == active_storage);
    delete_shot_job_queue(queue);
    assert(s_shot_job_queue_storage == nullptr && queue_deletes == 1 && frees == 2);
    queue = create_shot_job_queue();
    assert(queue && allocations == 3);
    delete_shot_job_queue(queue);
    assert(allocations == frees && queue_deletes == 2);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            code = Path(directory) / "queue.cpp"
            binary = Path(directory) / "queue"
            code.write_text(witness)
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", str(NATIVE), str(code), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
