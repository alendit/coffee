#ifndef COFFEE_STOP_LEARNING_QUEUE_H
#define COFFEE_STOP_LEARNING_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

/* Caller serializes these bounded job-count changes with its existing lock. */
static inline bool coffee_stop_learning_pending_begin(uint32_t *outstanding) {
    if (outstanding == 0 || *outstanding == UINT32_MAX) return false;
    ++*outstanding;
    return true;
}

static inline bool coffee_stop_learning_pending_finish(uint32_t *outstanding) {
    if (outstanding == 0 || *outstanding == 0) return false;
    --*outstanding;
    return true;
}

static inline bool coffee_stop_learning_pending(uint32_t outstanding) {
    return outstanding != 0;
}

#endif
