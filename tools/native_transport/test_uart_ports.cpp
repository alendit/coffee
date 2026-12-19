#include <cassert>
#include <cstdint>
#include <stddef.h>
#include <deque>
#include <vector>

#include "coffee_profile_metrics.h"
#define SOC_UART_SUPPORT_WAKEUP_INT 1
#define UART_INTR_RXFIFO_FULL (1U << 0)
#define UART_INTR_RXFIFO_TOUT (1U << 1)
#define UART_INTR_RXFIFO_OVF (1U << 2)
#define UART_INTR_BRK_DET (1U << 3)
#define UART_INTR_PARITY_ERR (1U << 4)
#define UART_INTR_WAKEUP (1U << 5)
#define UART_INTR_FRAM_ERR (1U << 6)
#define UART_INTR_CMD_CHAR_DET (1U << 7)
#define UART_INTR_TXFIFO_EMPTY (1U << 8)
#define UART_DATA_5_BITS 5
#define UART_DATA_6_BITS 6
#define UART_DATA_7_BITS 7
#define UART_DATA_8_BITS 8
#define UART_PARITY_DISABLE 0
#define UART_PARITY_EVEN 1
#define UART_PARITY_ODD 2
#define UART_STOP_BITS_1 1
#define UART_STOP_BITS_2 2
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_XTAL 1
#define UART_SCLK_DEFAULT 0
#define UART_PIN_NO_CHANGE -1
#define UART_SIGNAL_RXD_INV (1U << 0)
#define UART_SIGNAL_TXD_INV (1U << 1)

#define UART_DATA 1
#define UART_FRAME_ERR 2
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 3
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2

using BaseType_t = int;
using UBaseType_t = uint32_t;
using esp_err_t = int;
using TickType_t = uint32_t;
using uart_port_t = int;
struct uart_event_t { int type; size_t size; };
#include "uart_worker.h"
struct FakeSet;
struct FakeQueue {
    bool is_command = false;
    bool in_set = false;
    FakeSet *set = nullptr;
    std::deque<uart_event_t> events;
    std::deque<coffee_uart_transfer_t> commands;
};
struct FakeSet {
    std::deque<FakeQueue *> ready;
    FakeQueue *selected = nullptr;
};
using QueueHandle_t = void *;
using QueueSetHandle_t = FakeSet *;
using QueueSetMemberHandle_t = void *;
struct {
    QueueHandle_t events[COFFEE_TRANSPORT_PORTS] = {};
    QueueHandle_t command_queues[COFFEE_TRANSPORT_PORTS] = {};
    QueueSetHandle_t worker_queue_sets[COFFEE_TRANSPORT_PORTS] = {};
    coffee_uart_config_t ports[2];
} coffee_uart;
static std::vector<FakeSet *> known_sets;
static unsigned disable_calls = 0;
static unsigned flush_calls = 0;
static uint32_t last_disabled_mask = 0;
static unsigned operation_sequence = 0;
static unsigned mask_sequence = 0;
static unsigned flush_sequence = 0;
static unsigned add_attempts = 0;
static unsigned remove_attempts = 0;
static unsigned inject_add_remaining = 0;
static bool inject_add_forever = false;
static unsigned inject_remove_remaining = 0;
static bool inject_remove_forever = false;

