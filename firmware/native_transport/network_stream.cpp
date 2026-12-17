#include "network_stream.h"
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

#if defined(__GNUC__) && !defined(__clang__)
// Keep the linked driver dispatch directly enumerable.
#pragma GCC optimize ("no-jump-tables")
#endif

namespace {
struct Block { uint8_t *bytes; size_t length; };
Block blocks[2] = {};
QueueHandle_t available = nullptr, ready = nullptr;
SemaphoreHandle_t joined = nullptr;
TaskHandle_t receiver = nullptr;
int fd = -1;

void cleanup() {
    for (Block &block : blocks) { heap_caps_free(block.bytes); block = {}; }
    if (available) vQueueDelete(available);
    if (ready) vQueueDelete(ready);
    if (joined) vSemaphoreDelete(joined);
    available = ready = nullptr;
    joined = nullptr;
    fd = -1;
}
}

extern "C" int32_t coffee_body_io(uint8_t op, StreamRead &read, uint64_t &now) {
    int result = 0;
    switch (op) {
    case COFFEE_STREAM_WAIT: {
        int slot;
        result = xQueueReceive(available, &slot, pdMS_TO_TICKS(100)) == pdTRUE ? slot : -1;
        break;
    }
    case COFFEE_STREAM_READ:
        result = recv(fd, blocks[read.slot].bytes + read.offset, read.length, MSG_DONTWAIT);
        if (result < 0)
            result = (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -1 : -2;
        break;
    case COFFEE_STREAM_SELECT: {
        fd_set reads;
        FD_ZERO(&reads);
        FD_SET(fd, &reads);
        timeval wait = {0, 100000};
        result = select(fd + 1, &reads, nullptr, nullptr, &wait);
        if (result < 0 && errno == EINTR) result = 0;
        break;
    }
    case COFFEE_STREAM_SEND:
        blocks[read.slot].length = read.length;
        xQueueSend(ready, &read.slot, portMAX_DELAY);
        break;
    case COFFEE_STREAM_DONE: {
        // The queue holds both leases and a terminal marker even if
        // the consumer abandons a transfer before its first read.
        int end = -1;
        xQueueSend(ready, &end, portMAX_DELAY);
        xSemaphoreGive(joined);
        vTaskSuspend(nullptr);
        return 0;
    }
    }
    now = esp_timer_get_time();
    return result;
}

bool coffee_network_stream_start(int socket_fd, const uint8_t *prefix,
                                 size_t prefix_bytes, uint32_t body_bytes) {
#ifdef LWIP_SELECT_MAXNFDS
    constexpr int limit = LWIP_SELECT_MAXNFDS;
#else
    constexpr int limit = FD_SETSIZE;
#endif
    static_assert(COFFEE_NETWORK_BLOCK_BYTES == 65536 && sizeof(int) == sizeof(int32_t));
    if (socket_fd < 0 || socket_fd >= limit || (prefix_bytes && !prefix) ||
            !coffee_body_begin(prefix_bytes, body_bytes)) return false;
    available = xQueueCreate(2, sizeof(int));
    ready = xQueueCreate(3, sizeof(int));
    joined = xSemaphoreCreateBinary();
    for (Block &block : blocks) {
        block.bytes = static_cast<uint8_t *>(heap_caps_malloc(
            COFFEE_NETWORK_BLOCK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!available || !ready || !joined || !blocks[0].bytes || !blocks[1].bytes) {
        cleanup();
        coffee_body_finish();
        return false;
    }
    fd = socket_fd;
    if (prefix_bytes) memcpy(blocks[0].bytes, prefix, prefix_bytes);
    for (int slot = 0; slot < 2; ++slot) xQueueSend(available, &slot, 0);
    // Socket reception needs no DMA memory. Keep its stack out of the internal
    // heap so concurrent SD writes can allocate their sector bounce buffer.
    if (xTaskCreatePinnedToCoreWithCaps(coffee_body_task, "network_receive", 4096,
            nullptr, 2, &receiver, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        cleanup();
        coffee_body_finish();
        return false;
    }
    return true;
}

bool coffee_network_stream_next(const uint8_t **bytes, size_t *length) {
    if (!bytes || !length || !coffee_body_wait()) return false;
    int slot = -1;
    xQueueReceive(ready, &slot, portMAX_DELAY);
    if (!coffee_body_hold(slot)) return false;
    *bytes = blocks[slot].bytes;
    *length = blocks[slot].length;
    return true;
}

void coffee_network_stream_release() {
    const int slot = coffee_body_release();
    if (slot >= 0) xQueueSend(available, &slot, 0);
}

const char *coffee_network_stream_finish() {
    const int slot = coffee_body_stop();
    if (slot == -2) return "TCP body not active";
    if (slot >= 0) xQueueSend(available, &slot, 0);
    xSemaphoreTake(joined, portMAX_DELAY);
    vTaskDeleteWithCaps(receiver);
    receiver = nullptr;
    cleanup();
    return coffee_body_finish();
}
