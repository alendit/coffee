#pragma once

// ESP-IDF 5.5.5 i2c_common.c constructs exactly one power lock name.
// Keep the full signed decimal format without a call to variadic stdio.
#include <stdio.h>
#include "coffee_text.h"

static inline int coffee_i2c_lock_name(char *name, size_t capacity, int port) {
    coffee_text_t text = coffee_text_begin(name, capacity);
    coffee_text_append(&text, "I2C_");
    coffee_text_signed(&text, port);
    return (int)text.length;
}

#define sprintf(output, format, port) \
    __extension__ ({ \
        _Static_assert(__builtin_strcmp(format, "I2C_%d") == 0 && \
                       sizeof(output) >= sizeof("I2C_-2147483648") && sizeof(int) == 4, \
                       "unexpected IDF I2C power lock format"); \
        coffee_i2c_lock_name(output, sizeof(output), port); \
    })