static void push_unattached_error(FakeQueue *queue) {
    queue->events.push_back(uart_event_t{UART_FRAME_ERR, 0});
}
static void push_member_event(FakeQueue *queue, uart_event_t event) {
    queue->events.push_back(event);
    if (queue->in_set) queue->set->ready.push_back(queue);
}
static esp_err_t uart_disable_intr_mask(int, uint32_t mask) {
    ++disable_calls;
    last_disabled_mask = mask;
    mask_sequence = ++operation_sequence;
    return ESP_OK;
}
static esp_err_t uart_get_buffered_data_len(int, size_t *length) {
    *length = 13;
    return ESP_OK;
}
static esp_err_t uart_flush_input(int) {
    ++flush_calls;
    flush_sequence = ++operation_sequence;
    return ESP_OK;
}
static void state_lock(void) {}
static void state_unlock(void) {}
static BaseType_t xQueueAddToSet(QueueSetMemberHandle_t member,
                                 QueueSetHandle_t queue_set) {
    ++add_attempts;
    FakeQueue *queue = static_cast<FakeQueue *>(member);
    if (!queue->is_command && (inject_add_forever || inject_add_remaining != 0)) {
        if (!inject_add_forever) --inject_add_remaining;
        push_unattached_error(queue);
    }
    if (queue->in_set || !queue->events.empty() || !queue->commands.empty()) {
        return pdFAIL;
    }
    queue->set = queue_set;
    queue->in_set = true;
    return pdPASS;
}
static QueueSetMemberHandle_t xQueueSelectFromSet(QueueSetHandle_t set,
                                                  TickType_t) {
    if (set->ready.empty()) return nullptr;
    set->selected = set->ready.front();
    set->ready.pop_front();
    return set->selected;
}
static BaseType_t xQueueReceive(QueueHandle_t handle, void *out, TickType_t) {
    FakeQueue *queue = static_cast<FakeQueue *>(handle);
    if (queue->in_set) {
        assert(queue->set->selected == queue);
        queue->set->selected = nullptr;
    }
    if (queue->is_command) {
        if (queue->commands.empty()) return pdFALSE;
        *static_cast<coffee_uart_transfer_t *>(out) =
            queue->commands.front();
        queue->commands.pop_front();
    } else {
        if (queue->events.empty()) return pdFALSE;
        *static_cast<uart_event_t *>(out) = queue->events.front();
        queue->events.pop_front();
    }
    return pdTRUE;
}
static BaseType_t xQueueRemoveFromSet(QueueSetMemberHandle_t member,
                                      QueueSetHandle_t) {
    ++remove_attempts;
    // A failed driver install leaves only the command queue attached.
    if (coffee_uart.events[0] || coffee_uart.events[1]) {
        assert(mask_sequence != 0 && flush_sequence > mask_sequence);
    } else {
        assert(static_cast<FakeQueue *>(member)->is_command && !flush_calls);
    }
    FakeQueue *queue = static_cast<FakeQueue *>(member);
    if (!queue->is_command &&
        (inject_remove_forever || inject_remove_remaining != 0)) {
        if (!inject_remove_forever) --inject_remove_remaining;
        push_member_event(queue, uart_event_t{UART_FRAME_ERR, 0});
    }
    if (!queue->in_set || !queue->events.empty() || !queue->commands.empty()) {
        return pdFAIL;
    }
    queue->in_set = false;
    return pdPASS;
}
static UBaseType_t uxQueueMessagesWaiting(QueueHandle_t handle) {
    for (FakeSet *set : known_sets) {
        if (static_cast<void *>(set) == handle) {
            return static_cast<UBaseType_t>(set->ready.size());
        }
    }
    FakeQueue *queue = static_cast<FakeQueue *>(handle);
    return static_cast<UBaseType_t>(queue->is_command ?
        queue->commands.size() : queue->events.size());
}
typedef struct {
    int baud_rate, data_bits, parity, stop_bits, flow_ctrl;
    int rx_flow_ctrl_thresh, source_clk;
} uart_config_t;
typedef struct {
    uint32_t intr_enable_mask;
    uint8_t rx_timeout_thresh;
    uint8_t txfifo_empty_intr_thresh;
    uint8_t rxfifo_full_thresh;
} uart_intr_config_t;
#include <cstring>

static FakeQueue event_queue[2], command_queue[2];
static FakeSet queue_set[2];
static unsigned allocating, grants, retries, destroyed, replayed;
static unsigned deletions, enabled, installed;
static bool cleanup, fail_enable, fail_install;
static uint32_t ticket;
static coffee_command_receipt_t receipt;

