// Execute upstream run_uart_pair and the Rust supervisor with identical
// partial installs, delayed joins, failed drains, and asynchronous faults.
#define coffee_lifecycle_init upstream_coffee_lifecycle_init
#define coffee_lifecycle_fault upstream_coffee_lifecycle_fault
#define coffee_lifecycle_start_with_snapshot upstream_coffee_lifecycle_start_with_snapshot
#define coffee_lifecycle_stop upstream_coffee_lifecycle_stop
#include "uart_worker.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { COFFEE_WORKER_TIMEOUT_MS = 2500, COFFEE_TX_DRAIN_TIMEOUT_MS = 500,
       COFFEE_OWNER_RETRY_DELAY_MS = 100, COFFEE_EVENT_WORKERS_START = 1,
       COFFEE_EVENT_OWNER_STOP = 4, COFFEE_EVENT_OWNER_FAULT = 8,
       portMAX_DELAY = 0, pdTRUE = 1, pdFALSE = 0 };
typedef unsigned EventBits_t;
#define pdMS_TO_TICKS(n) (n)
static struct {
    coffee_lifecycle_t lifecycle;
    uint8_t async_fault;
    bool stop_requested, start_committed;
    uint32_t run_generation, capture_sequence, control_events;
    char runtime_id[2];
    int ports[2];
} coffee_uart;
typedef struct { uint32_t cols[13]; } row;
static row trials[2][128];
static unsigned side, used, failures, event, cycle;
static int step(uint8_t op, unsigned port, uint32_t timeout, const coffee_lifecycle_t *s) {
    if (op == COFFEE_PAIR_RESET) {
        coffee_uart.async_fault = 0;
        coffee_uart.stop_requested = false;
        return 0;
    }
    if (op == COFFEE_PAIR_WAIT_RETRY) {
        assert(timeout == 5000);
        return ++cycle < 2;
    }
    if (op == COFFEE_PAIR_FAULT_CODE) return coffee_uart.async_fault;
    if (op == COFFEE_PAIR_ENDED) return 0;
    assert(used < 128);
    row *r = &trials[side][used++];
    *r = (row){{op, port, timeout}};
    if (op == COFFEE_PAIR_PUBLISH) {
        assert(s);
        *r = (row){{op, port, timeout, s->state, s->installed_mask, s->worker_mask,
                     s->reserved, s->fault_latched, s->tx_drain_complete,
                     s->tx_wire_completion_unknown, s->abandoned_bytes, s->last_error}};
    }
    if (op == COFFEE_PAIR_WAIT_OWNER) {
        if (event & 1) coffee_uart.async_fault = COFFEE_ERR_TX_STALLED;
        return !!(event & 2);
    }
    if (op == COFFEE_PAIR_JOIN_WORKER && (event & 4)) coffee_uart.async_fault = COFFEE_ERR_CANCELLED;
    unsigned bit;
    switch (op) {
    case COFFEE_PAIR_RESERVE: bit = 0; break;
    case COFFEE_PAIR_INSTALL_PORT: bit = 1 + port; break;
    case COFFEE_PAIR_CREATE_WORKER: bit = 3 + port; break;
    case COFFEE_PAIR_JOIN_WORKER: bit = 5 + port; break;
    case COFFEE_PAIR_DRAIN_PORT: bit = 7 + port; break;
    case COFFEE_PAIR_DELETE_PORT: bit = 9 + port; break;
    default: return 0;
    }
    if (!(failures & (1u << bit))) return 0;
    failures &= ~(1u << bit);
    return op == COFFEE_PAIR_INSTALL_PORT && (event & 8) ? COFFEE_INSTALL_PARTIAL : -1;
}

static int reserve(void *ctx) { return step(COFFEE_PAIR_RESERVE, 0, 0, NULL); }
static int install(void *ctx, unsigned port, const void *cfg) {
    assert(cfg == &coffee_uart.ports[port]);
    return step(COFFEE_PAIR_INSTALL_PORT, port, 0, NULL);
}
static int create_worker(void *ctx, unsigned port) { return step(COFFEE_PAIR_CREATE_WORKER, port, 0, NULL); }
static void stop(void *ctx) { step(COFFEE_PAIR_STOP_WORKERS, 0, 0, NULL); }
static int join(void *ctx, unsigned port, uint32_t ms) { return step(COFFEE_PAIR_JOIN_WORKER, port, ms, NULL); }
static int drain(void *ctx, unsigned port, uint32_t ms) { return step(COFFEE_PAIR_DRAIN_PORT, port, ms, NULL); }
static int detach(void *ctx, unsigned port) { return step(COFFEE_PAIR_DELETE_PORT, port, 0, NULL); }
static void release(void *ctx) { step(COFFEE_PAIR_RELEASE, 0, 0, NULL); }
static const coffee_lifecycle_ops_t coffee_idf_ops = {
    reserve, install, create_worker, stop, join, drain, detach, release
};
static void publish_lifecycle_view(void *ctx, const coffee_lifecycle_t *v) {
    step(COFFEE_PAIR_PUBLISH, 0, 0, v);
}
static void publish_lifecycle(void) { publish_lifecycle_view(NULL, &coffee_uart.lifecycle); }
static bool lifecycle_resources_remain(void) {
    const coffee_lifecycle_t *s = &coffee_uart.lifecycle;
    return s->reserved || s->installed_mask || s->worker_mask;
}
static void state_lock(void) {}
static void state_unlock(void) {}
static void capture_lock(void) {}
static void capture_unlock(void) {}
static void request_workers_stop(void) { stop(NULL); }
static void vTaskDelay(unsigned ms) { step(COFFEE_PAIR_RETRY_CLEANUP, 0, ms, NULL); }
static void xEventGroupSetBits(unsigned q, unsigned mask) { step(COFFEE_PAIR_COMMIT, 0, 0, NULL); }
static unsigned xEventGroupWaitBits(unsigned q, unsigned mask, int clear, int all, int ms) {
    return step(COFFEE_PAIR_WAIT_OWNER, 0, 0, NULL) ? COFFEE_EVENT_OWNER_FAULT : COFFEE_EVENT_OWNER_STOP;
}
static uint64_t esp_timer_get_time(void) { return 100; }
static void coffee_data_plane_stop_input_run_begin(unsigned gen, uint64_t now, unsigned seq) {}
static void coffee_data_plane_stop_input_run_invalidate(unsigned gen) {}
#include "upstream_uart_supervisor.inc"

int main(void) {
    unsigned cases = 0;
    for (event = 0; event < 16; ++event) {
        for (unsigned mask = 0; mask < 2048; ++mask) {
            unsigned baseline = 0;
            for (side = 0; side < 2; ++side) {
                failures = mask;
                used = cycle = 0;
                memset(&coffee_uart, 0, sizeof(coffee_uart));
                if (!side) {
                    coffee_lifecycle_init(&coffee_uart.lifecycle);
                    do {
                        step(COFFEE_PAIR_RESET, 0, 0, NULL);
                        run_uart_pair();
                    } while (step(COFFEE_PAIR_WAIT_RETRY, 0, 5000, NULL));
                    baseline = used;
                } else {
                    coffee_test_uart_supervisor(step);
                    if (used != baseline || memcmp(trials[0], trials[1], used * sizeof(row))) {
                        fprintf(stderr, "UART trace mismatch event=%u mask=%u rows=%u/%u\n",
                                event, mask, used, baseline);
                        return 1;
                    }
                }
            }
            ++cases;
        }
    }
    printf("PASS UART supervisor, %u two-run operation and state traces\n", cases);
}
