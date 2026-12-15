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

// The task owns sampling and wake suppression. The adapter only lends the
// display and input peripherals for the duration of a call.
#define COFFEE_TOUCH_IO_OPEN 1U
#define COFFEE_TOUCH_IO_WAIT 2U
#define COFFEE_TOUCH_IO_PAUSE 3U
#define COFFEE_TOUCH_IO_SAMPLE 4U
#define COFFEE_TOUCH_IO_FIRST 5U
#define COFFEE_TOUCH_IO_WAKE 6U
#define COFFEE_TOUCH_IO_COMMIT 7U
#define COFFEE_TOUCH_IO_CLEAR 8U
#define COFFEE_TOUCH_IO_DISCARD 9U
#define COFFEE_TOUCH_IO_READ 10U
#define COFFEE_TOUCH_IO_PAUSED 2U

typedef struct {
    coffee_touch_event_t event;
    uint32_t tick;
    bool awake;
} coffee_touch_turn_t;

#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int (*service)(uint8_t command, coffee_touch_turn_t *turn);
} coffee_touch_driver_t;
void coffee_touch_task(void *driver);

// All history access is serialized with the published display geometry.
bool coffee_touch_history(coffee_touch_event_ring_t *ring, uint8_t command,
                          const coffee_touch_event_t *event, uint32_t after,
                          uint8_t limit, coffee_touch_event_batch_t *batch);
#ifdef __cplusplus
}
#endif

static inline void coffee_touch_event_ring_init(coffee_touch_event_ring_t *ring) {
    (void)coffee_touch_history(ring, COFFEE_TOUCH_IO_CLEAR, NULL, 0, 0, NULL);
}

static inline void coffee_touch_event_ring_discard_pending(
    coffee_touch_event_ring_t *ring) {
    (void)coffee_touch_history(ring, COFFEE_TOUCH_IO_DISCARD, NULL, 0, 0, NULL);
}

static inline bool coffee_touch_event_ring_push(coffee_touch_event_ring_t *ring,
                                                const coffee_touch_event_t *event) {
    return coffee_touch_history(ring, COFFEE_TOUCH_IO_COMMIT, event, 0, 0, NULL);
}

static inline bool coffee_touch_event_ring_read(
    coffee_touch_event_ring_t *ring, uint32_t after_sequence,
    uint8_t limit, coffee_touch_event_batch_t *batch) {
    return coffee_touch_history(ring, COFFEE_TOUCH_IO_READ, NULL, after_sequence,
                                limit, batch);
}

#endif
