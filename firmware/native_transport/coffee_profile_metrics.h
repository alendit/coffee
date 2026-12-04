#ifndef COFFEE_PROFILE_METRICS_H
#define COFFEE_PROFILE_METRICS_H

#include <stdbool.h>
#include <stdint.h>

#define COFFEE_RX_TO_TX_BUCKET_COUNT 6U

typedef struct {
    uint32_t buckets[COFFEE_RX_TO_TX_BUCKET_COUNT];
    uint32_t incomplete;
    uint32_t max_us;
    uint8_t saturated;
} coffee_rx_to_tx_histogram_t;

/* The caller serializes access. A sample measures rx-read to TX FIFO enqueue. */
void coffee_rx_to_tx_histogram_record(coffee_rx_to_tx_histogram_t *histogram,
                                      uint64_t rx_read_us,
                                      uint64_t tx_enqueued_us,
                                      bool complete);

#endif
