#ifndef COFFEE_TEXT_H
#define COFFEE_TEXT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" bool coffee_capture_stamp(char (*)[32], uint32_t year, uint32_t month_day, uint32_t time);
#endif

/* Bounded text output without a variadic formatter or allocation. Length is
 * the number of bytes required, excluding NUL, even on truncation. A nonzero
 * capacity always leaves a terminated string. Non-NULL sources must be
 * terminated and must not overlap the destination. NULL renders as "(null)",
 * matching the existing libc formatter, including SQLite's OOM result. */
typedef struct {
    char *output;
    size_t capacity;
    size_t length;
} coffee_text_t;

static inline coffee_text_t coffee_text_begin(char *output, size_t capacity) {
    coffee_text_t text = {output, capacity, 0};
    if (capacity != 0) output[0] = '\0';
    return text;
}

static inline void coffee_text_character(coffee_text_t *text, char value) {
    if (text->capacity != 0 && text->length < text->capacity - 1) {
        text->output[text->length] = value;
        text->output[text->length + 1] = '\0';
    }
    ++text->length;
}

static inline void coffee_text_append_n(coffee_text_t *text, const char *value,
                                       size_t limit) {
    if (value == NULL) value = "(null)";
    while (limit != 0 && *value != '\0') {
        coffee_text_character(text, *value++);
        --limit;
    }
}

static inline void coffee_text_append(coffee_text_t *text, const char *value) {
    coffee_text_append_n(text, value, SIZE_MAX);
}

/* Only decimal and hexadecimal are needed by the firmware. Width is a minimum
 * digit count with zero padding; values are never clipped to that width. */
static inline void coffee_text_unsigned(coffee_text_t *text, uint64_t value,
                                        unsigned radix, unsigned width,
                                        int uppercase) {
    char digits[20];
    unsigned count = 0;
    const char *alphabet = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        digits[count++] = alphabet[value % radix];
        value /= radix;
    } while (value != 0);
    while (width > count) {
        coffee_text_character(text, '0');
        --width;
    }
    while (count != 0) coffee_text_character(text, digits[--count]);
}

static inline void coffee_text_signed(coffee_text_t *text, int64_t value) {
    uint64_t magnitude = (uint64_t)value;
    if (value < 0) {
        coffee_text_character(text, '-');
        magnitude = (uint64_t)(-(value + 1)) + 1;
    }
    coffee_text_unsigned(text, magnitude, 10, 0, 0);
}

static inline size_t coffee_text_copy(char *output, size_t capacity,
                                      const char *value) {
    if (value == NULL) value = "(null)";
    size_t length = strlen(value);
    if (capacity != 0) {
        size_t stored = length < capacity ? length : capacity - 1;
        memcpy(output, value, stored);
        output[stored] = '\0';
    }
    return length;
}

static inline size_t coffee_text_join(char *output, size_t capacity,
                                      const char *first, const char *second,
                                      const char *third) {
    coffee_text_t text = coffee_text_begin(output, capacity);
    coffee_text_append(&text, first);
    coffee_text_append(&text, second);
    coffee_text_append(&text, third);
    return text.length;
}

static inline size_t coffee_text_u64(char *output, size_t capacity,
                                     uint64_t value, unsigned width) {
    coffee_text_t text = coffee_text_begin(output, capacity);
    coffee_text_unsigned(&text, value, 10, width, 0);
    return text.length;
}

static inline size_t coffee_text_i64(char *output, size_t capacity,
                                     int64_t value) {
    coffee_text_t text = coffee_text_begin(output, capacity);
    coffee_text_signed(&text, value);
    return text.length;
}

static inline size_t coffee_text_timer(char *output, size_t capacity,
                                       unsigned seconds, int negative) {
    coffee_text_t text = coffee_text_begin(output, capacity);
    if (negative) coffee_text_character(&text, '-');
    coffee_text_unsigned(&text, seconds / 60U, 10, 2, 0);
    coffee_text_character(&text, ':');
    coffee_text_unsigned(&text, seconds % 60U, 10, 2, 0);
    return text.length;
}

#endif
