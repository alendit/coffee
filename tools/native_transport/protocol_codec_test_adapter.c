/* Test-only ctypes exports for the production generated native codec. */
#include "builtin_protocol.h"

int coffee_test_protocol_validate(const char *name, const uint8_t *frame,
                                  size_t length) {
    coffee_builtin_frame_id_t id = coffee_builtin_frame_id_for_name(
        name, strlen(name));
    return id != COFFEE_BUILTIN_FRAME_ID_COUNT &&
        coffee_builtin_frame_validate(id, frame, length);
}

int coffee_test_protocol_decode_frame(const char *name, const uint8_t *frame,
                                      size_t length, int32_t *values,
                                      uint32_t *signal_mask,
                                      int32_t *sensor_adc) {
    coffee_builtin_frame_id_t id = coffee_builtin_frame_id_for_name(
        name, strlen(name));
    return id != COFFEE_BUILTIN_FRAME_ID_COUNT &&
        coffee_builtin_frame_decode_with_sensor_adc(
            id, frame, length, values, signal_mask, sensor_adc);
}

int coffee_test_protocol_decode_signal(const char *name,
                                       const uint8_t *frame, size_t length,
                                       int32_t *value) {
    coffee_builtin_signal_id_t id = coffee_builtin_signal_id_for_name(
        name, strlen(name));
    return id != COFFEE_BUILTIN_SIGNAL_ID_COUNT &&
        coffee_builtin_signal_decode(id, frame, length, value);
}

int coffee_test_protocol_encode_signal(const char *name, int32_t value,
                                       uint8_t *offset, uint8_t *mask,
                                       uint8_t *encoded) {
    coffee_builtin_signal_id_t id = coffee_builtin_signal_id_for_name(
        name, strlen(name));
    return id != COFFEE_BUILTIN_SIGNAL_ID_COUNT &&
        coffee_builtin_signal_encode(id, value, offset, mask, encoded);
}

int coffee_test_protocol_repair_frame(const char *name, uint8_t *frame,
                                      size_t length) {
    coffee_builtin_frame_id_t id = coffee_builtin_frame_id_for_name(
        name, strlen(name));
    return id != COFFEE_BUILTIN_FRAME_ID_COUNT &&
        coffee_builtin_frame_repair(id, frame, length);
}

int coffee_test_protocol_make_frame(const char *name, const uint8_t *payload,
                                    size_t payload_length, uint8_t *frame) {
    coffee_builtin_frame_id_t id = coffee_builtin_frame_id_for_name(
        name, strlen(name));
    return id != COFFEE_BUILTIN_FRAME_ID_COUNT &&
        coffee_builtin_frame_make(id, payload, payload_length, frame);
}
