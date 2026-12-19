// Platform substitutions are the NimBLE peer type, driver results and clock.
#include "scale_session.h"
#include "bookoo_scale_gatt.h"
#include "scale_manager.h"
#include "bookoo_scale_timer.h"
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
    assert(!coffee_scale_finish_connection_locked(4, 30, true));
    assert(!coffee_scale_peer_locked(&out.type, out.val));
    assert(!memcmp(&out, &empty, sizeof(out)));
    assert(coffee_scale_finish_connection_locked(4, 31, false));
    assert(!coffee_scale_peer_locked(&out.type, out.val));
    assert(coffee_scale_lifecycle_begin_attempt_locked(32));
    coffee_scale_dial_started_locked(32, &peer);
    peer.type = 0;
    coffee_scale_dial_started_locked(31, &peer);
    assert(coffee_scale_finish_connection_locked(4, 32, true));
    assert(coffee_scale_peer_locked(&out.type, out.val));
    assert(!memcmp(&out, &saved, sizeof(out)));
    assert(coffee_scale_disconnected_locked(4, 32, 0));
    assert(!coffee_scale_peer_locked(&out.type, out.val));
    assert(!memcmp(&out, &empty, sizeof(out)));
    assert(coffee_scale_selected_locked(&out));
    assert(!memcmp(&out, &saved, sizeof(out)));
}

static void manual_requests(void) {
    reconnect();
    scale_connect();
    ble_addr_t peer = {0};
    assert(coffee_scale_reserve_scan_locked());
    coffee_scale_submitted_locked(true);
    assert(coffee_scale_manual_queued_locked());
    assert(!coffee_scale_reserve_scan_locked());
    assert(coffee_scale_next_discovery_locked(10, &peer) == SCALE_STOP_SCAN);
    assert(coffee_scale_waiting_locked());
    assert(!coffee_scale_reserve_scan_locked());
    assert(coffee_scale_link_locked().terminating);
    assert(coffee_scale_disconnected_locked(7, 1, 0));
    assert(coffee_scale_recover_locked(19, 11, false) == SCALE_RECOVERY_RETRY);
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
    assert(coffee_scale_fence_locked(7, 1));
    assert(coffee_scale_next_discovery_locked(20, &peer) == SCALE_IDLE);
    assert(coffee_scale_waiting_locked());
    assert(coffee_scale_disconnected_locked(7, 1, 0));
    assert(coffee_scale_recover_locked(19, 21, false) == SCALE_RECOVERY_RETRY);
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
    assert(coffee_scale_disconnected_locked(7, 1, 0));
    assert(coffee_scale_recover_locked(19, 30, true) == SCALE_RECOVERY_RETRY);
    assert(!coffee_scale_waiting_locked());
    assert(coffee_scale_resume_locked(31, &peer) == SCALE_IDLE);
    assert(coffee_scale_lifecycle_retry_deadline_locked() == 500030);
    assert(coffee_scale_next_discovery_locked(33, &peer) == SCALE_SCAN);
    assert(coffee_scale_lifecycle_retry_deadline_locked() == UINT64_MAX);
    coffee_scale_scan_error_locked(4, 34);
    assert(scale_view().status.state == COFFEE_SCALE_SELECTABLE);
    assert(coffee_scale_reserve_scan_locked());
    coffee_scale_submitted_locked(false);
    assert(!coffee_scale_manual_queued_locked());
}

