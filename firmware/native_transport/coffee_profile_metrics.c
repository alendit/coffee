#include "coffee_profile_metrics.h"

#include <limits.h>
#include <stddef.h>

static void increment_saturated(uint32_t *value, uint8_t *saturated) {
    if (*value != UINT32_MAX) {
        ++*value;
    } else {
        *saturated = 1;
    }
}

void coffee_rx_to_tx_histogram_record(coffee_rx_to_tx_histogram_t *histogram,
                                      uint64_t rx_read_us,
                                      uint64_t tx_enqueued_us,
                                      bool complete) {
    if (histogram == NULL || rx_read_us == 0) {
        return;
    }
    if (!complete || tx_enqueued_us < rx_read_us) {
        increment_saturated(&histogram->incomplete, &histogram->saturated);
        return;
    }

    const uint64_t elapsed_us = tx_enqueued_us - rx_read_us;
    const uint32_t duration_us = elapsed_us > UINT32_MAX ? UINT32_MAX :
                                 (uint32_t)elapsed_us;
    if (elapsed_us > UINT32_MAX) {
        histogram->saturated = 1;
    }
    uint32_t bucket;
    if (duration_us <= 100U) {
        bucket = 0;
    } else if (duration_us <= 250U) {
        bucket = 1;
    } else if (duration_us <= 500U) {
        bucket = 2;
    } else if (duration_us <= 1000U) {
        bucket = 3;
    } else if (duration_us <= 2500U) {
        bucket = 4;
    } else {
        bucket = 5;
    }

    increment_saturated(&histogram->buckets[bucket], &histogram->saturated);
    if (duration_us > histogram->max_us) {
        histogram->max_us = duration_us;
    }
}
