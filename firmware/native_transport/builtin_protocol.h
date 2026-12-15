/* Generated from ../protocol_schema.json; do not edit by hand. */
#ifndef COFFEE_BUILTIN_PROTOCOL_H
#define COFFEE_BUILTIN_PROTOCOL_H

#include "protocol_frame.h"
#include <string.h>

#define COFFEE_BUILTIN_MAX_FRAME_BYTES 18U
#define COFFEE_BUILTIN_FRAME_COUNT 2U
#define COFFEE_BUILTIN_SIGNAL_COUNT 11U
#define COFFEE_BUILTIN_FRAME_LCC_COMMAND_LENGTH 5U
#define COFFEE_BUILTIN_FRAME_LCC_COMMAND_HEADER 0x80U
#define COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH 18U
#define COFFEE_BUILTIN_FRAME_GICAR_REPLY_HEADER 0x81U

typedef enum {
    COFFEE_BUILTIN_FRAME_LCC_COMMAND = 0,
    COFFEE_BUILTIN_FRAME_GICAR_REPLY = 1,
    COFFEE_BUILTIN_FRAME_ID_COUNT = 2
} coffee_builtin_frame_id_t;

typedef enum {
    COFFEE_BUILTIN_SIGNAL_MANOMETER_LIGHT = 0,
    COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED = 1,
    COFFEE_BUILTIN_SIGNAL_BOTTOM_HOT_WATER_LED = 2,
    COFFEE_BUILTIN_SIGNAL_MIDDLE_STEAM_LED = 3,
    COFFEE_BUILTIN_SIGNAL_LIGHT_GROUP = 4,
    COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST = 5,
    COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP = 6,
    COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE = 7,
    COFFEE_BUILTIN_SIGNAL_BREW_BUTTON = 8,
    COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON = 9,
    COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON = 10,
    COFFEE_BUILTIN_SIGNAL_ID_COUNT = 11
} coffee_builtin_signal_id_t;

typedef enum {
    COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR = 0,
    COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC = 1,
} coffee_protocol_direction_t;

typedef enum {
    COFFEE_BUILTIN_ENCODING_BOOLEAN = 0,
    COFFEE_BUILTIN_ENCODING_UNSIGNED = 1,
    COFFEE_BUILTIN_ENCODING_SIGNED = 2,
} coffee_builtin_encoding_t;

typedef struct {
    const char *name;
    uint8_t direction;
    uint8_t length;
    uint8_t header;
    uint8_t checksum_start;
    uint8_t checksum_end;
    uint8_t checksum_offset;
    uint8_t checksum_mask;
    uint32_t hold_us;
    const uint8_t *editable_mask;
    const uint8_t *valid_mask;
} coffee_builtin_frame_descriptor_t;

typedef struct {
    const char *name;
    coffee_builtin_frame_id_t frame;
    uint8_t direction;
    uint8_t offset;
    uint8_t mask;
    uint8_t shift;
    coffee_builtin_encoding_t encoding;
    int32_t minimum;
    int32_t maximum;
} coffee_builtin_signal_descriptor_t;

static const uint8_t coffee_builtin_editable_masks[COFFEE_BUILTIN_FRAME_COUNT][COFFEE_BUILTIN_MAX_FRAME_BYTES] = {
    { 0x00, 0x7f, 0x7f, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x00 },
};

static const uint8_t coffee_builtin_valid_masks[COFFEE_BUILTIN_FRAME_COUNT][COFFEE_BUILTIN_MAX_FRAME_BYTES] = {
    { 0xff, 0x7f, 0x7f, 0x7f, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f },
};

static const coffee_builtin_frame_descriptor_t coffee_builtin_frames[COFFEE_BUILTIN_FRAME_COUNT] = {
    { "lcc_command", COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 5U, 0x80U, 0U, 3U, 4U, 0x7fU, 10000U, coffee_builtin_editable_masks[0], coffee_builtin_valid_masks[0] },
    { "gicar_reply", COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC, 18U, 0x81U, 0U, 16U, 17U, 0x7fU, 25000U, coffee_builtin_editable_masks[1], coffee_builtin_valid_masks[1] },
};

