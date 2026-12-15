#pragma once
#include "transport_core.h"

// The directional worker owns this transfer until the end of one lease.
// A board operation cannot retain the input, buffer or any queue member.
typedef struct {
    uint64_t rx_us;
    uint32_t length;
    uint8_t bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
} coffee_uart_transfer_t;

#define COFFEE_WORKER_IO_TAKE 1U
#define COFFEE_WORKER_IO_START 2U
#define COFFEE_WORKER_IO_SAMPLE 3U
#define COFFEE_WORKER_IO_STOP 4U
#define COFFEE_WORKER_IO_WAIT 5U
#define COFFEE_WORKER_IO_READ 6U
#define COFFEE_WORKER_IO_FORWARD 7U
#define COFFEE_WORKER_IO_POLL 8U
#define COFFEE_WORKER_IO_SERVICE 9U
#define COFFEE_WORKER_IO_FAULT 10U
#define COFFEE_WORKER_IO_FINISH 11U
#define COFFEE_WORKER_IO_IDLE 12U
#define COFFEE_WORKER_IO_COMMAND 13U
#define COFFEE_WORKER_IO_DATA 14U
#define COFFEE_WORKER_IO_OTHER 15U
#define COFFEE_WORKER_IO_RX_ERROR 16U
#define COFFEE_WORKER_IO_BAD_MEMBER 17U
#define COFFEE_WORKER_IO_READ_ERROR 18U

#ifdef __cplusplus
extern "C" {
#endif
#ifdef ESP_PLATFORM
void coffee_uart_worker_task(void *direction);
bool coffee_uart_lock_target_port(void *context, uint32_t wait_steps);
void coffee_uart_unlock_target_port(void *context);
int coffee_uart_write_fifo_some(void *context, const uint8_t *bytes, size_t length);
bool coffee_uart_abort_tx_on_fault(void *context);
void coffee_uart_pause_one_tick(void *context);
void coffee_uart_finish_target_write(void *context,
                                     coffee_forward_result_t result,
                                     size_t enqueued);
int coffee_uart_worker_io(unsigned direction, uint8_t operation,
                          coffee_uart_transfer_t *transfer);
#else
typedef int (*coffee_uart_worker_fn)(unsigned, uint8_t, coffee_uart_transfer_t *);
void coffee_test_uart_worker(unsigned direction, coffee_uart_worker_fn service);
#endif
#ifdef __cplusplus
}
#endif
