#pragma once
#include <stddef.h>
#include <stdint.h>
#include "builtin_protocol.h"

#define COFFEE_RX_STORAGE_BYTES 216
#define COFFEE_RX_DISCARD 0
#define COFFEE_RX_LCC 1
#define COFFEE_RX_GICAR 2

// One accepted wire frame per turn. ADC rejection is distinct from wire
// rejection so machine events can still expose malformed sensor payloads.
typedef struct {
    uint64_t first_us;
    float sensor;
    uint8_t bytes[COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH];
    uint8_t used;
    uint8_t ready;
    uint8_t rejected;
    uint8_t brew;
    uint8_t steam;
    uint8_t water;
    uint8_t heater;
    uint8_t pump;
    uint8_t valve;
    uint8_t lcc_prefix;
    uint8_t gicar_prefix;
} coffee_rx_frame_t;

#ifdef __cplusplus
extern "C" void coffee_telemetry_next(void *, coffee_rx_frame_t *, uint64_t,
                                      const uint8_t *, size_t, uint8_t);

class CoffeeFrames final {
    alignas(8) uint8_t prefixes[COFFEE_RX_STORAGE_BYTES] = {};
    coffee_rx_frame_t frame{};
public:
    CoffeeFrames() = default;
    CoffeeFrames(const CoffeeFrames &) = delete;
    CoffeeFrames &operator=(const CoffeeFrames &) = delete;
    void discard() {
        coffee_telemetry_next(prefixes, &frame, 0, nullptr, 0, COFFEE_RX_DISCARD);
    }
    const coffee_rx_frame_t &next(uint8_t kind, const uint8_t *bytes,
                                  size_t length, uint64_t at) {
        coffee_telemetry_next(prefixes, &frame, at, bytes, length, kind);
        return frame;
    }
#ifndef ESP_PLATFORM
    uint8_t gicar_length() const { return frame.gicar_prefix; }
    uint8_t lcc_length() const { return frame.lcc_prefix; }
#endif
};
#endif
