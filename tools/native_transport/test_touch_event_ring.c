#include "touch_event_ring.h"

#include <assert.h>
#include <stdio.h>

static unsigned tick, commits, first, wakes, pauses;
extern bool coffee_test_take_button(void);
extern void coffee_panel_power(bool awake);

static int sample(uint8_t command, coffee_touch_turn_t *turn) {
    switch (command) {
    case COFFEE_TOUCH_IO_OPEN: return 0;
    case COFFEE_TOUCH_IO_WAIT:
        if (coffee_test_take_button()) {
            assert(tick == 2 || tick == 5);
            ++wakes;
            assert(!coffee_test_take_button());
        }
        if (++tick == 1) return 0; /* rotation not initialized */
        if (tick == 8) return COFFEE_TOUCH_IO_PAUSED;
        return tick == 12 ? -1 : 1;
    case COFFEE_TOUCH_IO_PAUSE: return ++pauses < 2;
    case COFFEE_TOUCH_IO_SAMPLE:
        coffee_panel_power(tick > 2);
        turn->event = (coffee_touch_event_t){
            .touch_count = tick == 5 || tick == 10 ? 0 : (tick == 11 ? 2 : 1),
            .pressed = tick == 2 || tick == 6,
            .was_pressed = tick == 2 || tick == 6,
            .was_released = tick == 4 || tick == 9,
            .center_button = tick == 5,
        };
        return 0;
    case COFFEE_TOUCH_IO_FIRST: assert(tick == 2); ++first; return 0;
    case COFFEE_TOUCH_IO_COMMIT:
        // Neither the wake gesture nor a release across rotation may click.
        assert(tick == 6 || tick == 11);
        ++commits;
        return 0;
    default: assert(false); return -1;
    }
}

int main(void) {
    coffee_touch_driver_t driver = {sample};
    coffee_touch_task(&driver);
    assert(commits == 2 && first == 1 && wakes == 2 && pauses == 2);

    coffee_touch_event_ring_t ring = {0};
    coffee_touch_event_ring_init(&ring);
    for (int i = 0; i < 40; ++i) {
        coffee_touch_event_t event = {0};
        event.at_us = 1000U + (uint64_t)i * 20000U;
        event.x = (int16_t)i;
        event.y = 239;
        event.distance_x = (int16_t)(i - 3);
        event.touch_count = 1;
        event.pressed = 1;
        event.was_pressed = i == 0;
        assert(coffee_touch_event_ring_push(&ring, &event));
    }

    coffee_touch_event_batch_t batch = {0};
    assert(coffee_touch_event_ring_read(&ring, 0, 16, &batch));
    assert(batch.newest_sequence == 40);
    assert(batch.lost == 8);
    assert(batch.count == 16);
    assert(batch.events[0].sequence == 9);
    assert(batch.events[0].x == 8);
    assert(batch.events[0].at_us == 161000U);
    assert(batch.events[15].sequence == 24);

    assert(coffee_touch_event_ring_read(&ring, 24, 16, &batch));
    assert(batch.lost == 0);
    assert(batch.count == 16);
    assert(batch.events[0].sequence == 25);
    assert(batch.events[15].sequence == 40);
    assert(batch.events[15].pressed == 1);

    assert(coffee_touch_event_ring_read(&ring, 1, 2, &batch));
    assert(batch.lost == 7);
    assert(batch.count == 2);
    assert(batch.events[0].sequence == 9);
    assert(batch.events[1].sequence == 10);
    assert(!coffee_touch_event_ring_read(&ring, 0, 0, &batch));
    coffee_touch_event_ring_discard_pending(&ring);
    assert(coffee_touch_event_ring_read(&ring, 0, 16, &batch));
    assert(!batch.count && batch.newest_sequence == 40);
    assert(coffee_touch_event_ring_push(&ring, &(coffee_touch_event_t){.x=333}));
    assert(coffee_touch_event_ring_read(&ring, 39, 2, &batch));
    assert(batch.count == 1 && batch.newest_sequence == 41 && batch.lost == 1);
    assert(batch.events[0].x == 333 && ring.overwritten == 8);
    puts("touch event ring: bounded sequence and loss accounting passed");
    return 0;
}