static int uart_param_config(int id, uart_config_t *config) {
    allocating = id;
    assert(config->baud_rate == 9600 && config->data_bits == 8);
    return ESP_OK;
}
static void *xQueueCreate(unsigned depth, size_t item_size) {
    assert(depth == 8 && item_size == sizeof(coffee_uart_transfer_t));
    auto &queue = command_queue[allocating];
    queue.is_command = true;
    return &queue;
}
static FakeSet *xQueueCreateSet(unsigned depth) {
    assert(depth == 16);
    return &queue_set[allocating];
}
static void vQueueDelete(void *queue) {
    for (int id = 0; id < 2; ++id) {
        if (queue == &queue_set[id]) {
            assert(!command_queue[id].in_set && !event_queue[id].in_set &&
                   queue_set[id].ready.empty());
            ++destroyed;
            return;
        }
        if (queue == &command_queue[id]) {
            assert(!coffee_uart.worker_queue_sets[id] &&
                   command_queue[id].commands.empty());
            ++destroyed;
            return;
        }
    }
    assert(false);
}
static int uart_driver_install(int id, int rx, int tx, int length, void **out, int) {
    assert(rx == 512 && tx == 0 && length == 8);
    *out = &event_queue[id];
    if (fail_install) return ESP_FAIL;
    ++installed;
    push_member_event(&event_queue[id], uart_event_t{UART_DATA, 3});
    return ESP_OK;
}
static int uart_set_pin(int id, int tx, int rx, int, int) {
    assert(event_queue[id].in_set && tx == 11 + 2*id && rx == 10 + 2*id);
    return ESP_OK;
}
static int uart_set_line_inverse(int, unsigned mask) {
    assert(mask == UART_SIGNAL_RXD_INV);
    return ESP_OK;
}
static int xQueueSend(void *handle, const uart_event_t *event, int) {
    auto queue = static_cast<FakeQueue *>(handle);
    assert(queue->in_set);
    if (queue->events.empty()) {
        assert(event->type == UART_DATA && event->size == 3);
    } else {
        assert(event->type == UART_FRAME_ERR);
    }
    push_member_event(queue, *event);
    ++replayed;
    return pdTRUE;
}
static int uart_intr_config(int id, const uart_intr_config_t *config) {
    assert(!event_queue[id].events.empty() && event_queue[id].in_set);
    assert(config->rxfifo_full_thresh == 1 && config->rx_timeout_thresh == 1);
    assert(config->intr_enable_mask == (UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT |
           UART_INTR_RXFIFO_OVF | UART_INTR_BRK_DET | UART_INTR_PARITY_ERR | UART_INTR_WAKEUP));
    ++enabled;
    return fail_enable ? ESP_FAIL : ESP_OK;
}
static int uart_driver_delete(int id) {
    assert(!coffee_uart.worker_queue_sets[id] && !coffee_uart.command_queues[id]);
    assert(!event_queue[id].in_set && event_queue[id].events.empty());
    ++deletions;
    return cleanup && deletions == 1 ? ESP_FAIL : ESP_OK;
}

#include "coffee_uart_port.inc.h"

