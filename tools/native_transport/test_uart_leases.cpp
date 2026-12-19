// Exercise the real supervisor handoff and Rust worker on one deterministic
// thread. A refused start and an RX error must each release exactly one lease.
#include "uart_worker.h"
#include "generated_commands.h"
#include <cstddef>
#include <cassert>
#include <cstdint>
#include <cstdlib>
constexpr int COFFEE_SUPERVISOR_STACK_BYTES = 4096, COFFEE_PORT_MASK = 3;

enum { ESP_ERR_INVALID_STATE = 1, ESP_ERR_INVALID_ARG, ESP_ERR_NO_MEM,
       ESP_ERR_TIMEOUT, COFFEE_WORKER_STACK_BYTES = 5120, ESP_TASKD_EVENT_PRIO,
       tskNO_AFFINITY, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT };
using BaseType_t = int;
using TaskHandle_t = void *;
constexpr int pdTRUE = 1, pdPASS = 1;
using SemaphoreHandle_t = bool *;
static int created, deleted, alloc, attempt, retries, teardown;
static bool grants[12], cancel, granted;
static int flags, waits, samples;
static int finishes, reads, errors;
static struct {
    SemaphoreHandle_t worker_start[2], worker_done[2], control_lock, tx_locks[2];
    bool *control_events;
    TaskHandle_t supervisor;
    coffee_uart_config_t ports[2];
    char profile_revision[65];
    coffee_control_core_t *control_core;
} coffee_uart;

static int pdMS_TO_TICKS(unsigned ms) { return ms; }
static SemaphoreHandle_t xSemaphoreCreateBinary() {
    ++alloc;
    assert(alloc < 12);
    if (attempt == 0 || (attempt == 1 && alloc == 3)) return nullptr;
    return &grants[alloc];
}
static void vSemaphoreDelete(SemaphoreHandle_t) { ++deleted; }
static bool xSemaphoreGive(SemaphoreHandle_t sem) {
    assert(sem);
    if (attempt == 3 && sem == coffee_uart.worker_start[1]) return false;
    if (*sem) return false;
    *sem = true;
    return true;
}
static bool xSemaphoreTake(SemaphoreHandle_t sem, int) {
    assert(sem);
    if (!*sem) return false;
    *sem = false;
    return true;
}
static void coffee_uart_worker_task(void *) {}
static int xTaskCreatePinnedToCoreWithCaps(void (*)(void *), const char *,
        int, void *arg, int, void **out, int, int) {
    const auto port = reinterpret_cast<uintptr_t>(arg);
    assert(port < 2 && coffee_uart.worker_start[port] && coffee_uart.worker_done[port]);
    assert(!*coffee_uart.worker_start[port] && !*coffee_uart.worker_done[port]);
    if (++created == 1) return 0;
    *out = &created;
    return pdPASS;
}

#include "coffee_uart_lease.inc.h"

static coffee_control_core_t core;
static unsigned restored;
static bool history_locked;
extern "C" {
#include "test_uart_boot.h"
void coffee_history_lock(bool enter) {
    assert(history_locked != enter);
    history_locked = enter;
}
void *coffee_history_allocate(size_t size) { return calloc(1, size); }
void coffee_history_free(void *block) { free(block); }
int32_t coffee_capture_read_pref(const char *space, uint8_t *enabled) {
    assert(!history_locked && !reserved && !boot_claims && !strcmp(space, "coffee_capture"));
    ++restored;
    *enabled = 0;
    return 0;
}
}