static void mtu(void) {
    reconnect();
    const uint16_t att = 4;
    uint64_t observed = 0;
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_CONNECTING,
        COFFEE_SCALE_STAGE_CONNECT, 8));
    assert(coffee_scale_lifecycle_begin_attempt_locked(41));
    assert(!coffee_scale_record_mtu_locked(0, 40, att, att, 100, 8));
    assert(!coffee_scale_record_mtu_locked(0, 41, 5, att, 100, 9));
    assert(!coffee_scale_record_mtu_locked(0, 41, att, att, 22, 10));
    assert(coffee_scale_record_mtu_locked(0, 41, att, att, 100, 11));
    assert(coffee_scale_finish_connection_locked(0, 41, true));
    assert(coffee_scale_record_mtu_locked(0, 41, att, att, 100, 12));
    assert(!coffee_scale_record_mtu_locked(0, 41, att, att, 101, 13));
    assert(!coffee_scale_record_mtu_locked(1, 41, att, att, 100, 14));
    assert(!coffee_scale_finish_connection_locked(0, 40, false));
    assert(!coffee_scale_fence_locked(0, 40));
    assert(coffee_scale_peer_mtu_locked(0, 41, att, &observed) == 100 && observed == 11);
    assert(!coffee_scale_peer_mtu_locked(1, 41, att, &observed) && !observed);
    assert(coffee_scale_fence_locked(0, 41));
    assert(!coffee_scale_record_mtu_locked(0, 41, att, att, 100, 15));
    assert(!coffee_scale_peer_mtu_locked(0, 41, att, &observed));
    assert(coffee_scale_disconnected_locked(0, 41, 0));
    assert(coffee_scale_recover_locked(19, 16, true) == SCALE_RECOVERY_RETRY);
    scale_connect_as(0, 42);
    assert(!coffee_scale_record_mtu_locked(0, 41, att, att, 100, 17));
    assert(coffee_scale_record_mtu_locked(0, 42, att, att, 23, 18));
    assert(coffee_scale_peer_mtu_locked(0, 42, att, &observed) == 23 && observed == 18);
}

