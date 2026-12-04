#ifndef COFFEE_DISPLAY_CAPTURE_H
#define COFFEE_DISPLAY_CAPTURE_H

#include "coffee_text.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "data_plane.h"

namespace coffee_display_capture {

enum State : uint8_t {
    kEmpty = 0,
    kPending = 1,
    kCopying = 2,
    kReady = 3,
    kFailed = 4,
};

enum Result : uint8_t {
    kOk = 0,
    kExisting,
    kInvalidId,
    kBusy,
    kNotFound,
    kIdMismatch,
    kNotReady,
    kInvalidRange,
};

struct Slot {
    uint8_t state;
    char capture_id[COFFEE_DISPLAY_CAPTURE_ID_BYTES];
    uint8_t *pixels;
    char error[32];
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint32_t byte_count;
    uint8_t rotation;
    uint32_t display_geometry_generation;
    uint32_t presented_generation;
    uint64_t presented_at_us;
    uint64_t captured_at_us;
    uint8_t display_awake;
};

inline bool valid_id(const char *capture_id) {
    if (capture_id == nullptr || strlen(capture_id) != 32) return false;
    for (size_t i = 0; i < 32; ++i) {
        const char value = capture_id[i];
        if (!((value >= '0' && value <= '9') ||
              (value >= 'a' && value <= 'f'))) {
            return false;
        }
    }
    return true;
}

inline void set_error(Slot *slot, const char *error) {
    if (slot == nullptr) return;
    coffee_text_copy(slot->error, sizeof(slot->error), error == nullptr ? "" : error);
}

inline Result request(Slot *slot, const char *capture_id,
                      bool display_available, bool has_presented_frame,
                      const coffee_display_geometry_t *geometry = nullptr) {
    if (slot == nullptr || !valid_id(capture_id)) return kInvalidId;
    if (slot->state != kEmpty) {
        return strcmp(slot->capture_id, capture_id) == 0 ? kExisting : kBusy;
    }
    uint8_t *pixels = slot->pixels;
    memset(slot, 0, sizeof(*slot));
    slot->pixels = pixels;
    memcpy(slot->capture_id, capture_id, COFFEE_DISPLAY_CAPTURE_ID_BYTES);
    coffee_display_geometry_t fallback = {};
    if (geometry == nullptr) {
        (void)coffee_display_geometry_for_rotation(
            COFFEE_DISPLAY_DEFAULT_ROTATION, &fallback);
        geometry = &fallback;
    }
    if (!coffee_display_geometry_valid(geometry) ||
        static_cast<uint32_t>(geometry->width) * geometry->height * 3U >
            COFFEE_DISPLAY_CAPTURE_BYTES) {
        slot->state = kFailed;
        set_error(slot, "unsupported_dimensions");
        return kOk;
    }
    slot->width = geometry->width;
    slot->height = geometry->height;
    slot->stride_bytes = static_cast<uint32_t>(geometry->width) * 3U;
    slot->byte_count = slot->stride_bytes * geometry->height;
    slot->rotation = geometry->rotation;
    slot->display_geometry_generation = geometry->generation;
    if (!display_available) {
        slot->state = kFailed;
        set_error(slot, "display_unavailable");
        return kOk;
    }
    if (!has_presented_frame) {
        slot->state = kFailed;
        set_error(slot, "frame_unavailable");
        return kOk;
    }
    slot->state = kPending;
    return kOk;
}

inline Result inspect(const Slot *slot, const char *capture_id) {
    if (slot == nullptr || !valid_id(capture_id)) return kInvalidId;
    if (slot->state == kEmpty) return kNotFound;
    return strcmp(slot->capture_id, capture_id) == 0 ? kOk : kIdMismatch;
}

inline bool begin_copy(Slot *slot) {
    if (slot == nullptr || slot->state != kPending) return false;
    slot->state = kCopying;
    return true;
}

inline bool invalidate_pending_for_rotation(Slot *slot,
                                            uint32_t new_geometry_generation) {
    if (slot == nullptr || slot->state != kPending ||
        slot->display_geometry_generation == new_geometry_generation)
        return false;
    slot->state = kFailed;
    set_error(slot, "display_rotation_changed");
    return true;
}

template <typename Canvas>
inline bool copy_presented_frame(Canvas &canvas, Slot *slot,
                                 const coffee_display_geometry_t &geometry) {
    if (slot == nullptr || slot->state != kCopying || slot->pixels == nullptr ||
        !coffee_display_geometry_valid(&geometry) ||
        geometry.rotation != slot->rotation ||
        geometry.generation != slot->display_geometry_generation ||
        geometry.width != slot->width || geometry.height != slot->height ||
        canvas.width() != static_cast<int>(slot->width) ||
        canvas.height() != static_cast<int>(slot->height) ||
        slot->byte_count > COFFEE_DISPLAY_CAPTURE_BYTES) {
        return false;
    }
    canvas.readRectRGB(0, 0, slot->width, slot->height, slot->pixels);
    return true;
}

template <typename Canvas>
inline bool copy_presented_frame(Canvas &canvas, Slot *slot) {
    coffee_display_geometry_t geometry = {};
    if (slot != nullptr) {
        geometry.rotation = slot->rotation;
        geometry.width = static_cast<uint16_t>(slot->width);
        geometry.height = static_cast<uint16_t>(slot->height);
        geometry.generation = slot->display_geometry_generation;
    }
    return copy_presented_frame(canvas, slot, geometry);
}

inline bool finish_copy(Slot *slot, bool succeeded,
                        uint32_t presented_generation,
                        uint64_t presented_at_us, uint64_t captured_at_us,
                        bool display_awake, const char *error) {
    if (slot == nullptr || slot->state != kCopying) return false;
    if (!succeeded) {
        slot->state = kFailed;
        set_error(slot, error == nullptr ? "capture_failed" : error);
        return true;
    }
    slot->state = kReady;
    slot->presented_generation = presented_generation;
    slot->presented_at_us = presented_at_us;
    slot->captured_at_us = captured_at_us;
    slot->display_awake = display_awake ? 1 : 0;
    slot->error[0] = '\0';
    return true;
}

inline Result read(const Slot *slot, const char *capture_id, uint32_t offset,
                   uint16_t length, uint8_t *output) {
    Result identity = inspect(slot, capture_id);
    if (identity != kOk) return identity;
    if (slot->state != kReady) return kNotReady;
    if (output == nullptr || length == 0 ||
        length > COFFEE_DISPLAY_CAPTURE_READ_MAX ||
        offset > slot->byte_count ||
        length > slot->byte_count - offset) {
        return kInvalidRange;
    }
    memcpy(output, slot->pixels + offset, length);
    return kOk;
}

inline Result release(Slot *slot, const char *capture_id) {
    Result identity = inspect(slot, capture_id);
    if (identity != kOk) return identity;
    if (slot->state == kCopying) return kBusy;
    uint8_t *pixels = slot->pixels;
    memset(slot, 0, sizeof(*slot));
    slot->pixels = pixels;
    return kOk;
}

inline const char *state_name(uint8_t state) {
    switch (state) {
        case kPending: return "pending";
        case kCopying: return "pending";
        case kReady: return "ready";
        case kFailed: return "failed";
        case kEmpty:
        default: return "unavailable";
    }
}

}  // namespace coffee_display_capture

#endif
