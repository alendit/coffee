#include "touch_event_ring.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
    bool suppress_wake_touch = false;
    assert(coffee_touch_wake_suppresses_event(
        false, true, 1, &suppress_wake_touch));
    assert(suppress_wake_touch);
    assert(coffee_touch_wake_suppresses_event(
        true, false, 2, &suppress_wake_touch));
    assert(coffee_touch_wake_suppresses_event(
        true, false, 1, &suppress_wake_touch));
    assert(coffee_touch_wake_suppresses_event(
        true, false, 0, &suppress_wake_touch));
    assert(!suppress_wake_touch);
    assert(!coffee_touch_wake_suppresses_event(
        true, true, 1, &suppress_wake_touch));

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
    puts("touch event ring: bounded sequence and loss accounting passed");
    return 0;
}
