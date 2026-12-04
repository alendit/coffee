#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "resource_history.h"
#include "coffee_text.h"

struct ResourceHistoryBuffer {
    uint16_t length;
    uint8_t line[COFFEE_RESOURCE_LOG_LINE_MAX_BYTES];
};

struct ResourceHistoryStatus {
    uint8_t resource_history_state;
    char resource_history_error[64];
    uint32_t resource_history_rows;
    uint32_t resource_history_recovered_tails;
    uint32_t resource_history_dropped;
    uint32_t resource_history_errors;
    uint32_t resource_history_queue_high_water;
    uint64_t resource_history_last_write_us;
    uint64_t resource_history_max_write_us;
};

struct TestQueue {
    ResourceHistoryBuffer *entries[2];
    size_t count;
};

using QueueHandle_t = TestQueue *;
constexpr int pdTRUE = 1;
constexpr int pdFALSE = 0;
QueueHandle_t s_resource_free_queue = nullptr;
QueueHandle_t s_resource_ready_queue = nullptr;
ResourceHistoryStatus s_status = {};
int s_lock = 0;
constexpr char kLogDirectory[] = "/tmp/resource-history-fixture";
static uint64_t test_clock = 100;
static unsigned append_calls = 0;
static unsigned catalog_refreshes = 0;
static bool append_okay = true;
static bool append_recovered_tail = false;

static int xQueueReceive(QueueHandle_t queue, void *output, int wait_ticks) {
    assert(wait_ticks == 0);
    if (queue == nullptr || queue->count == 0) return pdFALSE;
    *static_cast<ResourceHistoryBuffer **>(output) = queue->entries[0];
    for (size_t i = 1; i < queue->count; ++i)
        queue->entries[i - 1] = queue->entries[i];
    --queue->count;
    return pdTRUE;
}

static int xQueueSend(QueueHandle_t queue, const void *input, int wait_ticks) {
    assert(wait_ticks == 0);
    if (queue == nullptr || queue->count == 2) return pdFALSE;
    queue->entries[queue->count++] = *static_cast<ResourceHistoryBuffer *const *>(input);
    return pdTRUE;
}

static uint32_t uxQueueMessagesWaiting(QueueHandle_t queue) {
    return queue == nullptr ? 0 : static_cast<uint32_t>(queue->count);
}

static uint64_t now_us() { return test_clock += 10; }

static void storage_set_operation(const char *) {}

static void refresh_catalog() { ++catalog_refreshes; }

coffee_resource_history_result_t coffee_resource_history_append(
    const char *directory, const uint8_t *line, size_t length) {
    assert(strcmp(directory, kLogDirectory) == 0);
    assert(line != nullptr && length != 0 && line[length - 1] == '\n');
    ++append_calls;
    coffee_resource_history_result_t result = {};
    result.okay = append_okay;
    result.recovered_tail = append_recovered_tail;
    if (!append_okay)
        snprintf(result.error, sizeof(result.error), "fixture SD sync failed");
    return result;
}

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

// RESOURCE_QUEUE_FUNCTIONS

int main() {
    TestQueue free_queue = {}, ready_queue = {};
    ResourceHistoryBuffer buffers[2] = {};
    s_resource_free_queue = &free_queue;
    s_resource_ready_queue = &ready_queue;
    ResourceHistoryBuffer *first = &buffers[0];
    ResourceHistoryBuffer *second = &buffers[1];
    assert(xQueueSend(s_resource_free_queue, &first, 0) == pdTRUE);
    assert(xQueueSend(s_resource_free_queue, &second, 0) == pdTRUE);

    const char row1[] = "{\"sample\":1}\n";
    const char row2[] = "{\"sample\":2}\n";
    assert(coffee_data_plane_resource_submit(row1, sizeof(row1) - 1U));
    assert(coffee_data_plane_resource_submit(row2, sizeof(row2) - 1U));
    assert(s_status.resource_history_queue_high_water == 2);
    char mutated[sizeof(row1)];
    memcpy(mutated, row1, sizeof(row1));
    mutated[2] = 'X';
    assert(memcmp(ready_queue.entries[0]->line, row1, sizeof(row1) - 1U) == 0);
    assert(memcmp(ready_queue.entries[0]->line, mutated, sizeof(row1) - 1U) != 0);

    // A third producer is dropped without blocking or corrupting the queued prefix.
    assert(!coffee_data_plane_resource_submit(row1, sizeof(row1) - 1U));
    assert(s_status.resource_history_dropped == 1);
    assert(ready_queue.count == 2);
    ResourceHistoryBuffer *consumed = resource_history_pop();
    assert(consumed == first);
    resource_history_release(consumed);
    assert(coffee_data_plane_resource_submit(row1, sizeof(row1) - 1U));
    assert(ready_queue.count == 2 && free_queue.count == 0);

    const char missing_delimiter[] = "{\"sample\":3}";
    assert(!coffee_data_plane_resource_submit(missing_delimiter,
                                               sizeof(missing_delimiter) - 1U));
    uint8_t oversized[COFFEE_RESOURCE_LOG_LINE_MAX_BYTES + 1U] = {};
    oversized[sizeof(oversized) - 1U] = '\n';
    assert(!coffee_data_plane_resource_submit(
        reinterpret_cast<const char *>(oversized), sizeof(oversized)));
    assert(s_status.resource_history_dropped == 3);

    append_recovered_tail = true;
    assert(storage_task_resource_history_batch(true));
    assert(append_calls == 1 && catalog_refreshes == 1);
    assert(s_status.resource_history_rows == 1);
    assert(s_status.resource_history_recovered_tails == 1);
    assert(s_status.resource_history_last_write_us == 10);
    assert(s_status.resource_history_max_write_us == 10);
    assert(s_status.resource_history_state == 1);
    assert(s_status.resource_history_error[0] == '\0');

    append_okay = false;
    assert(storage_task_resource_history_batch(true));
    assert(append_calls == 2 && catalog_refreshes == 1);
    assert(s_status.resource_history_rows == 1);
    assert(s_status.resource_history_errors == 1);
    assert(s_status.resource_history_dropped == 4);
    assert(strcmp(s_status.resource_history_error, "fixture SD sync failed") == 0);

    assert(coffee_data_plane_resource_submit(row2, sizeof(row2) - 1U));
    assert(storage_task_resource_history_batch(false));
    assert(append_calls == 2);
    assert(s_status.resource_history_dropped == 5);
    assert(s_status.resource_history_errors == 2);
    assert(free_queue.count == 2 && ready_queue.count == 0);
    puts("PASS resource queue bounded admission and loss accounting");
    return 0;
}
