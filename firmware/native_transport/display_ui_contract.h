#ifndef COFFEE_DISPLAY_UI_CONTRACT_H
#define COFFEE_DISPLAY_UI_CONTRACT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_DISPLAY_UI_TEXT_BYTES 24U

static inline bool coffee_display_ui_text_valid(const char *value,
                                                size_t length,
                                                size_t capacity) {
    if (value == NULL || capacity == 0 || length >= capacity) return false;
    for (size_t index = 0; index < length; ++index) {
        if ((unsigned char)value[index] < 0x20U) return false;
    }
    return true;
}

static inline bool coffee_display_ui_font_name(const char *value,
                                               size_t length,
                                               uint8_t *font) {
    if (value == NULL || font == NULL) return false;
    if (length == 5 && value[0] == 'F' && value[1] == 'o' &&
        value[2] == 'n' && value[3] == 't' && value[4] == '0') {
        *font = 0;
    } else if (length == 7 && value[0] == 'D' && value[1] == 'e' &&
        value[2] == 'j' && value[3] == 'a' && value[4] == 'V' &&
        value[5] == 'u' && value[6] == '9') {
        *font = 1;
    } else if (length == 8 && value[0] == 'D' && value[1] == 'e' &&
        value[2] == 'j' && value[3] == 'a' && value[4] == 'V' &&
        value[5] == 'u' && value[6] == '1' && value[7] == '2') {
        *font = 2;
    } else if (length == 8 && value[0] == 'D' && value[1] == 'e' &&
        value[2] == 'j' && value[3] == 'a' && value[4] == 'V' &&
        value[5] == 'u' && value[6] == '1' && value[7] == '8') {
        *font = 3;
    } else if (length == 8 && value[0] == 'D' && value[1] == 'e' &&
        value[2] == 'j' && value[3] == 'a' && value[4] == 'V' &&
        value[5] == 'u' && value[6] == '4' && value[7] == '0') {
        *font = 4;
    } else {
        return false;
    }
    return true;
}

#endif
