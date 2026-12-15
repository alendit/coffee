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

    View queued = make_view(kQueued, COFFEE_OTA_PHASE_EMPTY, nullptr, 0, 4096);
    CHECK(queued.visible && queued.phase == Phase::Queued);
    CHECK(queued.has_progress && queued.estimated_percent == 2);

    View receiving = make_view(kReceiving, COFFEE_OTA_PHASE_EMPTY, nullptr,
                               512, 1024);
    CHECK(receiving.visible && receiving.phase == Phase::Receiving);
    CHECK(receiving.has_transfer_progress && receiving.transfer_percent == 50);
    CHECK(receiving.estimated_percent == 35);

    View complete_transfer = make_view(kReceiving, COFFEE_OTA_PHASE_EMPTY,
                                       nullptr, 2048, 1024);
    CHECK(complete_transfer.transfer_percent == 100);
    CHECK(complete_transfer.estimated_percent == 65);

    View verifying = make_view(kVerifying, COFFEE_OTA_PHASE_EMPTY, nullptr,
                               1024, 1024);
    CHECK(verifying.phase == Phase::Verifying &&
          verifying.estimated_percent == 70);

    View staged_error = make_view(kStaged, COFFEE_OTA_PHASE_STAGED,
                                  "backup preparation failed", 1024, 1024);
    CHECK(staged_error.visible && staged_error.phase == Phase::Failed);
    CHECK(!staged_error.has_progress);
    CHECK(strcmp(phase_label(staged_error.phase), "Update failed") == 0);

    View confirmation_error = make_view(
        kStaged, COFFEE_OTA_PHASE_MAIN_CONFIRMING,
        "boot confirmation transaction failed", 1024, 1024);
    CHECK(confirmation_error.phase == Phase::Failed &&
          !confirmation_error.has_progress);

    View staged = make_view(kStaged, COFFEE_OTA_PHASE_STAGED, nullptr,
                            1024, 1024);
    CHECK(staged.phase == Phase::Activating && staged.estimated_percent == 76);

    View installing = make_view(kRebooting, COFFEE_OTA_PHASE_MAIN_SELECTED,
                                nullptr, 1024, 1024);
    CHECK(installing.phase == Phase::Installing &&
          installing.estimated_percent == 93);
    CHECK(strcmp(phase_label(installing.phase), "Installing firmware") == 0);

    View confirming = make_view(kStaged, COFFEE_OTA_PHASE_MAIN_SELECTED,
                                nullptr, 1024, 1024);
    CHECK(confirming.phase == Phase::Confirming &&
          confirming.estimated_percent == 98);

    View restoring = make_view(kStaged, COFFEE_OTA_PHASE_RESTORE_SELECTED,
                                nullptr, 1024, 1024);
    CHECK(restoring.phase == Phase::ConfirmingRestore &&
          restoring.estimated_percent == 98);

    View confirmed = make_view(kConfirmed, COFFEE_OTA_PHASE_MAIN_CONFIRMED,
                               "stale error must not retain overlay", 0, 0);
    CHECK(!confirmed.visible);
    CHECK(!make_view(kIdle, 0, nullptr, 0, 0).visible);

    using namespace coffee_display_timing;
    DisplayOwner display;
    Input input = {100, 0, 0, 7, 30000, false, receiving.visible, true, false};
    Plan active = coffee_display_plan(&display, &input);
    CHECK(active.reason == PowerReason::Ota && active.draw == Draw::Overlay);
    coffee_display_applied(&display, Event::Overlay, 0, false);
    input.overlay = confirmed.visible;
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
