#pragma once
#include "display_geometry.h"

// Detached snapshots. Call only while holding the data-plane lock.
struct CoffeeRotationToken {
    uint32_t generation;
    uint8_t rotation;
};
struct CoffeeRotationView {
    coffee_display_geometry_t geometry;
    CoffeeRotationToken requested;
    uint8_t error;
    bool pending;
    bool paused;
};
static_assert(sizeof(CoffeeRotationView) == 24, "rotation view ABI");

extern "C" {
void coffee_rotation_read_locked(CoffeeRotationView *);
bool coffee_rotation_init_locked(uint8_t, bool started, bool display_ready);
bool coffee_rotation_open_locked(uint8_t, int width, int height);
bool coffee_rotation_request_locked(uint8_t, bool started);
uint8_t coffee_rotation_poll_locked();
bool coffee_rotation_begin_locked(const CoffeeRotationToken *, bool touch_ready);
bool coffee_rotation_complete_locked(const CoffeeRotationToken *, bool succeeded);
}

inline CoffeeRotationView display_rotation_locked() {
    CoffeeRotationView result;
    coffee_rotation_read_locked(&result);
    return result;
}
