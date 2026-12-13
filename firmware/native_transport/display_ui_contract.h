#ifndef COFFEE_DISPLAY_UI_CONTRACT_H
#define COFFEE_DISPLAY_UI_CONTRACT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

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

typedef enum {
    COFFEE_DISPLAY_UI_FONT_FONT0 = 0,
    COFFEE_DISPLAY_UI_FONT_DEJAVU9,
    COFFEE_DISPLAY_UI_FONT_DEJAVU12,
    COFFEE_DISPLAY_UI_FONT_DEJAVU18,
    COFFEE_DISPLAY_UI_FONT_DEJAVU40,
    COFFEE_DISPLAY_UI_FONT_DEJAVU24,
    COFFEE_DISPLAY_UI_FONT_DEJAVU56,
    COFFEE_DISPLAY_UI_FONT_COUNT
} coffee_display_ui_font_t;

static inline bool coffee_display_ui_font_name(const char *value,
                                               size_t length,
                                               uint8_t *font) {
    static const char names[COFFEE_DISPLAY_UI_FONT_COUNT][9] = {
        "Font0", "DejaVu9", "DejaVu12", "DejaVu18", "DejaVu40", "DejaVu24", "DejaVu56"
    };
    if (value == NULL || font == NULL) return false;
    for (uint8_t i = 0; i < COFFEE_DISPLAY_UI_FONT_COUNT; ++i) {
        if (length == strlen(names[i]) && memcmp(value, names[i], length) == 0) {
            *font = i;
            return true;
        }
    }
    return false;
}

#endif
