#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "scale_session.h"
#include "bookoo_scale_link_diag.h"
#include "bookoo_scale_att_trace.h"

static coffee_scale_att_trace_snapshot_t read_trace(void) {
    coffee_scale_att_trace_snapshot_t result;
    coffee_scale_att_trace_snapshot(&result);
    return result;
}

static coffee_scale_att_trace_record_t records[4];
static unsigned owner_mux, queued;
static uint64_t now;
#define BLE_HS_CONN_HANDLE_NONE UINT16_MAX
#define BLE_GAP_EVENT_CONNECT 1
#define EVENT_CONNECT 2
#define COFFEE_BLE_ATT_RX_DIAG 1
#define portENTER_CRITICAL(m) do { assert(!*(m)); *(m) = 1; } while (0)
#define portEXIT_CRITICAL(m) do { assert(*(m)); *(m) = 0; } while (0)
static uint64_t esp_timer_get_time(void) { assert(!owner_mux); return now; }
struct ble_gap_event { struct { int status; uint16_t conn_handle; } connect; };
typedef struct {
    uint32_t connection_generation;
    uint16_t conn_handle;
    int status, kind;
    uint64_t received_us;
} callback_event_t;
struct ble_gap_conn_desc {
    uint16_t conn_itvl, conn_latency, supervision_timeout;
    uint8_t role;
    struct { uint8_t encrypted, authenticated, bonded, authorize, key_size; } sec_state;
};
static unsigned lookups;
static int ble_gap_conn_find(uint16_t handle, struct ble_gap_conn_desc *desc) {
    assert(!owner_mux && handle == 0x77);
    ++lookups;
    desc->conn_itvl = 24;
    desc->sec_state.encrypted = 1;
    return 0;
}
#include "link.inc"
static void queue_callback_event(callback_event_t *event, bool advertisement) {
    assert(!owner_mux && !advertisement && event->kind == EVENT_CONNECT);
    if (event->connection_generation == 30)
        assert(read_trace().connected_at_us == now);
    ++queued;
}
#include "birth.inc"
static void connected(struct ble_gap_event *event, uint32_t generation) {
    void *argument = (void *)(uintptr_t)generation;
    callback_event_t copy = {.received_us = now};
    switch (BLE_GAP_EVENT_CONNECT) {
#include "gap.inc"
    }
}

int main(void) {
    scale_connect();
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_CONNECTING,
        COFFEE_SCALE_STAGE_CONNECT, 11));
    assert(coffee_scale_lifecycle_begin_attempt_locked(30));
    coffee_scale_att_trace_init();
    assert(coffee_scale_att_trace_set_storage(records, 4));
    assert(coffee_scale_att_trace_arm(1, 100, 45000));
    now = 101;
    coffee_ble_diag_att_trace_connection_birth(0x77, 29);
    coffee_ble_diag_att_trace_connection_birth(BLE_HS_CONN_HANDLE_NONE, 30);
    assert(!read_trace().connection_birth_seen);
    struct ble_gap_event event = {.connect = {.conn_handle = 0x77}};
    connected(&event, 29);
    assert(!lookups);
    assert(!read_trace().connected_at_us);
    now = 105;
    coffee_ble_diag_att_trace_connection_birth(0x77, 30);
    assert(read_trace().connection_birth_seen && !read_trace().connected_at_us);
    now = 120;
    connected(&event, 30);
    coffee_scale_link_diag_snapshot_t history;
    portENTER_CRITICAL(&owner_mux);
    coffee_scale_link_diag_snapshot(&history);
    portEXIT_CRITICAL(&owner_mux);
    assert(lookups == 1 && history.status.count == 1);
    const coffee_scale_link_diag_event_t *link = &history.events[0];
    assert(link->kind == COFFEE_SCALE_LINK_DIAG_CONNECT);
    assert(link->generation == 30 && link->connection_handle == 0x77);
    assert(link->time_us == now && !link->status);
    assert(link->flags & COFFEE_SCALE_LINK_DIAG_ACTUAL_VALID);
    assert(link->data.actual.interval == 24);
    assert(link->data.actual.security_flags == COFFEE_SCALE_LINK_DIAG_SECURITY_ENCRYPTED);
    assert(queued == 2 && read_trace().connection_birth_at_us == 105);
    assert(coffee_scale_lifecycle_take_connection_attempt_locked(30, true));
    return 0;
}