static const coffee_builtin_signal_descriptor_t coffee_builtin_signals[COFFEE_BUILTIN_SIGNAL_COUNT] = {
    { "manometer_light", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 1U, 0x01U, 0U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "top_brew_led", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x01U, 0U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "bottom_hot_water_led", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x02U, 1U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "middle_steam_led", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x04U, 2U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "light_group", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x07U, 0U, COFFEE_BUILTIN_ENCODING_UNSIGNED, 0, 7 },
    { "heater_request", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x08U, 3U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "brew_path_pump", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x10U, 4U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "brew_path_valve", COFFEE_BUILTIN_FRAME_LCC_COMMAND, COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR, 2U, 0x20U, 5U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "brew_button", COFFEE_BUILTIN_FRAME_GICAR_REPLY, COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC, 1U, 0x08U, 3U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "steam_button", COFFEE_BUILTIN_FRAME_GICAR_REPLY, COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC, 1U, 0x10U, 4U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
    { "hot_water_button", COFFEE_BUILTIN_FRAME_GICAR_REPLY, COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC, 1U, 0x20U, 5U, COFFEE_BUILTIN_ENCODING_BOOLEAN, 0, 1 },
};

static const coffee_builtin_signal_id_t coffee_builtin_signal_order[COFFEE_BUILTIN_SIGNAL_COUNT] = {
    COFFEE_BUILTIN_SIGNAL_BOTTOM_HOT_WATER_LED,
    COFFEE_BUILTIN_SIGNAL_BREW_BUTTON,
    COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP,
    COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE,
    COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST,
    COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON,
    COFFEE_BUILTIN_SIGNAL_LIGHT_GROUP,
    COFFEE_BUILTIN_SIGNAL_MANOMETER_LIGHT,
    COFFEE_BUILTIN_SIGNAL_MIDDLE_STEAM_LED,
    COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON,
    COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED,
};

static inline const coffee_builtin_frame_descriptor_t *
coffee_builtin_frame_descriptor(coffee_builtin_frame_id_t id) {
    if ((unsigned)id >= COFFEE_BUILTIN_FRAME_COUNT) return NULL;
    return &coffee_builtin_frames[(unsigned)id];
}

static inline coffee_builtin_frame_id_t
coffee_builtin_frame_id_for_name(const char *name, size_t length) {
    if (name == NULL) return COFFEE_BUILTIN_FRAME_ID_COUNT;
    for (unsigned i = 0; i < COFFEE_BUILTIN_FRAME_COUNT; ++i) {
        const char *candidate = coffee_builtin_frames[i].name;
        if (strlen(candidate) == length &&
            memcmp(candidate, name, length) == 0)
            return (coffee_builtin_frame_id_t)i;
    }
    return COFFEE_BUILTIN_FRAME_ID_COUNT;
}

static inline const coffee_builtin_signal_descriptor_t *
coffee_builtin_signal_descriptor(coffee_builtin_signal_id_t id) {
    if ((unsigned)id >= COFFEE_BUILTIN_SIGNAL_COUNT) return NULL;
    return &coffee_builtin_signals[(unsigned)id];
}

static inline coffee_builtin_signal_id_t
coffee_builtin_signal_id_for_name(const char *name, size_t length) {
    if (name == NULL) return COFFEE_BUILTIN_SIGNAL_ID_COUNT;
    for (unsigned i = 0; i < COFFEE_BUILTIN_SIGNAL_COUNT; ++i) {
        const char *candidate = coffee_builtin_signals[i].name;
        if (strlen(candidate) == length &&
            memcmp(candidate, name, length) == 0)
            return (coffee_builtin_signal_id_t)i;
    }
    return COFFEE_BUILTIN_SIGNAL_ID_COUNT;
}

static inline bool coffee_builtin_frame_validate(
    coffee_builtin_frame_id_t id, const uint8_t *frame,
    size_t length) {
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(id);
    if (descriptor == NULL) return false;
    return coffee_protocol_frame_valid(frame, length,
        descriptor->length, descriptor->header,
        descriptor->checksum_start, descriptor->checksum_end,
        descriptor->checksum_offset, descriptor->checksum_mask,
        descriptor->valid_mask);
}

static inline int coffee_builtin_gicar_adc_value(
    const uint8_t *bytes) {
    if (bytes == NULL || bytes[0] > 127 || bytes[1] > 127 ||
        (bytes[2] != 0 && bytes[2] != 127)) return -1;
    return ((int)bytes[0] << 8) + bytes[1] +
        (bytes[2] == 127 ? 128 : 0);
}

/* Caller must validate a complete Gicar reply before this decode. */
static inline bool coffee_builtin_gicar_sensor_adc_unchecked(
    const uint8_t *frame, int32_t *adc) {
    if (frame == NULL || adc == NULL) return false;
    int value = coffee_builtin_gicar_adc_value(frame + 8);
    /* Equivalent to 1.56789 < adc < 1018.15 for integer ADCs. */
    if (value <= 1 || value >= 1019) return false;
    *adc = value;
    return true;
}

static inline bool coffee_builtin_frame_repair(
    coffee_builtin_frame_id_t id, uint8_t *frame, size_t length) {
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(id);
    if (descriptor == NULL || frame == NULL ||
        length != descriptor->length) return false;
    frame[descriptor->checksum_offset] = coffee_protocol_checksum(
        frame, descriptor->checksum_start, descriptor->checksum_end,
        descriptor->checksum_mask);
    return true;
}

static inline bool coffee_builtin_frame_make(
    coffee_builtin_frame_id_t id, const uint8_t *payload,
    size_t payload_length, uint8_t *frame) {
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(id);
    if (descriptor == NULL || payload == NULL || frame == NULL ||
        payload_length != (size_t)descriptor->length - 2U)
        return false;
    memset(frame, 0, descriptor->length);
    frame[0] = descriptor->header;
    size_t payload_offset = 0;
    for (unsigned i = 1; i < descriptor->length; ++i) {
        if (i == descriptor->checksum_offset) continue;
        frame[i] = payload[payload_offset++];
    }
    return coffee_builtin_frame_repair(id, frame,
               descriptor->length) &&
        coffee_builtin_frame_validate(id, frame, descriptor->length);
}

/* Caller validates the corresponding frame before extraction. */
static inline uint8_t coffee_builtin_signal_extract(
    coffee_builtin_signal_id_t id, const uint8_t *frame) {
    const coffee_builtin_signal_descriptor_t *descriptor =
        coffee_builtin_signal_descriptor(id);
    if (descriptor == NULL || frame == NULL) return 0;
    return (uint8_t)((frame[descriptor->offset] & descriptor->mask) >>
                     descriptor->shift);
}

static inline bool coffee_builtin_signal_decode_unchecked(
    coffee_builtin_signal_id_t id, const uint8_t *frame,
    int32_t *value) {
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(id);
    uint8_t raw;
    unsigned width;
    int32_t sign;
    if (signal == NULL || frame == NULL || value == NULL) return false;
    raw = coffee_builtin_signal_extract(id, frame);
    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN) {
        *value = raw != 0;
    } else if (signal->encoding == COFFEE_BUILTIN_ENCODING_SIGNED) {
        width = 0;
        for (uint8_t bits = (uint8_t)(signal->mask >> signal->shift);
             bits != 0; bits >>= 1) ++width;
        sign = (int32_t)1 << (width - 1);
        *value = (raw & sign) != 0 ? raw - (sign << 1) : raw;
    } else {
        *value = raw;
    }
    return *value >= signal->minimum &&
        *value <= signal->maximum;
}

