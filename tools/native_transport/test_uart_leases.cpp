// Exercise the real supervisor handoff and Rust worker on one deterministic
// thread. A refused start and an RX error must each release exactly one lease.
#include "uart_worker.h"
#include <cassert>
#include <cstdint>

enum { ESP_ERR_INVALID_STATE = 1, ESP_ERR_INVALID_ARG, ESP_ERR_NO_MEM,
       ESP_ERR_TIMEOUT, COFFEE_WORKER_STACK_BYTES = 5120, ESP_TASKD_EVENT_PRIO,
       tskNO_AFFINITY, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT };
using BaseType_t = int;
constexpr int pdTRUE = 1, pdPASS = 1;
using SemaphoreHandle_t = bool *;
static int created, deleted, alloc, fail;
static bool grants[8], start;
static int finishes, reads, errors;
static struct {
    void *events[2], *command_queues[2], *worker_queue_sets[2];
    bool event_queue_in_set[2], command_queue_in_set[2];
    SemaphoreHandle_t worker_start[2], worker_done[2];
    void *workers[2], *parked_workers[2];
} coffee_uart;

static void state_lock() {}
static void state_unlock() {}
static int pdMS_TO_TICKS(unsigned ms) { return ms; }
static SemaphoreHandle_t xSemaphoreCreateBinary() {
    return ++alloc == fail ? nullptr : &grants[alloc];
}
static void vSemaphoreDelete(SemaphoreHandle_t) { ++deleted; }
static bool xSemaphoreGive(SemaphoreHandle_t sem) {
    if (*sem) return false;
    *sem = true;
    return true;
}
static bool xSemaphoreTake(SemaphoreHandle_t sem, int) {
    if (!*sem) return false;
    *sem = false;
    return true;
}
static void coffee_uart_worker_task(void *) {}
static int xTaskCreatePinnedToCoreWithCaps(void (*)(void *), const char *,
        int, void *arg, int, void **out, int, int) {
    assert(reinterpret_cast<uintptr_t>(arg) == 1);
    if (++created == 1) return 0;
    *out = &created;
    return pdPASS;
}

#include "coffee_uart_lease.inc.h"

static int service(unsigned dir, uint8_t op, coffee_uart_transfer_t *transfer) {
    assert(dir == 1);
    switch (op) {
    case COFFEE_WORKER_IO_TAKE:
        return xSemaphoreTake(coffee_uart.worker_start[dir], 0);
    case COFFEE_WORKER_IO_START: return start;
    case COFFEE_WORKER_IO_SAMPLE: return 1;
    case COFFEE_WORKER_IO_STOP: return errors != 0;
    case COFFEE_WORKER_IO_WAIT: return COFFEE_WORKER_IO_DATA;
    case COFFEE_WORKER_IO_READ:
        ++reads;
        return sizeof(transfer->bytes) + 1;
    case COFFEE_WORKER_IO_READ_ERROR: ++errors; return 1;
    case COFFEE_WORKER_IO_SERVICE: return 1;
    case COFFEE_WORKER_IO_FINAL:
    case COFFEE_WORKER_IO_ENTER:
    case COFFEE_WORKER_IO_LEAVE: return 1;
    case COFFEE_WORKER_IO_FINISH:
        ++finishes;
        return xSemaphoreGive(coffee_uart.worker_done[dir]);
    default: assert(false); return 0;
    }
}

int main() {
    auto &u = coffee_uart;
    u.events[1] = u.command_queues[1] = u.worker_queue_sets[1] = &alloc;
    u.event_queue_in_set[1] = u.command_queue_in_set[1] = true;
    fail = 2;
    assert(idf_create_worker(nullptr, 1) == ESP_ERR_NO_MEM && deleted == 1);
    assert(idf_create_worker(nullptr, 1) == ESP_ERR_NO_MEM && deleted == 3);
    assert(!u.workers[1] && !u.parked_workers[1]);
    assert(idf_create_worker(nullptr, 1) == 0);
    assert(idf_join_worker(nullptr, 1, 25) == ESP_ERR_TIMEOUT);
    assert(u.workers[1] && idf_create_worker(nullptr, 1) == ESP_ERR_INVALID_STATE);
    coffee_test_uart_worker(1, service);
    assert(finishes == 1 && reads == 0 && idf_join_worker(nullptr, 1, 25) == 0);
    assert(!u.workers[1]);
    start = true;
    assert(idf_create_worker(nullptr, 1) == 0 && created == 2);
    assert(idf_join_worker(nullptr, 1, 0) == ESP_ERR_TIMEOUT);
    coffee_test_uart_worker(1, service);
    assert(reads == 1 && errors == 1 && finishes == 2);
    assert(idf_join_worker(nullptr, 1, 25) == 0 && !u.workers[1]);
}