static int service(unsigned dir, uint8_t op, coffee_uart_transfer_t *transfer) {
    assert(dir == 1);
    switch (op) {
    case COFFEE_WORKER_IO_TAKE:
        return xSemaphoreTake(coffee_uart.worker_start[dir], 0);
    case COFFEE_WORKER_IO_START: return flags;
    case COFFEE_WORKER_IO_WAIT_START:
        ++waits;
        if (cancel) return 0;
        assert(waits <= 2);
        if (waits == 2) flags = COFFEE_WORKER_IO_COMMITTED;
        return 1;
    case COFFEE_WORKER_IO_SAMPLE: ++samples; return 1;
    case COFFEE_WORKER_IO_STOP: return errors != 0;
    case COFFEE_WORKER_IO_WAIT: return COFFEE_WORKER_IO_DATA;
    case COFFEE_WORKER_IO_READ:
        ++reads;
        return sizeof(transfer->bytes) + 1;
    case COFFEE_WORKER_IO_READ_ERROR: ++errors; return 1;
    case COFFEE_WORKER_IO_REFRESH:
    case COFFEE_WORKER_IO_ENTER:
    case COFFEE_WORKER_IO_LEAVE: return 1;
    case COFFEE_WORKER_IO_FINISH:
        ++finishes;
        return xSemaphoreGive(coffee_uart.worker_done[dir]);
    default: assert(false); return 0;
    }
}

static int frame(unsigned, uint8_t op, coffee_uart_access_t *, coffee_control_event_t *) {
    assert(op == COFFEE_WORKER_IO_BORROW);
    return 0;
}

static int no_tx(unsigned, uint8_t, const coffee_uart_tx_t *, const coffee_control_event_t *) {
    assert(false);
    return 0;
}
extern "C" int coffee_uart_supervisor_io(uint8_t op, unsigned port, uint32_t arg,
                      const coffee_lifecycle_t *view) {
    assert(reserved == COFFEE_PORT_MASK && coffee_uart.supervisor);
    auto &u = coffee_uart;
    switch (op) {
    case COFFEE_PAIR_RESET:
        granted = false;
        waits = samples = 0;
        cancel = attempt == 4;
        flags = attempt == 5 ? COFFEE_WORKER_IO_FAULTED :
            attempt == 6 ? COFFEE_WORKER_IO_STOPPING :
            attempt == 8 ? COFFEE_WORKER_IO_COMMITTED | COFFEE_WORKER_IO_STOPPING : 0;
        return 0;
    case COFFEE_PAIR_TAKE_EVENT: return -1;
    case COFFEE_PAIR_DRAIN_STATE: return COFFEE_ISSUE_DONE;
    case COFFEE_PAIR_ALLOC_START: case COFFEE_PAIR_ALLOC_DONE:
    case COFFEE_PAIR_FREE_START: case COFFEE_PAIR_FREE_DONE:
    case COFFEE_PAIR_SPAWN_WORKER:
        assert(!granted);
        return uart_lease_io(op, port, arg);
    case COFFEE_PAIR_GRANT_WORKER: {
        const int result = uart_lease_io(op, port, arg);
        if (!result && port == 0) {
            // The partner has already parked by the time the owner stops.
            assert(xSemaphoreTake(u.worker_start[0], 0));
            assert(xSemaphoreGive(u.worker_done[0]));
        }
        if (!result && port == 1) granted = true;
        return result;
    }
    case COFFEE_PAIR_PUBLISH:
        if (view->state == COFFEE_STATE_RUNNING)
            assert(granted && view->worker_mask == 3);
        if (view->state == COFFEE_STATE_FAULT && granted && retries == 0)
            assert(view->worker_mask == 2 && view->installed_mask == 3);
        return 0;
    case COFFEE_PAIR_JOIN_WORKER:
        if (port == 1) assert(granted);
        return uart_lease_io(op, port, arg);
    case COFFEE_PAIR_WAIT_OWNER:
        // A second boot request cannot touch an active pair.
        coffee_uart_boot(true);
        assert(launches == 2 && boot_claims == 4 && boot_releases == 1);
        assert(granted && attempt >= 4);
        if (attempt != 4 && attempt != 7)
            coffee_test_uart_worker(1, service, frame, no_tx);
        return 0;
    case COFFEE_PAIR_RETRY_CLEANUP:
        assert((attempt == 4 || attempt == 7) && granted);
        assert(teardown == 2 * attempt && *u.worker_start[1]);
        ++retries;
        coffee_test_uart_worker(1, service, frame, no_tx);
        return 0;
    case COFFEE_PAIR_DELETE_DRIVER:
        if (u.worker_start[port]) assert(!*u.worker_start[port] && !*u.worker_done[port]);
        ++teardown;
        return 0;
    case COFFEE_PAIR_WAIT_RETRY:
        assert(teardown == 2 * (attempt + 1));
        if (attempt < 3) {
            assert(!u.worker_start[0] && !u.worker_done[0]);
            assert(deleted == (attempt == 0 ? 0 : attempt == 1 ? 1 : 3));
        } else {
            assert(created == 3 && deleted == 3 && alloc == 9);
        }
        if (attempt == 4) assert(waits == 1 && !samples && !reads && finishes == 1);
        if (attempt == 5 || attempt == 6) assert(!waits && !samples);
        if (attempt == 7) assert(waits == 2 && reads == 1 && errors == 1 && finishes == 4);
        if (attempt == 8) assert(!waits && reads == 1 && samples && finishes == 5);
        return ++attempt < 9;
    case COFFEE_PAIR_SETUP: case COFFEE_PAIR_ALLOC_COMMANDS:
    case COFFEE_PAIR_ALLOC_SET: case COFFEE_PAIR_ADD_COMMANDS:
    case COFFEE_PAIR_INSTALL_DRIVER: case COFFEE_PAIR_MASK:
    case COFFEE_PAIR_EVENTS_EMPTY: case COFFEE_PAIR_ADD_EVENTS:
    case COFFEE_PAIR_PINS: case COFFEE_PAIR_INVERT: case COFFEE_PAIR_ENABLE:
    case COFFEE_PAIR_DISCARD_RX: case COFFEE_PAIR_SELECT_NEXT:
    case COFFEE_PAIR_COMMANDS_EMPTY: case COFFEE_PAIR_SET_EMPTY:
    case COFFEE_PAIR_REMOVE_EVENTS: case COFFEE_PAIR_REMOVE_COMMANDS:
    case COFFEE_PAIR_FREE_SET: case COFFEE_PAIR_FREE_COMMANDS:
    case COFFEE_PAIR_DRAIN_PORT: case COFFEE_PAIR_STOP_WORKERS:
    case COFFEE_PAIR_COMMIT: case COFFEE_PAIR_FAULT_CODE:
        return 0;
    default: assert(false); return -1;
    }
}

