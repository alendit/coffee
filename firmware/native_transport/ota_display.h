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

constexpr uint32_t kHandoffAckTimeoutMs = 600;

}  // namespace coffee_ota_display

#endif
