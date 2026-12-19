#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "scale_session.h"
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
static void link_diag_record_connect(uint16_t h, uint32_t generation, int status, uint64_t at) {
    assert(!owner_mux && generation && h && at == now && !status);
}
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
    assert(!read_trace().connected_at_us);
    now = 105;
    coffee_ble_diag_att_trace_connection_birth(0x77, 30);
    assert(read_trace().connection_birth_seen && !read_trace().connected_at_us);
    now = 120;
    connected(&event, 30);
    assert(queued == 2 && read_trace().connection_birth_at_us == 105);
    assert(coffee_scale_lifecycle_take_connection_attempt_locked(30, true));
    return 0;
}
