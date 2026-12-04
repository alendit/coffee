#include "builtin_protocol.h"

#include <stdio.h>
#include <string.h>

static int hex_value(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

static int frame_id_for_name(const char *name) {
    for (unsigned i = 0; i < COFFEE_BUILTIN_FRAME_COUNT; ++i) {
        const coffee_builtin_frame_descriptor_t *frame =
            coffee_builtin_frame_descriptor((coffee_builtin_frame_id_t)i);
        if (strcmp(name, frame->name) == 0) return (int)i;
    }
    return -1;
}

static int self_test(void) {
    const uint8_t lcc_payload[] = {0x00, 0x17, 0x00};
    uint8_t lcc[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {0};
    if (coffee_builtin_frame_id_for_name("lcc_command", 11) !=
            COFFEE_BUILTIN_FRAME_LCC_COMMAND ||
        coffee_builtin_signal_id_for_name("brew_path_pump", 14) !=
            COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP ||
        coffee_builtin_frame_id_for_name("lcc_commandx", 12) !=
            COFFEE_BUILTIN_FRAME_ID_COUNT) {
        fputs("generated protocol name lookup failed\n", stderr);
        return 1;
    }
    if (!coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
            lcc_payload, sizeof(lcc_payload), lcc) ||
        lcc[2] != 0x17 || lcc[4] != 0x17 ||
        !coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                       lcc, 5)) {
        fputs("generated LCC frame construction failed\n", stderr);
        return 1;
    }
    uint8_t damaged[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {0};
    memcpy(damaged, lcc, 5);
    damaged[4] ^= 1;
    if (coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                     damaged, 5)) {
        fputs("generated frame validator accepted a bad checksum\n", stderr);
        return 1;
    }
    memcpy(damaged, lcc, 5);
    damaged[0] = 0x81;
    if (coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                     damaged, 5) ||
        coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                      lcc, 4)) {
        fputs("generated frame validator accepted a bad header or length\n",
              stderr);
        return 1;
    }
    int32_t values[COFFEE_BUILTIN_SIGNAL_COUNT] = {0};
    uint32_t signal_mask = 0;
    int32_t sensor_adc = -2;
    if (!coffee_builtin_frame_decode_with_sensor_adc(
            COFFEE_BUILTIN_FRAME_LCC_COMMAND, lcc, 5, values,
            &signal_mask, &sensor_adc) || sensor_adc != -1 ||
        values[COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED] != 1 ||
        values[COFFEE_BUILTIN_SIGNAL_BOTTOM_HOT_WATER_LED] != 1 ||
        values[COFFEE_BUILTIN_SIGNAL_LIGHT_GROUP] != 7 ||
        values[COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP] != 1 ||
        (signal_mask & ((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP)) == 0 ||
        (signal_mask & ((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_BREW_BUTTON)) != 0) {
        fputs("generated LCC batch decode failed\n", stderr);
        return 1;
    }
    uint8_t offset = 0, mask = 0, encoded = 0;
    if (!coffee_builtin_signal_encode(COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP,
            0, &offset, &mask, &encoded) || offset != 2 || mask != 0x10 ||
        encoded != 0 || coffee_builtin_signal_encode(
            COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, 2,
            &offset, &mask, &encoded) || coffee_builtin_signal_encode(
            COFFEE_BUILTIN_SIGNAL_LIGHT_GROUP, 8,
            &offset, &mask, &encoded)) {
        fputs("generated signal encoding bounds failed\n", stderr);
        return 1;
    }
    lcc[offset] = (uint8_t)((lcc[offset] & (uint8_t)~mask) | encoded);
    if (!coffee_builtin_frame_repair(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                                     lcc, 5) || lcc[2] != 0x07 ||
        lcc[4] != 0x07 || !coffee_builtin_frame_validate(
            COFFEE_BUILTIN_FRAME_LCC_COMMAND, lcc, 5)) {
        fputs("generated checksum repair or unrelated-bit preservation failed\n",
              stderr);
        return 1;
    }

    uint8_t gicar_payload[16] = {0x08};
    gicar_payload[7] = 1;
    gicar_payload[8] = 116;
    gicar_payload[9] = 127;
    uint8_t gicar[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {0};
    if (!coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
            gicar_payload, sizeof(gicar_payload), gicar) ||
        !coffee_builtin_frame_decode_with_sensor_adc(
            COFFEE_BUILTIN_FRAME_GICAR_REPLY, gicar, 18, values,
            &signal_mask, &sensor_adc) || sensor_adc != 500 ||
        values[COFFEE_BUILTIN_SIGNAL_BREW_BUTTON] != 1 ||
        values[COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON] != 0 ||
        signal_mask != (((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_BREW_BUTTON) |
                        ((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON) |
                        ((uint32_t)1U << COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON))) {
        fputs("generated Gicar frame construction or batch decode failed\n", stderr);
        return 1;
    }
    gicar_payload[7] = 0;
    gicar_payload[8] = 1;
    gicar_payload[9] = 0;
    if (!coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
            gicar_payload, sizeof(gicar_payload), gicar) ||
        !coffee_builtin_frame_decode_with_sensor_adc(
            COFFEE_BUILTIN_FRAME_GICAR_REPLY, gicar, 18, values,
            &signal_mask, &sensor_adc) || sensor_adc != -1 ||
        values[COFFEE_BUILTIN_SIGNAL_BREW_BUTTON] != 1) {
        fputs("native decoder admitted an under-range Gicar sensor ADC\n", stderr);
        return 1;
    }
    gicar_payload[7] = 3;
    gicar_payload[8] = 123;
    gicar_payload[9] = 127;
    if (!coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
            gicar_payload, sizeof(gicar_payload), gicar) ||
        !coffee_builtin_frame_decode_with_sensor_adc(
            COFFEE_BUILTIN_FRAME_GICAR_REPLY, gicar, 18, values,
            &signal_mask, &sensor_adc) || sensor_adc != -1) {
        fputs("native decoder admitted an over-range Gicar sensor ADC\n", stderr);
        return 1;
    }
    gicar_payload[7] = 0;
    gicar_payload[8] = 0;
    gicar_payload[9] = 1;
    if (!coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
            gicar_payload, sizeof(gicar_payload), gicar) ||
        !coffee_builtin_frame_decode_with_sensor_adc(
            COFFEE_BUILTIN_FRAME_GICAR_REPLY, gicar, 18, values,
            &signal_mask, &sensor_adc) || sensor_adc != -1) {
        fputs("native decoder admitted an invalid Gicar ADC sentinel\n", stderr);
        return 1;
    }
    if (coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_LCC_COMMAND,
            lcc_payload, sizeof(lcc_payload) - 1, lcc)) {
        fputs("generated frame constructor accepted a short payload\n", stderr);
        return 1;
    }
    puts("PASS generated native built-in codec self-test");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        return self_test();
    }
    if (argc != 1) {
        fputs("usage: test_builtin_protocol [--self-test]\n", stderr);
        return 2;
    }
    char name[64];
    char hex[COFFEE_BUILTIN_MAX_FRAME_BYTES * 2U + 1U];
    unsigned length;
    while (scanf("%63s %u %36s", name, &length, hex) == 3) {
        const int frame_id = frame_id_for_name(name);
        uint8_t frame[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {0};
        const size_t hex_length = strlen(hex);
        bool valid = frame_id >= 0 &&
            length <= COFFEE_BUILTIN_MAX_FRAME_BYTES &&
            hex_length == (size_t)length * 2U;
        int32_t values[COFFEE_BUILTIN_SIGNAL_COUNT] = {0};
        uint32_t signal_mask = 0;
        int32_t sensor_adc = -1;
        for (unsigned i = 0; valid && i < length; ++i) {
            const int high = hex_value(hex[i * 2U]);
            const int low = hex_value(hex[i * 2U + 1U]);
            if (high < 0 || low < 0) {
                valid = false;
            } else {
                frame[i] = (uint8_t)((high << 4) | low);
            }
        }
        if (valid) {
            valid = coffee_builtin_frame_decode_with_sensor_adc(
                (coffee_builtin_frame_id_t)frame_id, frame, length,
                values, &signal_mask, &sensor_adc);
        }
        printf("%u", valid ? 1U : 0U);
        if (valid) {
            for (unsigned i = 0; i < COFFEE_BUILTIN_SIGNAL_COUNT; ++i) {
                const coffee_builtin_signal_descriptor_t *signal =
                    coffee_builtin_signal_descriptor(
                        (coffee_builtin_signal_id_t)i);
                if ((signal_mask & ((uint32_t)1U << i)) != 0) {
                    printf(" %s=%ld", signal->name, (long)values[i]);
                }
            }
            if (frame_id == COFFEE_BUILTIN_FRAME_GICAR_REPLY) {
                if (sensor_adc < 0) {
                    printf(" _sensor_adc=none");
                } else {
                    printf(" _sensor_adc=%ld", (long)sensor_adc);
                }
            }
        }
        putchar('\n');
    }
    return 0;
}
