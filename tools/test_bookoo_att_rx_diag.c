#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "bookoo_scale_att_diag.h"

extern void coffee_test_att_seed(const coffee_scale_att_rx_diag_t *counters);

int main(void) {
    coffee_scale_att_rx_diag_t diag;

    /* The production helper receives the exact opcode and link identity from
     * the build-local NimBLE dispatch hook, before handler filtering. */
    coffee_scale_att_rx_diag_dispatch(0x11, 0x1b); /* notify */
    coffee_scale_att_rx_diag_dispatch(0x11, 0x1d); /* indicate */
    coffee_scale_att_rx_diag_dispatch(0x11, 0x23); /* multi-notify */
    coffee_scale_att_rx_diag_dispatch(0x11, 0x0b); /* read response */
    coffee_scale_att_rx_diag_dispatch(0x12, 0xa5); /* other */
    coffee_scale_att_rx_diag_dispatch(0x12, 0x03); /* MTU response */

    coffee_scale_att_rx_diag_snapshot(&diag);
    assert(strcmp(coffee_scale_att_rx_diag_bucket(diag.last_bucket), "gatt_response") == 0);
    assert(diag.all == 6);
    assert(diag.notify == 1);
    assert(diag.indicate == 1);
    assert(diag.multi_notify == 1);
    assert(diag.gatt_response == 2);
    assert(diag.other == 1);
    assert(diag.last_connection_handle == 0x12);
    assert(diag.last_opcode == 0x03);
    assert(diag.last_bucket == COFFEE_SCALE_ATT_BUCKET_GATT_RESPONSE);

    /* Pull-up failure records only values available before the request base
     * can provide an attribute handle. */
    coffee_scale_att_rx_diag_notify_pullup_failure(0x12, -12);
    coffee_scale_att_rx_diag_snapshot(&diag);
    assert(diag.notify_pullup_failures == 1);
    assert(diag.notify_pullup_connection_handle == 0x12);
    assert(diag.notify_pullup_result == -12);

    /* Both opcode buckets and pull-up failures saturate, while last-event
     * metadata keeps advancing across a reconnect (new conn handle). */
    diag.all = UINT32_MAX;
    diag.notify = UINT32_MAX;
    diag.notify_pullup_failures = UINT32_MAX;
    coffee_test_att_seed(&diag);
    coffee_scale_att_rx_diag_dispatch(0x21, 0x1b);
    coffee_scale_att_rx_diag_notify_pullup_failure(0x21, -7);
    coffee_scale_att_rx_diag_snapshot(&diag);
    assert(diag.all == UINT32_MAX);
    assert(diag.notify == UINT32_MAX);
    assert(diag.notify_pullup_failures == UINT32_MAX);
    assert(diag.last_connection_handle == 0x21);
    assert(diag.last_opcode == 0x1b);
    assert(diag.last_bucket == COFFEE_SCALE_ATT_BUCKET_NOTIFY);
    assert(diag.notify_pullup_connection_handle == 0x21);
    assert(diag.notify_pullup_result == -7);

    return 0;
}
