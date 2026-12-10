#pragma once

#include "builtin_protocol.h"

class GicarEgressParser {
public:
    enum Result { Partial, Frame, Gap };

    Result push(uint8_t byte) {
        if (used_ == 0 && byte != COFFEE_BUILTIN_FRAME_GICAR_REPLY_HEADER)
            return Gap;
        bytes_[used_++] = byte;
        if (used_ < sizeof(bytes_)) return Partial;
        reset();
        return coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                                             bytes_, sizeof(bytes_)) ? Frame : Gap;
    }

    // The complete frame is available until the next push.
    const uint8_t *frame() const { return bytes_; }
    void reset() { used_ = 0; }

private:
    uint8_t bytes_[COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH];
    uint8_t used_ = 0;
};
