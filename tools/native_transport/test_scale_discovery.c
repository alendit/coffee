// Platform substitutions are the NimBLE peer type, driver results and clock.
#include "scale_session.h"
#include <string.h>
typedef struct { uint8_t type, val[6]; } ble_addr_t;
#include "bookoo_scale_discovery.h"

static const ble_addr_t saved = { 1, {1, 2, 3, 4, 5, 6} };
static const scale_candidate_t known = { .address_type = 1, .address = {1, 2, 3, 4, 5, 6},
    .rssi = -42, .name = "saved" };
static const scale_candidate_t other = { .address_type = 0, .address = {1, 2, 3, 4, 5, 6},
    .rssi = -36, .has_service = true, .name = "other" };

static void reconnect(void) {
    coffee_scale_lifecycle_reset_host();
    assert(coffee_scale_configure_locked(&saved));
    assert(coffee_scale_lifecycle_request_start_locked(1));
    coffee_scale_lifecycle_start_error_locked(-5, 2);
    assert(coffee_scale_lifecycle_request_start_locked(3));
    assert(coffee_scale_lifecycle_begin_activation_locked(4));
    assert(coffee_scale_lifecycle_nimble_init_result_locked(0, 5));
    assert(coffee_scale_lifecycle_host_task_result_locked(0, 6));
    assert(coffee_scale_lifecycle_on_sync_locked(7));
    assert(coffee_scale_selected_locked(NULL));
    assert(coffee_scale_configure_locked(&saved));
    ble_addr_t different = saved;
    different.type = 0;
    assert(!coffee_scale_configure_locked(&different));
    assert(scale_view().status.state == COFFEE_SCALE_RECONNECTING);
}

static uint32_t scan(int32_t duration) {
    int32_t ms = 0;
    uint32_t generation = coffee_scale_scan_begin_locked(&ms);
    assert(generation && ms == duration);
    assert(!coffee_scale_scan_begin_locked(&ms));
    return generation;
}

static void exact_peer_after_retry(void) {
    reconnect();
    ble_addr_t peer = {0};
    uint32_t first = scan(2000);
    assert(!coffee_scale_reserve_scan_locked());
    assert(coffee_scale_scan_observe_locked(first, &other));
    assert(!coffee_scale_scan_finish_locked(first, 0, 10, &peer));
    assert(coffee_scale_lifecycle_take_retry_locked(500010));
    uint32_t second = scan(2000);
    assert(first != second);
    assert(coffee_scale_scan_observe_locked(first, &known));
    assert(!coffee_scale_scan_finish_locked(first, -10, 500020, &peer));
    assert(coffee_scale_lifecycle_retry_deadline_locked() == UINT64_MAX);
    assert(coffee_scale_scan_observe_locked(second, &known));
    assert(scale_view().status.state == COFFEE_SCALE_RECONNECTING);
    assert(coffee_scale_scan_finish_locked(second, 0, 500030, &peer));
    assert(!memcmp(&peer, &saved, sizeof(peer)));
    assert(scale_view().status.state == COFFEE_SCALE_CONNECTING);
    assert(!coffee_scale_scan_finish_locked(second, 0, 500031, &peer));

    // The address returned by the scan is a detached copy. A stale
    // completion and a failed dial must never attach it to a new link.
    ble_addr_t out = saved;
    const ble_addr_t empty = {0};
    assert(coffee_scale_lifecycle_begin_attempt_locked(31));
    coffee_scale_dial_started_locked(31, &peer);
    assert(!coffee_scale_lifecycle_take_connection_attempt_locked(30, true));
    assert(!coffee_scale_peer_locked(&out.type, out.val));
    assert(!memcmp(&out, &empty, sizeof(out)));
    assert(coffee_scale_lifecycle_take_connection_attempt_locked(31, false));
    assert(!coffee_scale_peer_locked(&out.type, out.val));
    assert(coffee_scale_lifecycle_begin_attempt_locked(32));
    coffee_scale_dial_started_locked(32, &peer);
    peer.type = 0;
    coffee_scale_dial_started_locked(31, &peer);
    assert(coffee_scale_lifecycle_take_connection_attempt_locked(32, true));
    assert(coffee_scale_peer_locked(&out.type, out.val));
    assert(!memcmp(&out, &saved, sizeof(out)));
    coffee_scale_disconnect_peer_locked();
    assert(!coffee_scale_peer_locked(&out.type, out.val));
    assert(!memcmp(&out, &empty, sizeof(out)));
    assert(coffee_scale_selected_locked(&out));
    assert(!memcmp(&out, &saved, sizeof(out)));
}

