#ifndef COFFEE_PUMP_STRENGTH_PROTOCOL_H
#define COFFEE_PUMP_STRENGTH_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_PUMP_STRENGTH_RX_SCAN_MAX 32U
#define COFFEE_PUMP_STRENGTH_UART_ID 2U
#define COFFEE_PUMP_STRENGTH_UART_BAUD 115200U
#define COFFEE_PUMP_STRENGTH_UART_TX_GPIO 1
#define COFFEE_PUMP_STRENGTH_UART_RX_GPIO 2
#define COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO 2
#define COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO 1
#define COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(fifo_length) \
    ((fifo_length) * 2U)

typedef struct {
    uint8_t payload_length;
    uint8_t scanned_bytes;
    uint8_t prefix_seen;
} coffee_pump_strength_response_parser_t;

static inline void coffee_pump_strength_response_parser_init(
    coffee_pump_strength_response_parser_t *parser, uint8_t payload_length) {
    if (parser == NULL) return;
    parser->payload_length = payload_length;
    parser->scanned_bytes = 0;
    parser->prefix_seen = 0;
}

/* Returns 0 while scanning, 1 for a complete reply, or -1 at the bound. */
static inline int coffee_pump_strength_response_parser_feed(
    coffee_pump_strength_response_parser_t *parser, uint8_t byte,
    uint8_t *payload) {
    if (parser == NULL || parser->payload_length > 1U) return -1;
    if (!parser->prefix_seen) {
        if (byte == 0x00U) {
            parser->prefix_seen = 1;
            return parser->payload_length == 0U ? 1 : 0;
        }
        if (++parser->scanned_bytes >= COFFEE_PUMP_STRENGTH_RX_SCAN_MAX)
            return -1;
        return 0;
    }
    if (parser->payload_length != 0U) {
        if (payload == NULL) return -1;
        payload[0] = byte;
    }
    return 1;
}

static inline bool coffee_pump_strength_encode_get(uint8_t output[3]) {
    if (output == NULL) return false;
    output[0] = 0x02U;
    output[1] = 0x47U;
    output[2] = 0x00U;
    return true;
}

static inline bool coffee_pump_strength_encode_frequency(uint8_t output[2]) {
    if (output == NULL) return false;
    output[0] = 0x02U;
    output[1] = 0x52U;
    return true;
}

static inline bool coffee_pump_strength_encode_set(
    uint32_t percent, uint8_t output[4]) {
    if (output == NULL || percent > 100U) return false;
    output[0] = 0x02U;
    output[1] = 0x53U;
    output[2] = 0x00U;
    output[3] = (uint8_t)percent;
    return true;
}

static inline bool coffee_pump_strength_decode_level(
    const uint8_t *response, size_t length, uint8_t *percent) {
    if (response == NULL || percent == NULL || length != 2 ||
        response[0] != 0x00U || response[1] > 100U) return false;
    *percent = response[1];
    return true;
}

static inline bool coffee_pump_strength_decode_frequency(
    const uint8_t *response, size_t length, uint8_t *frequency_hz) {
    if (response == NULL || frequency_hz == NULL || length != 2 ||
        response[0] != 0x00U) return false;
    *frequency_hz = response[1];
    return true;
}

#endif
