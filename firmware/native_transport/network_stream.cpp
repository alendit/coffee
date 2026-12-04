#include "network_stream.h"
#include <atomic>
#include <algorithm>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

namespace {
struct Block { uint8_t *bytes; size_t length; };
Block blocks[2] = {};
QueueHandle_t available = nullptr, ready = nullptr;
SemaphoreHandle_t joined = nullptr;
TaskHandle_t receiver = nullptr;
std::atomic<bool> stop(false);
int fd = -1, held = -1;
uint32_t total = 0;
size_t prefetched = 0;
const char *failure = nullptr;

void receive_task(void *) {
    uint32_t received = 0;
    int64_t started = esp_timer_get_time(), last_data = started;
    while (received < total && !stop.load()) {
        int slot = -1;
        if (xQueueReceive(available, &slot, pdMS_TO_TICKS(100)) != pdTRUE) continue;
        Block &block = blocks[slot];
        size_t wanted = std::min<size_t>(COFFEE_NETWORK_BLOCK_BYTES, total - received);
        block.length = received == 0 ? prefetched : 0;
        while (block.length < wanted && !stop.load()) {
            int64_t now = esp_timer_get_time();
            if (now - started > 120000000 || now - last_data > 10000000) {
                failure = "TCP body receive timed out";
                stop.store(true);
                break;
            }
            int count = recv(fd, block.bytes + block.length,
                             wanted - block.length, MSG_DONTWAIT);
            if (count > 0) {
                block.length += static_cast<size_t>(count);
                last_data = esp_timer_get_time();
            } else if (count == 0) {
                failure = "TCP body ended before Content-Length";
                stop.store(true);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                fd_set reads;
                FD_ZERO(&reads);
                FD_SET(fd, &reads);
                timeval wait = {0, 100000};
                if (select(fd + 1, &reads, nullptr, nullptr, &wait) < 0 && errno != EINTR) {
                    failure = "TCP body select failed";
                    stop.store(true);
                }
            } else {
                failure = "TCP body receive failed";
                stop.store(true);
            }
        }
        if (stop.load()) break;
        received += static_cast<uint32_t>(block.length);
        xQueueSend(ready, &slot, portMAX_DELAY);
    }
    int end = -1;
    // Two buffers plus this sentinel always fit, even if the sink stops early.
    xQueueSend(ready, &end, portMAX_DELAY);
    xSemaphoreGive(joined);
    vTaskSuspend(nullptr);
}
void cleanup() {
    for (Block &block : blocks) { heap_caps_free(block.bytes); block = {}; }
    if (available) vQueueDelete(available);
    if (ready) vQueueDelete(ready);
    if (joined) vSemaphoreDelete(joined);
    available = ready = nullptr;
    joined = nullptr;
    fd = held = -1;
}
}

bool coffee_network_stream_start(int socket_fd, const uint8_t *prefix,
                                 size_t prefix_bytes, uint32_t body_bytes) {
    if (available || socket_fd < 0 || prefix_bytes > body_bytes ||
            prefix_bytes > COFFEE_NETWORK_BLOCK_BYTES || body_bytes == 0) return false;
    available = xQueueCreate(2, sizeof(int));
    ready = xQueueCreate(3, sizeof(int));
    joined = xSemaphoreCreateBinary();
    for (Block &block : blocks) {
        block.bytes = static_cast<uint8_t *>(heap_caps_malloc(
            COFFEE_NETWORK_BLOCK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!available || !ready || !joined || !blocks[0].bytes || !blocks[1].bytes) {
        cleanup();
        return false;
    }
    fd = socket_fd; total = body_bytes; prefetched = prefix_bytes;
    failure = nullptr; held = -1; stop.store(false);
    if (prefix_bytes) memcpy(blocks[0].bytes, prefix, prefix_bytes);
    for (int slot = 0; slot < 2; ++slot) xQueueSend(available, &slot, 0);
    // Socket reception needs no DMA memory. Keep its stack out of the internal
    // heap so concurrent SD writes can allocate their sector bounce buffer.
    if (xTaskCreatePinnedToCoreWithCaps(receive_task, "network_receive", 4096,
            nullptr, 2, &receiver, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        cleanup();
        return false;
    }
    return true;
}

bool coffee_network_stream_next(const uint8_t **bytes, size_t *length) {
    int slot = -1;
    xQueueReceive(ready, &slot, portMAX_DELAY);
    if (slot < 0) return false;
    held = slot;
    *bytes = blocks[slot].bytes; *length = blocks[slot].length;
    return true;
}

void coffee_network_stream_release() {
    if (held >= 0) { xQueueSend(available, &held, 0); held = -1; }
}

const char *coffee_network_stream_finish() {
    stop.store(true);
    coffee_network_stream_release();
    xSemaphoreTake(joined, portMAX_DELAY);
    vTaskDeleteWithCaps(receiver);
    receiver = nullptr;
    const char *result = failure;
    cleanup();
    return result;
}