static void manual_requests(void) {
    reconnect();
    ble_addr_t peer = {0};
    assert(coffee_scale_reserve_scan_locked());
    coffee_scale_submitted_locked(true);
    assert(coffee_scale_manual_queued_locked());
    assert(!coffee_scale_reserve_scan_locked());
    assert(coffee_scale_dequeue_locked(10, true, false, &peer) == SCALE_STOP_SCAN);
    assert(coffee_scale_waiting_locked());
    assert(!coffee_scale_reserve_scan_locked());
    assert(coffee_scale_lifecycle_reconnect_locked(19, 11));
    assert(coffee_scale_resume_locked(12, &peer) == SCALE_SCAN);
    assert(coffee_scale_resume_locked(13, &peer) == SCALE_IDLE);
    uint32_t gen = scan(8000);
    assert(coffee_scale_scan_observe_locked(gen, &known));
    assert(coffee_scale_scan_observe_locked(gen, &other));
    scale_candidate_t row = other;
    row.name[0] = 0;
    row.rssi = 127;
    assert(coffee_scale_scan_observe_locked(gen, &row));
    for (unsigned i = 2; i < COFFEE_BLE_MAX_CANDIDATES; ++i) {
        row.address[0] = i;
        assert(coffee_scale_scan_observe_locked(gen, &row));
    }
    row.address[0] = 99;
    assert(!coffee_scale_scan_observe_locked(gen, &row));
    uint32_t callbacks_lost, advertisements_lost;
    coffee_scale_drops_locked(&callbacks_lost, &advertisements_lost);
    assert(callbacks_lost == 0 && advertisements_lost == 1);
    assert(!coffee_scale_scan_finish_locked(gen, 0, 15, &peer));
    assert(scale_view().status.state == COFFEE_SCALE_SELECTABLE);
    uint32_t generation;
    scale_candidate_t candidates[COFFEE_BLE_MAX_CANDIDATES];
    assert(coffee_scale_candidates_locked(candidates, &generation) == COFFEE_BLE_MAX_CANDIDATES);
    assert(generation == gen && !strcmp(candidates[1].name, "other"));
    assert(candidates[1].rssi == -36 && candidates[1].has_service);

    assert(!coffee_scale_reserve_selection_locked(1, gen - 1, &row));
    assert(!coffee_scale_reserve_selection_locked(8, gen, &row));
    assert(coffee_scale_reserve_selection_locked(1, gen, &row));
    coffee_scale_submitted_locked(false);
    assert(coffee_scale_selected_locked(&peer) && peer.type == 1);
    scale_connect();
    assert(coffee_scale_reserve_selection_locked(1, gen, &row));
    coffee_scale_submitted_locked(true);
    assert(coffee_scale_dequeue_locked(20, true, true, &peer) == SCALE_IDLE);
    assert(coffee_scale_waiting_locked());
    assert(coffee_scale_lifecycle_reconnect_locked(19, 21));
    assert(coffee_scale_resume_locked(22, &peer) == SCALE_CONNECT);
    assert(peer.type == 0 && !memcmp(peer.val, other.address, 6));
    assert(!coffee_scale_waiting_locked());
}

static void disconnect_before_dequeue(void) {
    coffee_scale_lifecycle_reset_host();
    scale_connect();
    ble_addr_t peer = {0};
    assert(coffee_scale_reserve_scan_locked());
    coffee_scale_submitted_locked(true);
    assert(coffee_scale_lifecycle_reconnect_locked(19, 30));
    assert(!coffee_scale_waiting_locked());
    assert(coffee_scale_resume_locked(31, &peer) == SCALE_IDLE);
    assert(coffee_scale_lifecycle_schedule_reconnect_retry_us_locked(32));
    assert(coffee_scale_dequeue_locked(33, false, false, &peer) == SCALE_SCAN);
    assert(coffee_scale_lifecycle_retry_deadline_locked() == UINT64_MAX);
    coffee_scale_scan_error_locked(4, 34);
    assert(scale_view().status.state == COFFEE_SCALE_SELECTABLE);
    assert(coffee_scale_reserve_scan_locked());
    coffee_scale_submitted_locked(false);
    assert(!coffee_scale_manual_queued_locked());
}

int main(void) {
    exact_peer_after_retry();
    manual_requests();
    disconnect_before_dequeue();
    return 0;
}
