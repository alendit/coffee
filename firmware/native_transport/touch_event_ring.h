#ifndef COFFEE_TOUCH_EVENT_RING_H
#define COFFEE_TOUCH_EVENT_RING_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define COFFEE_TOUCH_EVENT_CAPACITY 32
#define COFFEE_TOUCH_EVENT_BATCH_MAX 16

typedef struct {
    uint32_t sequence;
    uint64_t at_us;
    int16_t x;
    int16_t y;
    int16_t distance_x;
    int16_t distance_y;
    uint8_t touch_count;
    uint8_t pressed;
    uint8_t was_pressed;
    uint8_t was_released;
    uint8_t was_clicked;
    uint8_t center_button;
    uint8_t display_rotation;
    uint32_t display_geometry_generation;
} coffee_touch_event_t;

typedef struct {
    uint32_t next_sequence;
    uint32_t overwritten;
    uint8_t head;
    uint8_t count;
    coffee_touch_event_t events[COFFEE_TOUCH_EVENT_CAPACITY];
} coffee_touch_event_ring_t;

typedef struct {
    uint32_t newest_sequence;
    uint32_t lost;
    uint8_t display_rotation;
    uint16_t display_width;
    uint16_t display_height;
    uint32_t display_geometry_generation;
    uint8_t count;
    coffee_touch_event_t events[COFFEE_TOUCH_EVENT_BATCH_MAX];
} coffee_touch_event_batch_t;

static inline bool coffee_touch_wake_suppresses_event(
    bool display_awake, bool was_pressed, uint8_t touch_count,
    bool *suppress_until_release) {
    if (suppress_until_release == NULL) return false;
    if (!display_awake && was_pressed) *suppress_until_release = true;
    const bool suppressed = *suppress_until_release;
    if (touch_count == 0) *suppress_until_release = false;
    return suppressed;
}

static inline void coffee_touch_event_ring_init(coffee_touch_event_ring_t *ring) {
    if (ring == NULL) return;
    memset(ring, 0, sizeof(*ring));
    ring->next_sequence = 1;
}

static inline void coffee_touch_event_ring_discard_pending(
    coffee_touch_event_ring_t *ring) {
    if (ring == NULL) return;
    ring->head = 0;
    ring->count = 0;
}

static inline bool coffee_touch_event_ring_push(coffee_touch_event_ring_t *ring,
                                                const coffee_touch_event_t *event) {
    if (ring == NULL || event == NULL || ring->next_sequence == 0 ||
        ring->next_sequence == UINT32_MAX) return false;
    if (ring->count == COFFEE_TOUCH_EVENT_CAPACITY) {
        ring->head = (uint8_t)((ring->head + 1U) % COFFEE_TOUCH_EVENT_CAPACITY);
        --ring->count;
        ++ring->overwritten;
    }
    const uint8_t index = (uint8_t)((ring->head + ring->count) %
                                    COFFEE_TOUCH_EVENT_CAPACITY);
    ring->events[index] = *event;
    ring->events[index].sequence = ring->next_sequence++;
    ++ring->count;
    return true;
}

static inline bool coffee_touch_event_ring_read(
    const coffee_touch_event_ring_t *ring, uint32_t after_sequence,
    uint8_t limit, coffee_touch_event_batch_t *batch) {
    if (ring == NULL || batch == NULL || limit == 0 ||
        limit > COFFEE_TOUCH_EVENT_BATCH_MAX) return false;
    memset(batch, 0, sizeof(*batch));
    batch->newest_sequence = ring->next_sequence == 0 ? UINT32_MAX :
        ring->next_sequence - 1U;
    if (ring->count == 0) return true;
    const uint32_t oldest = ring->events[ring->head].sequence;
    if (after_sequence < oldest && oldest - after_sequence > 1U) {
        batch->lost = oldest - after_sequence - 1U;
        after_sequence = oldest - 1U;
    }
    for (uint8_t i = 0; i < ring->count && batch->count < limit; ++i) {
        const uint8_t index = (uint8_t)((ring->head + i) %
                                        COFFEE_TOUCH_EVENT_CAPACITY);
        const coffee_touch_event_t *event = &ring->events[index];
        if (event->sequence <= after_sequence) continue;
        batch->events[batch->count++] = *event;
    }
    return true;
}

#endif
