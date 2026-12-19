#include "display_rotation_state.hpp"

#include <cassert>
#include <initializer_list>

// All decisions go through the same locked entries as the touch and
// display drivers. This single-threaded witness orders the two tasks.
static void initialize() {
    assert(coffee_rotation_init_locked(0, false));
    assert(!coffee_rotation_init_locked(2, true));
    assert(!coffee_rotation_request_locked(2, false));
    assert(!coffee_rotation_request_locked(4, true));
    assert(coffee_rotation_poll_locked() == 0);
    assert(coffee_rotation_open_locked(0, 240, 320));
    assert(coffee_rotation_poll_locked() == 1);
}
static CoffeeRotationToken begin() {
    auto before = display_rotation_locked();
    assert(before.pending);
    if (!before.paused)
        assert(!coffee_rotation_begin_locked(&before.requested, true));
    assert(coffee_rotation_poll_locked() == 2);
    assert(coffee_rotation_begin_locked(&before.requested, true));
    assert(!coffee_rotation_begin_locked(&before.requested, true));
    return before.requested;
}
static void complete(const CoffeeRotationToken &token, unsigned applied, bool ok) {
    auto generation = display_rotation_locked().geometry.generation;
    uint32_t committed = 0;
    const auto result = coffee_rotation_complete_locked(&token, ok, &committed);
    auto view = display_rotation_locked();
    assert(view.geometry.rotation == applied && coffee_display_geometry_valid(&view.geometry));
    assert(view.geometry.generation == generation + unsigned(ok));
    assert(committed == view.geometry.generation);
    assert(result == (view.pending ? COFFEE_ROTATION_PENDING : COFFEE_ROTATION_NOTIFY));
    assert(coffee_rotation_complete_locked(&token, ok, &committed) == COFFEE_ROTATION_REJECTED);
}
static void expect_pending(uint8_t requested) {
    auto view = display_rotation_locked();
    assert(view.requested.rotation == requested && view.pending && view.paused);
    assert(view.error == COFFEE_DISPLAY_ROTATION_ERROR_NONE);
}
static void released() {
    auto view = display_rotation_locked();
    assert(!view.pending && view.paused);
    assert(coffee_rotation_poll_locked() == 1);
    assert(!display_rotation_locked().paused);
}

int main() {
    // The panel opens at 0 while a newer request selects the previous
    // geometry (1). The unlocked setRotation must not eat the newer turn.
    assert(coffee_rotation_init_locked(0, false));
    auto opening = display_rotation_locked();
    assert(opening.geometry.rotation == 1 && opening.requested.rotation == 0);
    assert(coffee_rotation_request_locked(1, true));
    assert(coffee_rotation_open_locked(opening.requested.rotation, 240, 320));
    assert(display_rotation_locked().pending);
    // Touch came online after the request and must still acknowledge it.
    auto queued = begin();
    assert(queued.rotation == 1);
    complete(queued, 1, true);
    released();

    initialize();
    assert(coffee_rotation_request_locked(1, true));
    const auto first = begin();
    assert(coffee_rotation_request_locked(3, true));
    auto next = display_rotation_locked().requested;
    uint32_t reported = 0;
    assert(coffee_rotation_complete_locked(&next, true, &reported) == COFFEE_ROTATION_REJECTED);
    expect_pending(3);
    complete(first, 1, true);
    expect_pending(3);
    const auto second = begin();
    assert(second.rotation == 3 && second.generation != first.generation);
    assert(coffee_rotation_complete_locked(&first, true, &reported) == COFFEE_ROTATION_REJECTED);
    complete(second, 3, true);
    assert(!display_rotation_locked().pending && display_rotation_locked().paused);

    // Touch has not observed the release. Its existing acknowledgement
    // remains valid through another pending application.
    assert(coffee_rotation_request_locked(0, true));
    expect_pending(0);
    auto third = begin();
    complete(third, 0, true);
    released();

    // A newer target may equal the original geometry. The driver
    // can still commit the older token and change the physical panel.
    for (bool success : {true, false}) {
        for (uint8_t target : {0, 3}) {
            initialize();
            assert(coffee_rotation_request_locked(1, true));
            const auto older = begin();
            assert(coffee_rotation_request_locked(target, true));
            expect_pending(target);
            complete(older, success ? 1 : 0, success);
            assert(display_rotation_locked().error == COFFEE_DISPLAY_ROTATION_ERROR_NONE);
            if (success || target != 0) {
                expect_pending(target);
                auto current = begin();
                complete(current, target, true);
            }
            released();
        }
    }

    initialize();
    assert(coffee_rotation_request_locked(1, true));
    auto failed = begin();
    complete(failed, 0, false);
    assert(display_rotation_locked().error == COFFEE_DISPLAY_ROTATION_ERROR_CANVAS);
    released();
    assert(coffee_rotation_request_locked(0, true));
    assert(!display_rotation_locked().pending);
    assert(coffee_rotation_request_locked(2, true));
    auto token = display_rotation_locked().requested;
    assert(coffee_rotation_begin_locked(&token, false));
    assert(coffee_rotation_complete_locked(&token, true, &reported) == COFFEE_ROTATION_NOTIFY);
    assert(display_rotation_locked().geometry.rotation == 2);
    assert(!coffee_rotation_open_locked(1, 240, 320));
    assert(display_rotation_locked().geometry.rotation == 2);
    assert(display_rotation_locked().error == COFFEE_DISPLAY_ROTATION_ERROR_CANVAS);
    return 0;
}
