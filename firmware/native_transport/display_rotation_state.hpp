#ifndef COFFEE_DISPLAY_ROTATION_STATE_HPP
#define COFFEE_DISPLAY_ROTATION_STATE_HPP

#include "display_geometry.h"

namespace coffee_display_rotation {

struct State {
    uint8_t requested_rotation;
    uint32_t request_generation;
    uint32_t apply_generation;
    uint8_t apply_rotation;
    bool apply_in_progress;
    bool pending;
    bool pause_requested;
    bool touch_paused;
    uint8_t error;

    State()
        : requested_rotation(COFFEE_DISPLAY_DEFAULT_ROTATION),
          request_generation(0), apply_generation(0),
          apply_rotation(COFFEE_DISPLAY_DEFAULT_ROTATION),
          apply_in_progress(false), pending(false), pause_requested(false),
          touch_paused(false), error(COFFEE_DISPLAY_ROTATION_ERROR_NONE) {}
};

struct ApplyToken {
    uint32_t generation;
    uint8_t rotation;
};

inline void initialize(State *state, uint8_t rotation) {
    if (state == nullptr) return;
    state->requested_rotation = rotation;
    state->request_generation = 1;
    state->apply_generation = 0;
    state->apply_rotation = rotation;
    state->apply_in_progress = false;
    state->pending = false;
    state->pause_requested = false;
    state->touch_paused = false;
    state->error = COFFEE_DISPLAY_ROTATION_ERROR_NONE;
}

inline void request(State *state, uint8_t rotation, uint8_t applied_rotation,
                    bool touch_ready) {
    if (state == nullptr) return;
    ++state->request_generation;
    if (state->request_generation == 0) ++state->request_generation;
    state->requested_rotation = rotation;
    // An apply already in flight may change the physical geometry even when
    // this latest request matches the geometry observed before that apply.
    state->pending = state->apply_in_progress ||
        rotation != applied_rotation;
    state->pause_requested = state->pending && touch_ready;
    state->error = COFFEE_DISPLAY_ROTATION_ERROR_NONE;
}

inline bool poll_touch_pause(State *state) {
    if (state == nullptr) return false;
    if (state->pause_requested) state->touch_paused = true;
    else if (state->touch_paused) state->touch_paused = false;
    return state->pause_requested;
}

inline bool begin_apply(State *state, uint32_t expected_generation,
                        uint8_t expected_rotation, bool touch_ready,
                        ApplyToken *token) {
    if (state == nullptr || token == nullptr || state->apply_in_progress ||
        !state->pending || state->request_generation != expected_generation ||
        state->requested_rotation != expected_rotation ||
        (touch_ready && !state->touch_paused)) {
        return false;
    }
    state->apply_in_progress = true;
    state->apply_generation = state->request_generation;
    state->apply_rotation = state->requested_rotation;
    token->generation = state->apply_generation;
    token->rotation = state->apply_rotation;
    return true;
}

inline bool complete_apply(State *state, const ApplyToken &token,
                           uint8_t applied_rotation, bool succeeded,
                           bool touch_ready, bool *notify_touch) {
    if (state == nullptr || notify_touch == nullptr ||
        !state->apply_in_progress ||
        state->apply_generation != token.generation ||
        state->apply_rotation != token.rotation) {
        return false;
    }
    *notify_touch = false;
    state->apply_in_progress = false;
    const bool has_newer_request =
        state->request_generation != token.generation;
    if (!succeeded && !has_newer_request) {
        state->error = COFFEE_DISPLAY_ROTATION_ERROR_CANVAS;
        state->pending = false;
        state->pause_requested = false;
        *notify_touch = true;
        return true;
    }
    if (succeeded && !has_newer_request)
        state->error = COFFEE_DISPLAY_ROTATION_ERROR_NONE;
    state->pending = state->requested_rotation != applied_rotation;
    state->pause_requested = state->pending && touch_ready;
    if (!state->pending) {
        *notify_touch = true;
    }
    return true;
}

}  // namespace coffee_display_rotation

#endif
