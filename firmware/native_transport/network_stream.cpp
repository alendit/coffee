#include "network_stream.h"
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#ifdef ESP_PLATFORM
#include "lwip/sockets.h"
#endif
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

// One platform operation per call. Rust holds the handles and the socket
// lease. Only the receiver calls recv/select, only storage joins it.
extern "C" {
void coffee_body_task(void *);

void *coffee_net_current() {
#if defined(ESP_PLATFORM)
    return xTaskGetCurrentTaskHandle();
#else
    static thread_local uint8_t task;
    return &task;
#endif
}

int coffee_net_limit() {
#ifdef LWIP_SELECT_MAXNFDS
    return LWIP_SELECT_MAXNFDS;
#else
    return FD_SETSIZE;
#endif
}

uint64_t coffee_net_clock() {
    return esp_timer_get_time();
}

void *coffee_net_alloc(size_t bytes) {
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void coffee_net_free(void *block) {
    heap_caps_free(block);
}

QueueHandle_t coffee_net_queue(unsigned slots) {
    return xQueueCreate(slots, sizeof(int32_t));
}

void coffee_net_delete_queue(QueueHandle_t queue) {
    vQueueDelete(queue);
}

bool coffee_net_send(QueueHandle_t queue, int32_t value, bool wait) {
    return xQueueSend(queue, &value, wait ? portMAX_DELAY : 0) == pdTRUE;
}

bool coffee_net_receive(QueueHandle_t queue, int32_t *value, unsigned wait_ms) {
    const TickType_t wait = wait_ms ? pdMS_TO_TICKS(wait_ms) : portMAX_DELAY;
    return xQueueReceive(queue, value, wait) == pdTRUE;
}

TaskHandle_t coffee_net_spawn(void *context) {
    // Socket reception needs no DMA memory. Keep the receiver's stack
    // out of the internal heap used for the SD sector bounce buffer.
    // Include the socket cleanup and unbuffered logging reserve checked
    // against the final ELF, including failures under heap pressure.
    TaskHandle_t task = nullptr;
    if (xTaskCreatePinnedToCoreWithCaps(coffee_body_task, "network_receive",
            5120, context, 2, &task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        return nullptr;
    return task;
}

void coffee_net_park() {
    vTaskSuspend(nullptr);
}

void coffee_net_delete_task(TaskHandle_t task) {
    vTaskDeleteWithCaps(task);
}

int coffee_net_read(int fd, uint8_t *bytes, size_t count) {
    const int result = recv(fd, bytes, count, MSG_DONTWAIT);
    if (result >= 0) return result;
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -1 : -2;
}

int coffee_net_select(int fd) {
    fd_set reads;
    FD_ZERO(&reads);
    FD_SET(fd, &reads);
    timeval wait = {0, 100000};
    // This lease covers exactly one TCP socket, the same lwIP descriptor
    // used by recv. No non-socket VFS driver participates in this wait.
#ifdef ESP_PLATFORM
    const int result = lwip_select(fd + 1, &reads, nullptr, nullptr, &wait);
#else
    const int result = select(fd + 1, &reads, nullptr, nullptr, &wait);
#endif
    return result < 0 && errno == EINTR ? 0 : result;
}
}
