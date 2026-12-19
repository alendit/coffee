#ifndef COFFEE_PROFILE_METRICS_H
#define COFFEE_PROFILE_METRICS_H

#include <stdbool.h>
#include <stdint.h>

#define COFFEE_UART_BUCKET_COUNT 6U

typedef struct {
    uint32_t buckets[COFFEE_UART_BUCKET_COUNT];
    uint32_t incomplete;
    uint32_t max_us;
    uint8_t saturated;
} coffee_rx_to_tx_histogram_t;

typedef struct {
    uint32_t rx_bytes[2];
    uint32_t tx_fifo_bytes[2];
    coffee_rx_to_tx_histogram_t rx_to_tx_fifo[2];
    uint32_t generated_command_count;
    uint32_t generated_bytes_requested[2];
    uint32_t generated_bytes_enqueued[2];
    uint32_t target_write_lock_timeouts;
    uint32_t abandoned_bytes;
    uint32_t worker_stack_min_free_bytes;
    uint32_t rx_buffer_discarded[2];
    uint32_t read_errors;
    uint32_t rx_overruns;
    uint32_t framing_errors;
    uint32_t parity_errors;
    uint32_t worker_errors;
} coffee_uart_traffic_t;

#ifdef __cplusplus
extern "C" {
#endif
// These driver observations are recorded under the UART state lock.
#define COFFEE_UART_HEALTH_STACK 1U
#define COFFEE_UART_HEALTH_DISCARD 2U
#define COFFEE_UART_HEALTH_READ 3U
#define COFFEE_UART_HEALTH_OVERRUN 4U
#define COFFEE_UART_HEALTH_FRAME 5U
#define COFFEE_UART_HEALTH_PARITY 6U
#define COFFEE_UART_HEALTH_FAULT 7U
void coffee_uart_traffic_event_locked(uint8_t kind, unsigned port, uint32_t value);
void coffee_uart_traffic_reset_locked(void);
void coffee_uart_traffic_snapshot_locked(coffee_uart_traffic_t *snapshot);
#ifndef ESP_PLATFORM
void coffee_rx_to_tx_histogram_record(coffee_rx_to_tx_histogram_t *histogram,
                                      uint64_t rx_read_us,
                                      uint64_t tx_enqueued_us,
                                      bool complete);
#endif
#ifdef __cplusplus
}
#endif

#endif