int main() {
    no_profile = true;
    coffee_machine_boot();
    assert(!coffee_uart.control_core && !boot_claims);
    no_profile = false;
    no_memory = true;
    coffee_machine_boot();
    assert(!coffee_uart.control_events && !boot_mutexes);
    no_memory = false;
    no_events = true;
    fail_mutex = 2;
    coffee_machine_boot();
    assert(boot_mutexes == 2 && !coffee_uart.tx_locks[0] && coffee_uart.tx_locks[1]);
    assert(!restored && !boot_claims);
    no_events = false;
    occupied = 1;
    coffee_machine_boot();
    assert(boot_mutexes == 3 && restored == 1 && !reserved && !launches);
    occupied = 2;
    coffee_machine_boot();
    assert(boot_claims == 2 && !boot_releases && !reserved && !launches);
    occupied = 0;
    no_task = true;
    coffee_machine_boot();
    assert(launches == 1 && boot_releases == 1 && !reserved && !coffee_uart.supervisor);
    // The RTOS can run the new task before creation returns. Nine sessions
    // must use the original claim, even after allocation or join failures.
    no_task = false;
    run_early = true;
    coffee_machine_boot();
    coffee_uart_boot(true);
    assert(boot_claims == 4 && launches == 2 && boot_releases == 1 && reserved == 3);
    assert(boot_mutexes == 3 && restored == 1);
    assert(attempt == 9 && retries == 2 && created == 3 && finishes == 5);
}
