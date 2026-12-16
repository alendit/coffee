#include "ota_display.h"
#include "display_timing.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main() {
    using namespace coffee_ota_display;

    using namespace coffee_display_timing;
    DisplayOwner display;
    Input input = {100, 0, 0, 7, 30000, false, true, true, false};
    Plan active = coffee_display_plan(&display, &input);
    CHECK(active.reason == PowerReason::Ota && active.draw == Draw::Overlay);
    coffee_display_applied(&display, Event::Overlay, 0, false);
    input.overlay = false;
    // Busy UI mailbox on the first attempt. Restoration must stay pending.
    for (int attempt = 0; attempt < 2; ++attempt) {
        Plan restore = coffee_display_plan(&display, &input);
        CHECK(restore.reason == PowerReason::Restoring && restore.draw == Draw::Redraw);
    }
    coffee_display_applied(&display, Event::Layout, input.generation, false);
    Plan restored = coffee_display_plan(&display, &input);
    CHECK(restored.reason == PowerReason::Idle && restored.draw == Draw::IfChanged);
    ++input.generation;
    CHECK(coffee_display_plan(&display, &input).draw == Draw::CompareSignature);
    input.stale = true;
    CHECK(coffee_display_plan(&display, &input).draw == Draw::Redraw);
    input.stale = false;
    coffee_display_applied(&display, Event::Rotated, 0, false);
    CHECK(coffee_display_plan(&display, &input).draw == Draw::Redraw);

    static const char transaction[] =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    static const char another[] =
        "1111111111111111111111111111111111111111111111111111111111111111";
    CHECK(handoff_ack_matches(transaction, transaction));
    CHECK(!handoff_ack_matches(another, transaction));
    CHECK(!handoff_ack_matches("", transaction));
    CHECK(kHandoffAckTimeoutMs == 600);
    CHECK(!handoff_wait_needed(true, 0, 60));
    CHECK(handoff_wait_needed(false, 59, 60));
    CHECK(!handoff_wait_needed(false, 60, 60));

    puts("OTA display helper checks passed");
    return 0;
}