static inline bool coffee_builtin_signal_decode(
    coffee_builtin_signal_id_t id, const uint8_t *frame,
    size_t length, int32_t *value) {
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(id);
    return signal != NULL && value != NULL &&
        coffee_builtin_frame_validate(signal->frame, frame, length) &&
        coffee_builtin_signal_decode_unchecked(id, frame, value);
}

static inline bool coffee_builtin_frame_decode(
    coffee_builtin_frame_id_t id, const uint8_t *frame,
    size_t length, int32_t *values, uint32_t *signal_mask) {
    if (values == NULL || signal_mask == NULL ||
        !coffee_builtin_frame_validate(id, frame, length))
        return false;
    *signal_mask = 0;
    for (unsigned i = 0; i < COFFEE_BUILTIN_SIGNAL_COUNT; ++i) {
        const coffee_builtin_signal_descriptor_t *signal =
            coffee_builtin_signal_descriptor(
                (coffee_builtin_signal_id_t)i);
        if (signal->frame != id) continue;
        if (!coffee_builtin_signal_decode_unchecked(
                (coffee_builtin_signal_id_t)i, frame, &values[i]))
            return false;
        *signal_mask |= (uint32_t)1U << i;
    }
    return true;
}

static inline bool coffee_builtin_frame_decode_with_sensor_adc(
    coffee_builtin_frame_id_t id, const uint8_t *frame,
    size_t length, int32_t *values, uint32_t *signal_mask,
    int32_t *sensor_adc) {
    if (!coffee_builtin_frame_decode(id, frame, length, values,
                                     signal_mask)) return false;
    if (sensor_adc != NULL) {
        *sensor_adc = -1;
        if (id == COFFEE_BUILTIN_FRAME_GICAR_REPLY)
            (void)coffee_builtin_gicar_sensor_adc_unchecked(
                frame, sensor_adc);
    }
    return true;
}

static inline bool coffee_builtin_signal_encode(
    coffee_builtin_signal_id_t id, int32_t value,
    uint8_t *offset, uint8_t *mask, uint8_t *encoded) {
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(id);
    if (signal == NULL || offset == NULL || mask == NULL ||
        encoded == NULL || value < signal->minimum ||
        value > signal->maximum) return false;
    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN &&
        value != 0 && value != 1) return false;
    const uint8_t field_mask = (uint8_t)(signal->mask >> signal->shift);
    *offset = signal->offset;
    *mask = signal->mask;
    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN) {
        *encoded = value == 0 ? 0 : signal->mask;
    } else {
        *encoded = (uint8_t)(((uint32_t)value & field_mask) <<
                             signal->shift);
    }
    return (*encoded & (uint8_t)~signal->mask) == 0;
}

#endif
