#pragma once
#include "control_core.h"
#include "uart_run.h"
#include "generated_commands.h"

// A queue copies the same bounded record the worker uses for RX. A
// driver cannot retain any pointer after the synchronous operation.
// time_us is the RX time on stock input and the first FIFO time on send.
typedef struct {
    uint64_t time_us;
    uint32_t id;
    uint32_t run_generation;
    uint32_t length;
    uint8_t direction;
    uint8_t fault;
    uint8_t bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
} coffee_uart_transfer_t;

#define COFFEE_WORKER_IO_TAKE 1U
#define COFFEE_WORKER_IO_START 2U
#define COFFEE_WORKER_IO_SAMPLE 3U
#define COFFEE_WORKER_IO_STOP 4U
#define COFFEE_WORKER_IO_WAIT 5U
#define COFFEE_WORKER_IO_READ 6U
#define COFFEE_WORKER_IO_CLOCK 7U
#define COFFEE_WORKER_IO_POLL 8U
#define COFFEE_WORKER_IO_REFRESH 9U
#define COFFEE_WORKER_IO_FAULT 10U
#define COFFEE_WORKER_IO_FINISH 11U
#define COFFEE_WORKER_IO_IDLE 12U
#define COFFEE_WORKER_IO_COMMAND 13U
#define COFFEE_WORKER_IO_DATA 14U
#define COFFEE_WORKER_IO_OTHER 15U
#define COFFEE_WORKER_IO_RX_ERROR 16U
#define COFFEE_WORKER_IO_BAD_MEMBER 17U
#define COFFEE_WORKER_IO_READ_ERROR 18U
#define COFFEE_WORKER_IO_ENTER 19U
#define COFFEE_WORKER_IO_LEAVE 20U
#define COFFEE_WORKER_IO_CLEANUP 21U
#define COFFEE_WORKER_IO_RUNNING 22U
#define COFFEE_WORKER_IO_TX_FAULT 24U
#define COFFEE_WORKER_IO_PUBLISH 25U
#define COFFEE_WORKER_IO_CANCEL 26U
#define COFFEE_WORKER_IO_PAUSE 27U
#define COFFEE_WORKER_IO_DROPPED 28U
#define COFFEE_WORKER_IO_STEAM 29U
#define COFFEE_WORKER_IO_WAIT_START 30U
#define COFFEE_WORKER_IO_BORROW 31U
#define COFFEE_WORKER_IO_RETURN 32U
#define COFFEE_WORKER_IO_STOP_FAILED 36U
#define COFFEE_WORKER_IO_TX_BAUD 37U
#define COFFEE_WORKER_IO_TX_TICKS 38U
#define COFFEE_WORKER_IO_TX_LOCK 39U
#define COFFEE_WORKER_IO_TX_UNLOCK 40U
#define COFFEE_WORKER_IO_TX_WRITE 41U
#define COFFEE_WORKER_IO_TX_STATE 42U
#define COFFEE_WORKER_IO_TX_ENTER 43U
#define COFFEE_WORKER_IO_TX_LEAVE 44U
#define COFFEE_WORKER_IO_TX_RAW 50U
#define COFFEE_WORKER_IO_TX_CONTROL 51U
// START returns one snapshot of the supervisor state.
#define COFFEE_WORKER_IO_COMMITTED 1U
#define COFFEE_WORKER_IO_STOPPING 2U
#define COFFEE_WORKER_IO_FAULTED 4U

