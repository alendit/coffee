#include "bookoo_scale_att_diag.h"

/* ATT opcode values are assigned by the ATT protocol.  Keeping the diagnostic
 * buckets here lets the host witness exercise the exact production counter
 * path without importing the ESP-IDF NimBLE headers. */
enum {
    ATT_OP_ERROR_RSP = 0x01,
    ATT_OP_MTU_RSP = 0x03,
    ATT_OP_FIND_INFO_RSP = 0x05,
    ATT_OP_FIND_TYPE_VALUE_RSP = 0x07,
    ATT_OP_READ_TYPE_RSP = 0x09,
    ATT_OP_READ_RSP = 0x0b,
    ATT_OP_READ_BLOB_RSP = 0x0d,
    ATT_OP_READ_MULT_RSP = 0x0f,
    ATT_OP_READ_GROUP_TYPE_RSP = 0x11,
    ATT_OP_WRITE_RSP = 0x13,
    ATT_OP_PREP_WRITE_RSP = 0x17,
    ATT_OP_EXEC_WRITE_RSP = 0x19,
    ATT_OP_NOTIFY = 0x1b,
    ATT_OP_INDICATE = 0x1d,
    ATT_OP_INDICATE_RSP = 0x1e,
    ATT_OP_READ_MULT_VAR_RSP = 0x21,
    ATT_OP_NOTIFY_MULTI = 0x23,
};

static void saturating_increment(uint32_t *value) {
    if (*value != UINT32_MAX) {
        (*value)++;
    }
}

void coffee_scale_att_rx_diag_dispatch(coffee_scale_att_rx_diag_t *diag,
                                       uint16_t connection_handle,
                                       uint8_t opcode) {
    if (diag == 0) {
        return;
    }

    saturating_increment(&diag->all);
    diag->last_connection_handle = connection_handle;
    diag->last_opcode = opcode;
    switch (opcode) {
        case ATT_OP_NOTIFY:
            saturating_increment(&diag->notify);
            diag->last_bucket = COFFEE_SCALE_ATT_BUCKET_NOTIFY;
            break;
        case ATT_OP_INDICATE:
            saturating_increment(&diag->indicate);
            diag->last_bucket = COFFEE_SCALE_ATT_BUCKET_INDICATE;
            break;
        case ATT_OP_NOTIFY_MULTI:
            saturating_increment(&diag->multi_notify);
            diag->last_bucket = COFFEE_SCALE_ATT_BUCKET_MULTI_NOTIFY;
            break;
        case ATT_OP_ERROR_RSP:
        case ATT_OP_MTU_RSP:
        case ATT_OP_FIND_INFO_RSP:
        case ATT_OP_FIND_TYPE_VALUE_RSP:
        case ATT_OP_READ_TYPE_RSP:
        case ATT_OP_READ_RSP:
        case ATT_OP_READ_BLOB_RSP:
        case ATT_OP_READ_MULT_RSP:
        case ATT_OP_READ_GROUP_TYPE_RSP:
        case ATT_OP_WRITE_RSP:
        case ATT_OP_PREP_WRITE_RSP:
        case ATT_OP_EXEC_WRITE_RSP:
        case ATT_OP_INDICATE_RSP:
        case ATT_OP_READ_MULT_VAR_RSP:
            saturating_increment(&diag->gatt_response);
            diag->last_bucket = COFFEE_SCALE_ATT_BUCKET_GATT_RESPONSE;
            break;
        default:
            saturating_increment(&diag->other);
            diag->last_bucket = COFFEE_SCALE_ATT_BUCKET_OTHER;
            break;
    }
}

void coffee_scale_att_rx_diag_notify_pullup_failure(
    coffee_scale_att_rx_diag_t *diag, uint16_t connection_handle, int result) {
    if (diag == 0) {
        return;
    }

    saturating_increment(&diag->notify_pullup_failures);
    diag->notify_pullup_connection_handle = connection_handle;
    diag->notify_pullup_result = result;
}
