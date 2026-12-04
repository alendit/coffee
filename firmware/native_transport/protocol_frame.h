#ifndef COFFEE_PROTOCOL_FRAME_H
#define COFFEE_PROTOCOL_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline uint8_t coffee_protocol_checksum(const uint8_t *frame,
                                               uint8_t start, uint8_t end,
                                               uint8_t mask) {
    uint32_t sum = 0;
    for (unsigned i = start; i <= end; ++i) sum += frame[i];
    return (uint8_t)(sum & mask);
}

static inline bool coffee_protocol_frame_valid(
    const uint8_t *frame, size_t length, uint8_t expected_length,
    uint8_t header, uint8_t checksum_start, uint8_t checksum_end,
    uint8_t checksum_offset, uint8_t checksum_mask,
    const uint8_t *valid_mask) {
    if (frame == NULL || length != expected_length || expected_length < 2 ||
        header == 0 || checksum_mask == 0 ||
        checksum_start > checksum_end || checksum_end >= expected_length ||
        checksum_offset == 0 || checksum_offset >= expected_length ||
        (checksum_offset >= checksum_start &&
         checksum_offset <= checksum_end) || frame[0] != header) {
        return false;
    }
    if (valid_mask != NULL) {
        for (unsigned i = 0; i < expected_length; ++i) {
            if ((frame[i] & (uint8_t)~valid_mask[i]) != 0) return false;
        }
    }
    if ((frame[checksum_offset] & (uint8_t)~checksum_mask) != 0) {
        return false;
    }
    return (frame[checksum_offset] & checksum_mask) ==
        coffee_protocol_checksum(frame, checksum_start, checksum_end,
                                 checksum_mask);
}

#endif
