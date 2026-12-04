#ifndef COFFEE_OTA_DISPLAY_H
#define COFFEE_OTA_DISPLAY_H

#include <stdint.h>
#include <string.h>

#include "ota_transaction.h"

namespace coffee_ota_display {

enum State : uint8_t {
    kIdle = 0,
    kQueued = 1,
    kReceiving = 2,
    kVerifying = 3,
    kStaged = 4,
    kActivating = 5,
    kRebooting = 6,
    kFailed = 7,
    kConfirmed = 8,
};

enum class Phase : uint8_t {
    None,
    Queued,
    Receiving,
    Verifying,
    Activating,
    Installing,
    Confirming,
    ConfirmingRestore,
    Failed,
};

struct View {
    Phase phase;
    uint8_t estimated_percent;
    uint8_t transfer_percent;
    bool visible;
    bool has_progress;
    bool has_transfer_progress;
};

inline uint8_t bounded_percent(uint32_t value, uint32_t total) {
    if (total == 0) return 0;
    if (value >= total) return 100;
    return static_cast<uint8_t>(
        (static_cast<uint64_t>(value) * 100U) / total);
}

inline bool has_error(const char *error) {
    return error != nullptr && error[0] != '\0';
}

inline bool is_main_confirmation_phase(uint8_t journal_phase) {
    return journal_phase == COFFEE_OTA_PHASE_MAIN_SELECTED ||
           journal_phase == COFFEE_OTA_PHASE_MAIN_CONFIRMING;
}

inline bool is_restore_confirmation_phase(uint8_t journal_phase) {
    return journal_phase == COFFEE_OTA_PHASE_RESTORE_SELECTED ||
           journal_phase == COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING;
}

inline View make_view(uint8_t state, uint8_t journal_phase,
                      const char *error, uint32_t received_bytes,
                      uint32_t size_bytes) {
    View view = {Phase::None, 0, 0, false, false, false};
    if (state == kIdle || state == kConfirmed) return view;

    view.visible = true;
    if (state == kFailed || has_error(error)) {
        view.phase = Phase::Failed;
        return view;
    }

    switch (state) {
        case kQueued:
            view.phase = Phase::Queued;
            view.estimated_percent = 2;
            break;
        case kReceiving: {
            view.phase = Phase::Receiving;
            view.transfer_percent = bounded_percent(received_bytes, size_bytes);
            // The transfer is one part of the full update. Reserve later
            // progress for verification, recovery installation and boot.
            view.estimated_percent = static_cast<uint8_t>(
                5U + (static_cast<uint16_t>(view.transfer_percent) * 60U) / 100U);
            view.has_transfer_progress = size_bytes != 0;
            break;
        }
        case kVerifying:
            view.phase = Phase::Verifying;
            view.estimated_percent = 70;
            break;
        case kStaged:
            if (is_main_confirmation_phase(journal_phase)) {
                view.phase = Phase::Confirming;
                view.estimated_percent = 98;
            } else if (is_restore_confirmation_phase(journal_phase)) {
                view.phase = Phase::ConfirmingRestore;
                view.estimated_percent = 98;
            } else {
                view.phase = Phase::Activating;
                view.estimated_percent = 76;
            }
            break;
        case kActivating:
            view.phase = Phase::Activating;
            view.estimated_percent = 86;
            break;
        case kRebooting:
            view.phase = Phase::Installing;
            view.estimated_percent = 93;
            break;
        default:
            view.visible = false;
            view.phase = Phase::None;
            return view;
    }
    view.has_progress = true;
    return view;
}

inline const char *phase_label(Phase phase) {
    switch (phase) {
        case Phase::Queued: return "Preparing update";
        case Phase::Receiving: return "Receiving firmware";
        case Phase::Verifying: return "Checking firmware";
        case Phase::Activating: return "Preparing installation";
        case Phase::Installing: return "Installing firmware";
        case Phase::Confirming: return "Checking installed firmware";
        case Phase::ConfirmingRestore: return "Checking restored firmware";
        case Phase::Failed: return "Update failed";
        default: return "";
    }
}

struct FramePlan {
    bool force_render;
    bool keep_awake;
    bool acquire_ui;
    bool draw_overlay;
    bool clear_previous_overlay;
};

inline FramePlan make_frame_plan(const View &view, bool overlay_was_visible,
                                 bool restoration_pending) {
    const bool restoring = !view.visible &&
        (overlay_was_visible || restoration_pending);
    return {
        view.visible || restoring,
        view.visible,
        !view.visible,
        view.visible,
        restoring,
    };
}

inline bool handoff_ack_matches(const char *presented_transaction_id,
                                const char *waiting_transaction_id) {
    return presented_transaction_id != nullptr &&
           waiting_transaction_id != nullptr &&
           presented_transaction_id[0] != '\0' &&
           waiting_transaction_id[0] != '\0' &&
           strcmp(presented_transaction_id, waiting_transaction_id) == 0;
}

constexpr uint32_t kHandoffAckTimeoutMs = 600;

inline bool handoff_wait_needed(bool acknowledged, uint32_t elapsed_ticks,
                                uint32_t timeout_ticks) {
    return !acknowledged && elapsed_ticks < timeout_ticks;
}

}  // namespace coffee_ota_display

#endif
