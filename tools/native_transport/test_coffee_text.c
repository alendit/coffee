#include "coffee_text.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#ifndef __cplusplus
#include "i2c_lock_name.h"
static void check_lock_names(void) {
    const int ports[] = {INT32_MIN, -1, 0, 1, 2, INT32_MAX};
    for (unsigned i = 0; i < sizeof(ports) / sizeof(*ports); ++i) {
        char expected[16], actual[16];
        const int length = snprintf(expected, sizeof(expected), "I2C_%d", ports[i]);
        assert(sprintf(actual, "I2C_%d", ports[i]) == length);
        assert(!strcmp(expected, actual));
    }
}
#undef sprintf
#include "fat_path.h"
static int fat_path(char *output, size_t capacity, int kind,
                    const char *drive, const char *name) {
    if (kind == 0) return snprintf(output, capacity, "%s%s", drive, name);
    if (kind == 1) return snprintf(output, capacity, "/%s", name);
    return snprintf(output, capacity, "%s/%s", drive, name);
}
#undef snprintf
#endif

/* The replacement is shared by C and C++ production owners. Check the output
 * contract, including snprintf's required-length result when truncated. */
static void compare(const char *expected, const char *actual, size_t required,
                    size_t capacity, size_t reported) {
    assert(reported == required);
    if (capacity != 0) {
        size_t stored = required < capacity ? required : capacity - 1;
        assert(memcmp(expected, actual, stored) == 0);
        assert(actual[stored] == '\0');
    }
    assert(actual[capacity] == '#');
}

int main(void) {
#ifndef __cplusplus
    check_lock_names();
#endif
    const uint64_t unsigned_values[] = {0, 9, 10, UINT32_MAX, UINT64_MAX};
    const int64_t signed_values[] = {0, -1, INT32_MIN, INT64_MIN, INT64_MAX};
    char expected[128], actual[129];
    for (size_t capacity = 0; capacity <= 128; ++capacity) {
#ifndef __cplusplus
        const char *formats[] = {"%s%s", "/%s", "%s/%s"};
        for (int kind = 0; kind < 3; ++kind) {
            const char *name = "journal-0.bin";
            int length = snprintf(expected, sizeof(expected), formats[kind],
                                  kind == 1 ? name : "0:", name);
            memset(actual, '#', sizeof(actual));
            compare(expected, actual, length, capacity,
                    fat_path(actual, capacity, kind, "0:", name));
        }
#endif
        memset(actual, '#', sizeof(actual));
        const char *source = "temperature learning storage error";
        size_t required = (size_t)snprintf(expected, sizeof(expected), "%s", source);
        compare(expected, actual, required, capacity,
                coffee_text_copy(actual, capacity, source));

        memset(actual, '#', sizeof(actual));
        required = (size_t)snprintf(expected, sizeof(expected), "%s/%s", "/sd/logs", "capture.jsonl");
        compare(expected, actual, required, capacity,
                coffee_text_join(actual, capacity, "/sd/logs", "/", "capture.jsonl"));

        for (size_t index = 0; index < sizeof(unsigned_values) / sizeof(unsigned_values[0]); ++index) {
            for (unsigned width = 0; width <= 20; width += 20) {
                memset(actual, '#', sizeof(actual));
                required = (size_t)snprintf(expected, sizeof(expected), "%0*" PRIu64,
                                           (int)width, unsigned_values[index]);
                compare(expected, actual, required, capacity,
                        coffee_text_u64(actual, capacity, unsigned_values[index], width));
            }
            memset(actual, '#', sizeof(actual));
            required = (size_t)snprintf(expected, sizeof(expected), "v1|%016" PRIx64,
                                       unsigned_values[index]);
            coffee_text_t key = coffee_text_begin(actual, capacity);
            coffee_text_append(&key, "v1|");
            coffee_text_unsigned(&key, unsigned_values[index], 16, 16, 0);
            compare(expected, actual, required, capacity, key.length);

            memset(actual, '#', sizeof(actual));
            required = (size_t)snprintf(expected, sizeof(expected), "%" PRId64,
                                       signed_values[index]);
            compare(expected, actual, required, capacity,
                    coffee_text_i64(actual, capacity, signed_values[index]));
        }

        for (unsigned seconds = 0; seconds <= 6000; seconds += 59) {
            for (int negative = 0; negative <= 1; ++negative) {
                memset(actual, '#', sizeof(actual));
                required = (size_t)snprintf(expected, sizeof(expected), "%s%02u:%02u",
                                           negative ? "-" : "", seconds / 60, seconds % 60);
                compare(expected, actual, required, capacity,
                        coffee_text_timer(actual, capacity, seconds, negative));
            }
        }

        memset(actual, '#', sizeof(actual));
        required = (size_t)snprintf(expected, sizeof(expected), "%02X:%02X", 0x0a, 0xff);
        coffee_text_t address = coffee_text_begin(actual, capacity);
        coffee_text_unsigned(&address, 0x0a, 16, 2, 1);
        coffee_text_character(&address, ':');
        coffee_text_unsigned(&address, 0xff, 16, 2, 1);
        compare(expected, actual, required, capacity, address.length);

        memset(actual, '#', sizeof(actual));
        required = (size_t)snprintf(expected, sizeof(expected), "Error: %.3s", "abcdef");
        coffee_text_t error = coffee_text_begin(actual, capacity);
        coffee_text_append(&error, "Error: ");
        coffee_text_append_n(&error, "abcdef", 3);
        compare(expected, actual, required, capacity, error.length);
    }
    assert(coffee_text_copy(NULL, 0, "hello") == 5);
    assert(coffee_text_copy(actual, sizeof(actual), NULL) == 6);
    assert(strcmp(actual, "(null)") == 0);
    coffee_text_t missing = coffee_text_begin(actual, sizeof(actual));
    coffee_text_append(&missing, NULL);
    assert(missing.length == 6 && strcmp(actual, "(null)") == 0);
    return 0;
}