static void probe(void) {
    const uint32_t mtu = COFFEE_SCALE_DIAG_PROBE_MTU;
    const uint32_t command = COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS;
    uint32_t id = 0, generation = 0;
    uint16_t handle = 0, value = 0, descriptor = 0;
    coffee_scale_diag_probe_t view;
    reconnect();
    assert(!coffee_scale_probe_request_locked(mtu, true, &id));
    scale_connect_as(7, 2);
    coffee_scale_handles_locked(&(coffee_radio_handles_t){ .mtu = 247 });
    assert(!coffee_scale_probe_request_locked(mtu, false, &id));
    assert(coffee_scale_probe_request_locked(mtu, true, &id) && id == 1);
    coffee_scale_probe_commit_locked(mtu, id);
    assert(coffee_scale_probe_busy_locked());
    assert(coffee_scale_probe_request_locked(command, true, &id) && !id);
    assert(coffee_scale_probe_start_locked(mtu, 1, true, -1, &handle, &generation));
    assert(handle == 7 && generation == 2);
    assert(coffee_scale_probe_generation_locked(1, 7) == 2);
    assert(!coffee_scale_probe_generation_locked(1, 8));
    assert(!coffee_scale_probe_matches_locked(command, 1, 7, 2));
    assert(!coffee_scale_probe_matches_locked(mtu, 1, 7, 3));
    assert(coffee_scale_probe_finish_locked(1, 7, 2, 0, 247));

    // Queue full. The last result stays visible and the next ID is unchanged.
    assert(coffee_scale_probe_request_locked(command, true, &id) && id == 2);
    coffee_scale_probe_snapshot_locked(&view, &value, &descriptor);
    assert(view.state == COFFEE_SCALE_DIAG_STATE_COMPLETE && view.request_id == 1);
    assert(view.value == 247 && value == 247 && !descriptor && !view.status);
    assert(coffee_scale_probe_request_locked(command, true, &id) && id == 2);
    coffee_scale_probe_commit_locked(command, id);
    assert(coffee_scale_probe_start_locked(command, 2, true, -1, &handle, &generation));
    assert(!coffee_scale_probe_generation_locked(1, 7));
    assert(!coffee_scale_probe_finish_locked(1, 7, 2, 0, 23));
    assert(coffee_scale_probe_matches_locked(command, 2, 7, 2));
    coffee_scale_probe_descriptor_locked(2, 7, 2, 12);
    coffee_scale_probe_descriptor_locked(1, 7, 2, 18);
    assert(!coffee_scale_disconnected_locked(7, 1, -6));
    coffee_scale_probe_snapshot_locked(&view, &value, &descriptor);
    assert(descriptor == 12 && coffee_scale_probe_matches_locked(command, 2, 7, 2));
    assert(coffee_scale_disconnected_locked(7, 2, -5));
    assert(!coffee_scale_probe_finish_locked(2, 7, 2, 0, 17));
    coffee_scale_probe_snapshot_locked(&view, &value, &descriptor);
    assert(view.state == COFFEE_SCALE_DIAG_STATE_UNKNOWN && view.status == -5);
    assert(!descriptor && !value);
    assert(coffee_scale_recover_locked(19, 10, true) == SCALE_RECOVERY_RETRY);
    scale_connect_as(7, 3);
    coffee_scale_probe_snapshot_locked(&view, &value, &descriptor);
    assert(!descriptor && !value && view.state == COFFEE_SCALE_DIAG_STATE_UNKNOWN);
    assert(coffee_scale_probe_request_locked(mtu, true, &id) && id == 3);
    coffee_scale_probe_commit_locked(mtu, id);
    assert(coffee_scale_probe_start_locked(mtu, id, true, -1, &handle, &generation));
    assert(!coffee_scale_probe_finish_locked(2, 7, 2, 0, 17));
    assert(coffee_scale_probe_finish_locked(3, 7, 3, 0, 247));

    // One descriptor read per subscription, fenced against late callbacks
    // and a second empty completion. Tare and probes wait for this read.
    coffee_scale_readback_t snapshot;
    coffee_scale_readback_snapshot_locked(&snapshot);
    assert(snapshot.status == -1 && !snapshot.started && !snapshot.seen);
    assert(!coffee_scale_readback_begin_locked(6, 12));
    assert(coffee_scale_readback_begin_locked(7, 12) == 3);
    assert(!coffee_scale_readback_begin_locked(7, 12));
    assert(coffee_scale_probe_busy_locked());
    assert(!coffee_scale_probe_request_locked(mtu, true, &id));
    coffee_scale_readback_t response = { .connection = 7, .attribute = 11 };
    coffee_scale_readback_result_locked(3, &response, true, false);
    coffee_scale_readback_result_locked(3, &response, false, false);
    response.attribute = 12;
    coffee_scale_readback_result_locked(2, &response, true, false);
    coffee_scale_readback_snapshot_locked(&snapshot);
    assert(snapshot.status == -2 && snapshot.started && !snapshot.seen);
    response.length = 5;
    response.value[0] = 1;
    response.value[1] = 9;
    coffee_scale_readback_result_locked(3, &response, true, false);
    response.status = -7;
    coffee_scale_readback_result_locked(3, &response, false, true);
    coffee_scale_readback_snapshot_locked(&snapshot);
    assert(snapshot.seen && !snapshot.status && snapshot.attribute == 12);
    assert(snapshot.length == 5 && snapshot.value[0] == 1 && snapshot.value[1] == 9);
    assert(!coffee_scale_probe_busy_locked());
    assert(!coffee_scale_readback_begin_locked(7, 12));
    assert(coffee_scale_disconnected_locked(7, 3, 19));
    assert(coffee_scale_recover_locked(19, 20, true) == SCALE_RECOVERY_RETRY);
    scale_connect_as(7, 4);
    assert(coffee_scale_readback_begin_locked(7, 16) == 4);
    response = (coffee_scale_readback_t){ .connection = 7, .status = -5 };
    coffee_scale_readback_result_locked(4, &response, false, true);
    coffee_scale_readback_snapshot_locked(&snapshot);
    assert(snapshot.status == -5 && snapshot.seen && !snapshot.attribute);
}