static int service(uint8_t op, unsigned port, uint32_t arg, const coffee_lifecycle_t *view) {
    static bool released;
    switch (op) {
    case COFFEE_PAIR_RESET:
        coffee_uart_run_reset_locked();
        return 0;
    case COFFEE_PAIR_ALLOC_START: case COFFEE_PAIR_ALLOC_DONE:
    case COFFEE_PAIR_SPAWN_WORKER:
        return 0;
    case COFFEE_PAIR_GRANT_WORKER:
        assert(enabled == 2 && !fail_enable);
        ++grants;
        return 0;
    case COFFEE_PAIR_WAIT_OWNER:
        if (cleanup) {
            assert(coffee_command_begin(0, 1, 100, true, false, &ticket, &receipt)
                   == COFFEE_ISSUE_ACCEPTED && ticket);
        }
        return 0;
    case COFFEE_PAIR_RETRY_CLEANUP:
        ++retries;
        if (cleanup && retries == 1) {
            assert(!flush_calls && !destroyed && !deletions);
            coffee_uart_transfer_t queued = {};
            queued.id = ticket;
            command_queue[0].commands.push_back(queued);
            queue_set[0].ready.push_back(&command_queue[0]);
            coffee_command_submitted(ticket, true, &receipt);
        } else if (cleanup) {
            assert(retries == 2 && destroyed == 2 && flush_calls == 1);
        } else {
            assert(inject_remove_forever && retries == 1);
            assert(remove_attempts == 4 && !destroyed && flush_calls == 1);
            inject_remove_forever = false;
        }
        return 0;
    case COFFEE_PAIR_STOP_WORKERS:
    case COFFEE_PAIR_JOIN_WORKER: case COFFEE_PAIR_DRAIN_PORT:
        return 0;
    case COFFEE_PAIR_PUBLISH:
        assert(view);
        released = !view->reserved && !view->worker_mask && !view->installed_mask;
        return 0;
    case COFFEE_PAIR_WAIT_RETRY:
        assert(released);
        return 0;
    case COFFEE_PAIR_COMMIT: case COFFEE_PAIR_FAULT_CODE:
        return 0;
    default:
        return uart_port_io(op, port, arg);
    }
}

static void run() {
    known_sets = {&queue_set[0], &queue_set[1]};
    for (int i = 0; i < 2; ++i) {
        coffee_uart.ports[i] = {static_cast<uint8_t>(i), 10+2*i, 11+2*i, 9600, 8, -1, 1, true, false};
    }
    coffee_test_uart_supervisor_ports(service);
    for (int i = 0; i < 2; ++i) {
        assert(!coffee_uart.events[i] && !coffee_uart.worker_queue_sets[i] &&
               !coffee_uart.command_queues[i]);
    }
    if (installed) {
        assert(last_disabled_mask == (COFFEE_UART_DEFAULT_INTR_MASK |
               UART_INTR_FRAM_ERR | UART_INTR_CMD_CHAR_DET));
        assert(mask_sequence < flush_sequence && flush_calls == installed);
    }
}
int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "cleanup")) {
        cleanup = true;
        run();
        assert(retries == 2 && grants == 2 && destroyed == 4 && deletions == 3);
        coffee_command_read(ticket, &receipt);
        assert(receipt.error == COFFEE_ERR_CANCELLED && coffee_commands_settled(3));
    } else if (!strcmp(argv[1], "install")) {
        fail_enable = true;
        run();
        assert(enabled == 1 && !grants && replayed == 1 && destroyed == 2 && deletions == 1);
    } else if (!strcmp(argv[1], "partial")) {
        fail_install = true;
        run();
        assert(!enabled && !grants && !deletions && destroyed == 2 && !flush_calls);
    } else if (!strcmp(argv[1], "full")) {
        inject_add_forever = true;
        run();
        assert(!enabled && !grants && !replayed && destroyed == 2 && deletions == 1);
        assert(add_attempts <= COFFEE_PAIR_EVENT_DEPTH + 2);
    } else {
        inject_add_remaining = 1;
        inject_remove_forever = true;
        run();
        assert(enabled == 2 && grants == 2 && replayed == 3 && retries == 1);
        assert(disable_calls == 4 && destroyed == 4 && deletions == 2);
        coffee_uart_traffic_t stats;
        coffee_uart_traffic_snapshot_locked(&stats);
        assert(stats.rx_buffer_discarded[0] == 13 && stats.rx_buffer_discarded[1] == 13);
        coffee_uart_traffic_event_locked(COFFEE_UART_HEALTH_DISCARD, 0, UINT32_MAX);
        coffee_uart_traffic_snapshot_locked(&stats);
        assert(stats.rx_buffer_discarded[0] == UINT32_MAX);
    }
}
