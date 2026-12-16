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