static void fence(void) {
    reconnect();
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_CONNECTING,
        COFFEE_SCALE_STAGE_CONNECT, 8));
    assert(coffee_scale_lifecycle_begin_attempt_locked(41));
    assert(coffee_scale_finish_connection_locked(0, 41, true));
    coffee_scale_handles_locked(&(coffee_radio_handles_t){ .command = 9, .notify = 8, .cccd = 10 });
    assert(coffee_scale_link_locked().command == 9);
    coffee_scale_ingress_locked(0, 8);
    coffee_scale_ingress_locked(2, 9);
    assert(!coffee_scale_fence_locked(0, 40));
    assert(!coffee_scale_fence_locked(1, 41));
    assert(coffee_scale_fence_locked(0, 41));
    assert(coffee_scale_link_locked().disconnecting);
    assert(coffee_scale_disconnected_locked(0, 41, 0));
    assert(!coffee_scale_disconnected_locked(0, 41, 0));
    assert(coffee_scale_recover_locked(19, 10, true) == SCALE_RECOVERY_RETRY);
    scale_connect_as(0, 42);
    coffee_radio_handles_t handles;
    uint64_t since;
    assert(coffee_scale_gatt_status_locked(&handles, &since) == 5);
    assert(!handles.command && !handles.notify && !handles.cccd && !since);
    assert(!coffee_scale_timer_link_locked().ready);
    coffee_scale_handles_locked(&(coffee_radio_handles_t){ .command = 12, .notify = 11, .cccd = 13 });
    assert(coffee_scale_ready_locked(99) == 13);
    assert(coffee_scale_gatt_status_locked(&handles, &since) == 6);
    assert(handles.notify == 11 && handles.command == 12 && since == 99);
    assert(coffee_scale_timer_link_locked().ready_us == 99);
    coffee_scale_notifications_t notices;
    coffee_scale_notifications_locked(&notices);
    assert(notices.ingress == 1 && !notices.ingress_connection && notices.ingress_attribute == 8);
    assert(!coffee_scale_notify_locked(41, 0, 11, 20, true));
    assert(!coffee_scale_notify_locked(42, 0, 8, 20, true));
    assert(!coffee_scale_notify_locked(42, 0, 11, 0, false));
    assert(coffee_scale_notify_locked(42, 0, 11, 20, true));
    coffee_scale_notify_failed_locked(false);
    assert(coffee_scale_notify_locked(42, 0, 11, SIZE_MAX, true));
    coffee_scale_notify_failed_locked(true);
    coffee_scale_notifications_locked(&notices);
    assert(notices.matches == 2 && notices.callbacks == 5 && notices.rejections == 3);
    assert(notices.copies_failed == 1 && notices.handoffs_failed == 1 && notices.reason == 6);
    assert(notices.length == UINT16_MAX && notices.attribute == 11);
    assert(!coffee_scale_disconnected_locked(0, 41, 0));
    assert(coffee_scale_link_locked().ready);
}

static void recovery(void) {
    reconnect();
    scale_connect_as(7, 2);
    assert(coffee_scale_recover_locked(19, 10, true) == SCALE_RECOVERY_TERMINATE);
    assert(coffee_scale_recover_locked(19, 11, true) == SCALE_RECOVERY_WAIT);
    assert(coffee_scale_lifecycle_retry_deadline_locked() == UINT64_MAX);
    assert(coffee_scale_disconnected_locked(7, 2, 0));
    const uint64_t delays[] = {500000, 1500000, 30000000, 30000000};
    uint64_t time = 12;
    for (unsigned i = 0; i < 4; ++i) {
        assert(coffee_scale_recover_locked(19, time, true) == SCALE_RECOVERY_RETRY);
        time += delays[i];
        assert(coffee_scale_lifecycle_retry_deadline_locked() == time);
        assert(!coffee_scale_lifecycle_take_retry_locked(time - 1));
        assert(coffee_scale_lifecycle_take_retry_locked(time));
    }
    coffee_scale_lifecycle_fail_locked(COFFEE_SCALE_STAGE_HOST_SYNC, -1);
    assert(coffee_scale_recover_locked(19, time, true) == SCALE_RECOVERY_IGNORE);
}

int main(int argc, char **argv) {
    if (argc == 2) {
        if (!strcmp(argv[1], "probe")) probe();
        else if (!strcmp(argv[1], "mtu")) mtu();
        else if (!strcmp(argv[1], "fence")) fence();
        else if (!strcmp(argv[1], "recovery")) recovery();
        else return 1;
        return 0;
    }
    exact_peer_after_retry();
    manual_requests();
    disconnect_before_dequeue();
    return 0;
}
