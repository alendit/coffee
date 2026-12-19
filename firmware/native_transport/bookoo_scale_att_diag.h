#ifndef COFFEE_BOOKOO_SCALE_ATT_DIAG_H
#define COFFEE_BOOKOO_SCALE_ATT_DIAG_H

#include <stdint.h>

typedef struct {
    uint32_t all;
    uint32_t notify;
    uint32_t indicate;
    uint32_t multi_notify;
    uint32_t gatt_response;
    uint32_t other;
    uint32_t notify_pullup_failures;
    uint16_t last_connection_handle;
    uint8_t last_opcode;
    uint8_t last_bucket;
    uint16_t notify_pullup_connection_handle;
    int32_t notify_pullup_result;
} coffee_scale_att_rx_diag_t;

enum {
    COFFEE_SCALE_ATT_BUCKET_OTHER = 0,
    COFFEE_SCALE_ATT_BUCKET_NOTIFY = 1,
    COFFEE_SCALE_ATT_BUCKET_INDICATE = 2,
    COFFEE_SCALE_ATT_BUCKET_MULTI_NOTIFY = 3,
    COFFEE_SCALE_ATT_BUCKET_GATT_RESPONSE = 4,
};

_Static_assert(sizeof(coffee_scale_att_rx_diag_t) == 40, "receive counter ABI");
const char *coffee_scale_att_rx_diag_bucket(uint8_t bucket);

/* One event counts an ATT opcode byte that NimBLE could read at dispatch.
 * Unknown opcodes and non-response requests share the bounded "other" bucket.
 * Caller holds the existing native owner lock around both updates. */
void coffee_scale_att_rx_diag_dispatch(uint16_t connection_handle, uint8_t opcode);
void coffee_scale_att_rx_diag_notify_pullup_failure(uint16_t connection_handle, int result);
void coffee_scale_att_rx_diag_snapshot(coffee_scale_att_rx_diag_t *out);

#endif
