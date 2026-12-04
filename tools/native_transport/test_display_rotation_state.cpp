#include "display_rotation_state.hpp"

#include <cassert>

using coffee_display_rotation::ApplyToken;
using coffee_display_rotation::State;

static ApplyToken begin(State *state) {
    assert(state->pending);
    if (state->pause_requested)
        assert(coffee_display_rotation::poll_touch_pause(state));
    ApplyToken token = {};
    assert(coffee_display_rotation::begin_apply(
        state, state->request_generation, state->requested_rotation,
        state->pause_requested, &token));
    return token;
}

static void complete(State *state, const ApplyToken &token,
                     uint8_t applied_rotation, bool succeeded,
                     bool *notify_touch) {
    assert(coffee_display_rotation::complete_apply(
        state, token, applied_rotation, succeeded, true, notify_touch));
}

static void assert_touch_released_after_notification(State *state,
                                                     bool notify_touch) {
    assert(notify_touch && !state->pending && !state->pause_requested &&
           state->touch_paused);
    assert(!coffee_display_rotation::poll_touch_pause(state));
    assert(!state->touch_paused);
}

int main() {
    State state;
    bool notify_touch = false;

    // A newer request admitted during a successful apply remains pending,
    // keeps touch paused, and receives its own apply completion.
    coffee_display_rotation::initialize(&state, 0);
    coffee_display_rotation::request(&state, 1, 0, true);
    const ApplyToken first = begin(&state);
    coffee_display_rotation::request(&state, 3, 0, true);
    assert(state.requested_rotation == 3 && state.pending &&
           state.pause_requested && state.touch_paused);
    complete(&state, first, 1, true, &notify_touch);
    assert(!notify_touch && state.requested_rotation == 3 && state.pending &&
           state.pause_requested && state.touch_paused);
    const ApplyToken second = begin(&state);
    assert(second.rotation == 3 && second.generation != first.generation);
    complete(&state, second, 3, true, &notify_touch);
    assert(state.error == COFFEE_DISPLAY_ROTATION_ERROR_NONE);

    // A new request can arrive before touch observes the previous release.
    // The old acknowledgement remains valid through the new pending apply.
    assert(notify_touch && !state.pending && !state.pause_requested &&
           state.touch_paused);
    coffee_display_rotation::request(&state, 0, 3, true);
    assert(state.pending && state.pause_requested && state.touch_paused);
    assert(coffee_display_rotation::poll_touch_pause(&state));
    assert(state.touch_paused);
    const ApplyToken ninth = begin(&state);
    complete(&state, ninth, 0, true, &notify_touch);
    assert_touch_released_after_notification(&state, notify_touch);

    // Returning to the old geometry during an in-flight change must stay
    // pending because that older apply can still change the physical panel.
    coffee_display_rotation::initialize(&state, 0);
    coffee_display_rotation::request(&state, 1, 0, true);
    const ApplyToken third = begin(&state);
    coffee_display_rotation::request(&state, 0, 0, true);
    assert(state.requested_rotation == 0 && state.pending &&
           state.pause_requested && state.touch_paused);
    complete(&state, third, 1, true, &notify_touch);
    assert(!notify_touch && state.requested_rotation == 0 && state.pending &&
           state.pause_requested && state.touch_paused);
    const ApplyToken fourth = begin(&state);
    assert(fourth.rotation == 0);
    complete(&state, fourth, 0, true, &notify_touch);
    assert_touch_released_after_notification(&state, notify_touch);

    // Failure of an older request preserves a newer target and pause.
    coffee_display_rotation::initialize(&state, 0);
    coffee_display_rotation::request(&state, 1, 0, true);
    const ApplyToken fifth = begin(&state);
    coffee_display_rotation::request(&state, 3, 0, true);
    complete(&state, fifth, 0, false, &notify_touch);
    assert(!notify_touch && state.requested_rotation == 3 && state.pending &&
           state.pause_requested && state.touch_paused &&
           state.error == COFFEE_DISPLAY_ROTATION_ERROR_NONE);
    const ApplyToken sixth = begin(&state);
    complete(&state, sixth, 3, true, &notify_touch);
    assert_touch_released_after_notification(&state, notify_touch);

    // If the newer request returns to the actual geometry and the old apply
    // fails, the request is already satisfied and touch can resume.
    coffee_display_rotation::initialize(&state, 0);
    coffee_display_rotation::request(&state, 1, 0, true);
    const ApplyToken seventh = begin(&state);
    coffee_display_rotation::request(&state, 0, 0, true);
    complete(&state, seventh, 0, false, &notify_touch);
    assert(state.error == COFFEE_DISPLAY_ROTATION_ERROR_NONE);
    assert_touch_released_after_notification(&state, notify_touch);

    // A failure without a newer request keeps the established error and
    // cancellation behavior instead of retrying forever.
    coffee_display_rotation::initialize(&state, 0);
    coffee_display_rotation::request(&state, 1, 0, true);
    const ApplyToken eighth = begin(&state);
    complete(&state, eighth, 0, false, &notify_touch);
    assert(state.error == COFFEE_DISPLAY_ROTATION_ERROR_CANVAS);
    assert_touch_released_after_notification(&state, notify_touch);
    return 0;
}