#ifdef __cplusplus
extern "C" {
#endif
uint64_t coffee_uart_command_io(uint8_t op, coffee_uart_transfer_t *item, void **handle);
#ifdef ESP_PLATFORM
uint8_t coffee_command_submit(unsigned direction, const uint8_t *bytes, size_t length,
                              coffee_command_receipt_t *out);
#else
typedef uint64_t (*coffee_uart_submit_fn)(uint8_t, coffee_uart_transfer_t *, void **);
uint8_t coffee_command_submit(unsigned direction, const uint8_t *bytes, size_t length,
                              coffee_command_receipt_t *out, coffee_uart_submit_fn io);
#endif

// The supervisor alone calls the synchronous driver. Only PUBLISH may
// borrow a view. No adapter can mutate the live lifecycle or retain a view.
#define COFFEE_PAIR_RESET 1U
#define COFFEE_PAIR_RESERVE 2U
#define COFFEE_PAIR_INSTALL_PORT 3U
#define COFFEE_PAIR_CREATE_WORKER 4U
#define COFFEE_PAIR_STOP_WORKERS 5U
#define COFFEE_PAIR_JOIN_WORKER 6U
#define COFFEE_PAIR_DRAIN_PORT 7U
#define COFFEE_PAIR_DELETE_PORT 8U
#define COFFEE_PAIR_RELEASE 9U
#define COFFEE_PAIR_PUBLISH 10U
#define COFFEE_PAIR_COMMIT 11U
#define COFFEE_PAIR_WAIT_OWNER 12U
#define COFFEE_PAIR_FAULT_CODE 13U
#define COFFEE_PAIR_RETRY_CLEANUP 14U
#define COFFEE_PAIR_WAIT_RETRY 16U
#define COFFEE_PAIR_EVENT_DEPTH 8U
#define COFFEE_PAIR_SETUP 17U
#define COFFEE_PAIR_ALLOC_COMMANDS 18U
#define COFFEE_PAIR_ALLOC_SET 19U
#define COFFEE_PAIR_ADD_COMMANDS 20U
#define COFFEE_PAIR_INSTALL_DRIVER 21U
#define COFFEE_PAIR_MASK 22U
#define COFFEE_PAIR_TAKE_EVENT 23U
#define COFFEE_PAIR_EVENTS_EMPTY 24U
#define COFFEE_PAIR_ADD_EVENTS 25U
#define COFFEE_PAIR_PINS 26U
#define COFFEE_PAIR_INVERT 27U
#define COFFEE_PAIR_REPLAY 28U
#define COFFEE_PAIR_ENABLE 29U
#define COFFEE_PAIR_DISCARD_RX 30U
#define COFFEE_PAIR_SELECT_NEXT 31U
#define COFFEE_PAIR_TAKE_COMMAND 32U
#define COFFEE_PAIR_COMMANDS_EMPTY 33U
#define COFFEE_PAIR_SET_EMPTY 34U
#define COFFEE_PAIR_REMOVE_EVENTS 35U
#define COFFEE_PAIR_REMOVE_COMMANDS 36U
#define COFFEE_PAIR_FREE_SET 37U
#define COFFEE_PAIR_FREE_COMMANDS 38U
#define COFFEE_PAIR_DELETE_DRIVER 39U
#define COFFEE_PAIR_DRAIN_STATE 40U
#define COFFEE_PAIR_ALLOC_START 41U
#define COFFEE_PAIR_ALLOC_DONE 42U
#define COFFEE_PAIR_FREE_START 43U
#define COFFEE_PAIR_FREE_DONE 44U
#define COFFEE_PAIR_SPAWN_WORKER 45U
#define COFFEE_PAIR_GRANT_WORKER 46U

void coffee_uart_boot(bool profile_ready);
void coffee_uart_supervisor_task(void *arg);
int coffee_uart_supervisor_io(uint8_t operation, unsigned port,
                               uint32_t timeout_ms, const coffee_lifecycle_t *view);
#ifndef ESP_PLATFORM
typedef int (*coffee_uart_supervisor_fn)(uint8_t, unsigned, uint32_t,
                                         const coffee_lifecycle_t *);
void coffee_test_uart_supervisor(coffee_uart_supervisor_fn service);
void coffee_test_uart_supervisor_ports(coffee_uart_supervisor_fn service);
#endif

// Only BORROW returns pointers. They expire on RETURN. Event buffers
// are detached and passed only to synchronous transmission operations.
typedef struct {
    uint64_t time_us;
    coffee_control_core_t *core;
    coffee_control_request_ledger_t *ledger;
} coffee_uart_access_t;

// All loans last one driver operation. Only WRITE and RAW borrow bytes.
typedef struct {
    uint64_t rx_us, end_us, wait_us;
    const uint8_t *bytes;
    size_t length, count;
    uint32_t target, ticks;
    uint8_t origin, flags;
    bool complete, measured, enqueued;
} coffee_uart_tx_t;

#ifdef ESP_PLATFORM
int coffee_uart_frame_io(unsigned direction, uint8_t operation,
                         coffee_uart_access_t *access, coffee_control_event_t *event);
void coffee_uart_worker_task(void *direction);
int coffee_uart_tx_io(unsigned direction, uint8_t operation,
                      const coffee_uart_tx_t *tx, const coffee_control_event_t *event);
int coffee_uart_worker_io(unsigned direction, uint8_t operation,
                          coffee_uart_transfer_t *transfer);
#else
typedef int (*coffee_uart_worker_fn)(unsigned, uint8_t, coffee_uart_transfer_t *);
typedef int (*coffee_uart_frame_fn)(unsigned, uint8_t, coffee_uart_access_t *, coffee_control_event_t *);
typedef int (*coffee_uart_tx_fn)(unsigned, uint8_t, const coffee_uart_tx_t *, const coffee_control_event_t *);
void coffee_test_uart_worker(unsigned direction, coffee_uart_worker_fn service,
                             coffee_uart_frame_fn control, coffee_uart_tx_fn tx);
#endif
#ifdef __cplusplus
}
#endif
