/* Drive the same connection owner and callback table used by FreeRTOS.
 * Operations return asynchronously through the manager's callback queue. */
#include "scale_manager.h"
#include <assert.h>
#include <string.h>
#include "scale_host.h"

enum { EARLY, LOCAL, PEER, MTU_REJECTED, EXPIRED, FAILED, CALL_FAILED, CONNECT_FAILED, TIMER_EXPIRED, DISCONNECTED, INVALID_CALLBACK };
static unsigned scenario, waits, cursor, stages, retries, probes, ready;
static coffee_radio_handles_t seen;

enum { DONE = 14, ALREADY = 15, TIMEOUT = 16, BROKEN = 17 };
#include "bookoo_scale_timer.h"
#include "bookoo_scale_link_diag.h"
typedef struct { uint8_t type, val[6]; } ble_addr_t;
#include "bookoo_scale_discovery.h"
static unsigned tares, scans, disconnects;
static bool synced;
static uint32_t scan_generation;

static bool taken;
static unsigned deferred;
static unsigned streams, requests, submitted, writes, timer_writes, attempts;
bool coffee_scale_enqueue_tare_locked(uint32_t ticket, bool automatic) {
    assert(automatic);
    assert(owner_mux && scenario == TIMER_EXPIRED && ticket != 0);
    ++attempts;
    return false; // a full queue cannot block the timer command
}
static bool stale;

static void dial(void) {
    const ble_addr_t peer = {1, {1,2,3,4,5,6}};
    portENTER_CRITICAL(&owner_mux);
    if (scenario != DISCONNECTED) assert(coffee_scale_lifecycle_on_sync_locked(5));
    assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_CONNECTING,
        COFFEE_SCALE_STAGE_CONNECT, 6));
    assert(coffee_scale_lifecycle_begin_attempt_locked(42));
    coffee_scale_dial_started_locked(42, &peer);
    if (scenario == EARLY)
        assert(coffee_scale_record_mtu_locked(8, 42, 4, 4, 64, 10100));
    portEXIT_CRITICAL(&owner_mux);
}

static void start_writes(void) {
    portENTER_CRITICAL(&owner_mux);
    coffee_timer_link_t link = coffee_scale_timer_link_locked();
    assert(link.ready && link.generation == 42 && link.ready_us == 10100);
    coffee_bookoo_timer_event_t event = {
        .phase = COFFEE_BOOKOO_TIMER_PHASE_SHOT_START, .shot_start_us = 11000,
        .phase_at_us = 11000, .shot_id = "local",
    };
    uint8_t payload[6];
    assert(coffee_timer_admit(&event, true, 11000, 5000, BROKEN));
    if (scenario == TIMER_EXPIRED) {
        portEXIT_CRITICAL(&owner_mux);
        return;
    }
    assert(coffee_timer_drain(&link, 11001, 5000));
    assert(coffee_timer_prepare(&link, false, 11002, 5000, BROKEN, payload)
        == COFFEE_BOOKOO_TIMER_COMMAND_RESET);
    coffee_tare_input_t input = {
        .automatic = 1, .ticket = 1, .generation = 42, .now_us = 11003,
    };
    assert(coffee_tare_step(COFFEE_TARE_CMD_ENQUEUED, &input, NULL));
    portEXIT_CRITICAL(&owner_mux);
}
static const coffee_radio_link_t responses[] = {
    { .kind = COFFEE_RADIO_LINK_BEGIN },
    { .kind = COFFEE_RADIO_RX_SETUP,
      .mtu = 64 },
    { .kind = COFFEE_RADIO_RX_SERVICE,
      .uuid = 1, .start = 6, .end = 24 },
    { .kind = COFFEE_RADIO_RX_SERVICE,
      .status = DONE },
    { .kind = COFFEE_RADIO_RX_CHARACTERISTIC,
      .uuid = 2,
      .properties = 16, .definition = 8, .value = 9 },
    { .kind = COFFEE_RADIO_RX_CHARACTERISTIC,
      .uuid = 3,
      .properties = 24, .definition = 15, .value = 16 },
    { .kind = COFFEE_RADIO_RX_CHARACTERISTIC,
      .status = DONE },
    { .kind = COFFEE_RADIO_RX_DESCRIPTOR,
      .source = 9, .uuid = 4, .value = 10 },
    { .kind = COFFEE_RADIO_RX_DESCRIPTOR,
      .status = DONE },
    { .kind = COFFEE_RADIO_RX_WRITE, .subkind = COFFEE_RADIO_SUBSCRIBE_WRITE },
};

static uint64_t clock_us(void) {
    assert(!owner_mux);
    return 10100;
}
static int exchange(void *ctx, uint16_t conn, uint32_t generation) {
    assert(!ctx && conn == 8 && generation == 42 && stages++ == 0);
    return scenario == PEER || scenario == EXPIRED ? ALREADY : 0;
}
static int discover(void *ctx, uint16_t conn, uint32_t generation) {
    assert(!ctx && conn == 8 && generation == 42);
    assert(stages == (scenario != EARLY));
    assert(!owner_mux && scale_view().status.stage == COFFEE_SCALE_STAGE_SERVICE_DISCOVERY);
    stages = 2;
    return scenario == FAILED ? BROKEN : 0;
}
static int characteristics(void *ctx, uint16_t conn, uint32_t generation,
                           uint16_t start, uint16_t end) {
    assert(!ctx && conn == 8 && generation == 42 && stages++ == 2);
    assert(!owner_mux && scale_view().status.stage == COFFEE_SCALE_STAGE_CHARACTERISTIC_DISCOVERY);
    assert(start == 6 && end == 24);
    return 0;
}
static int descriptors(void *ctx, uint16_t conn, uint32_t generation,
                       uint16_t start, uint16_t end, uint32_t id) {
    assert(!ctx && conn == 8 && generation == 42);
    if (id) assert(id == 1 && start == 16 && end == 24 && stages++ == 5);
    else {
        assert(!owner_mux && scale_view().status.stage == COFFEE_SCALE_STAGE_CCCD_DISCOVERY);
        assert(start == 9 && end == 14 && stages++ == 3);
    }
    return 0;
}
static int subscribe(void *ctx, uint16_t conn, uint32_t generation,
                     uint16_t handle, uint32_t id) {
    assert(!ctx && conn == 8 && generation == 42);
    if (id) assert(id == 1 && handle == 17 && stages++ == 6);
    else {
        assert(!owner_mux && scale_view().status.state == COFFEE_SCALE_SUBSCRIBING);
        assert(handle == 10 && stages++ == 4);
    }
    return 0;
}

static int startup(uint8_t command, coffee_radio_turn_t *turn) {
    switch (command) {
    case COFFEE_RADIO_BEGIN:
        turn->config = (coffee_radio_config_t){
            .timeout_us = 5000, .timeout = TIMEOUT, .invalid = -1, .invalid_argument = -2,
            .already = ALREADY, .done = DONE, .cid = 4,
            .notify_flag = 16, .write_flag = 8,
            .service = 1, .notify = 2, .command = 3, .cccd = 4,
        };
        return 1;
    case COFFEE_RADIO_FENCE:
        turn->now_us = 101;
        return 0;
    case COFFEE_RADIO_PARK: assert(false); return -1;
    default: return 0;
    }
}

static int service(uint8_t command, coffee_radio_turn_t *turn,
                   coffee_scale_raw_frame_t *batch,
                   const coffee_shot_scale_event_t *event) {
    (void)batch;
    (void)event;
    switch (command) {
    case COFFEE_RADIO_WAIT: {
        uint32_t expected = UINT32_MAX;
        if (waits && (scenario == CALL_FAILED || scenario == CONNECT_FAILED))
            expected = waits == 1 ? 500 : 495;
        if (waits == 1 && (scenario == EXPIRED || scenario == DISCONNECTED)) expected = 5;
        if (waits == 1 && scenario == LOCAL) expected = 7;
        // Use the same clock as the write, without resetting to the previous wake.
        if (waits == 1 && scenario == TIMER_EXPIRED) expected = 5;
        if (waits == 3 && scenario == LOCAL) expected = 2498;
        assert(turn->wait_ms == expected);
        return ++waits <= (scenario == LOCAL ? 3U : 2U) ? 0 : -1;
    }
    case COFFEE_RADIO_ADDRESS:
        assert(!owner_mux);
        turn->address_type = 2;
        return 0;
    case COFFEE_RADIO_SCAN:
        assert(!owner_mux && scenario == DISCONNECTED && turn->own_address_type == 2);
        ++scans;
        scan_generation = turn->generation;
        assert(scan_generation && turn->scan_ms == 8000);
        return 0;
    case COFFEE_RADIO_STOP_SCAN:
        assert(!owner_mux && turn->link.connection == 8 && turn->link.generation == 42);
        assert(coffee_scale_fence_locked(8, 42));
        coffee_scale_link_diag_init();
        coffee_scale_link_diag_record_termination(10100, 8, 42,
            COFFEE_SCALE_LINK_DIAG_ORIGIN_MANUAL_SCAN, 0x13, 0);
        return 0;
    case COFFEE_RADIO_RECORD:
        if (event->reason == COFFEE_SHOT_SCALE_REASON_STREAM_READY) {
            assert(!owner_mux && !streams && !ready && event->generation == 42);
            assert(event->address_type == 1 && event->address[5] == 6);
            assert(scale_view().status.state == COFFEE_SCALE_READY);
            ++streams;
            return 0;
        }
        if (scenario == DISCONNECTED) {
            assert(!owner_mux && event->generation == 42 && event->detail_status == BROKEN);
            if (!disconnects++) {
                assert(event->reason == COFFEE_SHOT_SCALE_REASON_DISCONNECT);
                assert(event->received_us == 10101);
            } else {
                assert(event->reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN);
                assert(event->request_id == 2 && event->received_us == turn->now_us);
            }
            return 0;
        }
        assert(!owner_mux && scenario == LOCAL && event->request_id == 1 && event->generation == 42);
        if (event->reason == COFFEE_SHOT_SCALE_REASON_TARE_REQUEST) {
            assert(!requests++ && !submitted && event->detail_status == 0);
            return 0;
        }
        if (event->reason == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED) {
            assert(requests == 1 && !submitted++ && event->detail_status == COFFEE_SHOT_SCALE_TARE_AT_SHOT_START);
            return 0;
        }
        assert(writes == 1 && event->received_us == 12005);
        assert(event->reason == COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE);
        assert(event->request_id == 1 && event->generation == 42);
        ++tares;
        return 0;
    case COFFEE_RADIO_TIMER_WRITE:
        assert(!owner_mux && scenario == TIMER_EXPIRED && attempts == 1 && !timer_writes++);
        assert(turn->link.connection == 8 && turn->link.generation == 42 && turn->link.value == 16);
        assert(!memcmp(turn->payload, (uint8_t[]){3, 10, 6, 0, 0, 15}, 6));
        return 0;
    case COFFEE_RADIO_WRITE_TARE:
        assert(!owner_mux && submitted == 1 && writes++ == 0);
        assert(turn->link.connection == 8 && turn->link.generation == 42 && turn->link.value == 16);
        assert(!memcmp(turn->payload, (uint8_t[]){3, 10, 1, 0, 0, 8}, 6));
        return 0;
    case COFFEE_RADIO_REQUEST:
        if (taken) return 0;
        if (scenario == CALL_FAILED) return 1;
        if (scenario == DISCONNECTED && cursor == 2) {
            turn->request = (coffee_radio_request_t){ .kind = COFFEE_RADIO_LINK_DISCOVERY };
            return 1;
        }
        if (!ready || waits < 2) return 0;
        if (scenario == LOCAL) {
            if (waits == 2) ++deferred;
            turn->request = (coffee_radio_request_t){
                .kind = COFFEE_RADIO_LINK_TARE, .id = 1, .automatic = true,
            };
            return 1;
        }
        if (scenario == EARLY || scenario == PEER || scenario == MTU_REJECTED) {
            uint8_t kind = scenario == EARLY ? COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS :
                COFFEE_SCALE_DIAG_PROBE_MTU;
            uint32_t id;
            assert(coffee_scale_probe_request_locked(kind, true, &id) && id == 1);
            coffee_scale_probe_commit_locked(kind, id);
            turn->request = (coffee_radio_request_t){
                .kind = COFFEE_RADIO_LINK_PROBE, .id = id, .probe_kind = kind,
            };
            return 1;
        }
        return 0;
    case COFFEE_RADIO_DEQUEUE:
        assert(!owner_mux && !taken);
        taken = true;
        if (scenario == LOCAL) assert(waits == 3 && deferred == 1 && !coffee_timer_write_pending());
        if (scenario == CALL_FAILED) {
            scale_select();
            turn->dial = true;
        }
        return 1;
    case COFFEE_RADIO_EXCHANGE_PROBE:
        assert(!owner_mux && taken && turn->link.connection == 8 && turn->link.generation == 42);
        assert(turn->link.request_id == 1);
        return scenario == MTU_REJECTED ? BROKEN : 0;
    case COFFEE_RADIO_CONNECT:
        assert(!owner_mux && scenario == CALL_FAILED);
        assert(coffee_scale_lifecycle_pending_locked(turn->generation));
        return BROKEN;
    case COFFEE_RADIO_CALLBACK:
        if (scenario == INVALID_CALLBACK) {
            if (cursor >= 2) return 0;
            turn->link = (coffee_radio_link_t){
                .kind = cursor++ ? COFFEE_RADIO_LINK_HOST_RESET : UINT8_MAX,
                .status = BROKEN,
            };
            return 1;
        }
        turn->link = (coffee_radio_link_t){ .channel = 4 };
        if (waits == 2 && (scenario == EARLY || scenario == PEER)) {
            assert(taken);
            if (probes == (scenario == EARLY ? 4U : 3U)) return 0;
            unsigned step = probes++;
            turn->link = (coffee_radio_link_t){
                .request_id = step == 0 ? 2 : 1, .connection = 8, .generation = 42,
            };
            if (scenario == PEER) {
                turn->link.kind = COFFEE_RADIO_PROBE_MTU_COMPLETE;
                if (step == 1) turn->link.generation = 41;
                turn->link.value = step == 2 ? 185 : 99;
            } else if (step < 3) {
                turn->link.kind = COFFEE_RADIO_RX_DESCRIPTOR;
                turn->link.subkind = COFFEE_RADIO_PROBE_DESC;
                turn->link.source = 16;
                turn->link.uuid = 4;
                turn->link.value = step == 0 ? 18 : 17;
                if (step == 2) turn->link.status = DONE;
            } else {
                turn->link.kind = COFFEE_RADIO_RX_WRITE;
                turn->link.subkind = COFFEE_RADIO_PROBE_WRITE;
            }
            return 1;
        }
        if (waits >= 2 && scenario == LOCAL) {
            unsigned index = cursor - sizeof(responses)/sizeof(responses[0]);
            if (index >= (waits == 2 ? 3U : 4U)) return 0;
            ++cursor;
            turn->link = (coffee_radio_link_t){
                .kind = COFFEE_RADIO_RX_WRITE,
                .subkind = index % 2 ? COFFEE_RADIO_TARE_WRITE : COFFEE_RADIO_TIMER_RECEIPT,
                .generation = index == 0 ? 41 : 42, .connection = index == 1 ? 7 : 8,
                .received_us = 12002 + index, .status = index == 2 ? BROKEN : 0,
            };
            return 1;
        }
        if (scenario == CALL_FAILED || (scenario == CONNECT_FAILED && cursor)) return 0;
        if ((waits != 1 && scenario != DISCONNECTED) || retries || cursor == sizeof(responses)/sizeof(responses[0])) return 0;
        if (cursor && scenario == EXPIRED) {
            if (cursor > 2) return 0;
            turn->link.kind = COFFEE_RADIO_RX_PEER;
            if (cursor++ == 1) {
                assert(coffee_scale_record_mtu_locked(8, 42, 4, 4, 64, 10100));
                turn->link.channel = 5;
            }
            turn->link.connection = 8;
            turn->link.generation = 42;
            turn->link.mtu = turn->link.channel == 5 ? 64 : 65;
            return 1;
        }
        if (scenario == DISCONNECTED && !synced) {
            synced = true;
            turn->link.kind = COFFEE_RADIO_LINK_SYNC;
            return 1;
        }
        if (scenario == DISCONNECTED && scans == 1 && scan_generation) {
            turn->link = (coffee_radio_link_t){
                .kind = COFFEE_RADIO_LINK_SCAN_COMPLETE, .generation = scan_generation,
            };
            scan_generation = 0;
            return 1;
        }
        if (cursor && scenario == DISCONNECTED) {
            if (cursor == 2) {
                static unsigned late;
                if (!late++) {
                    turn->link = (coffee_radio_link_t){
                        .kind = COFFEE_RADIO_LINK_DISCONNECT, .connection = 8, .generation = 41,
                        .received_us = 10100, .status = BROKEN,
                    };
                    return 1;
                }
                assert(scans == 1 && !disconnects);
                ++cursor;
                turn->link = (coffee_radio_link_t){
                    .kind = COFFEE_RADIO_LINK_DISCONNECT, .connection = 8, .generation = 42,
                    .received_us = 10101, .status = BROKEN,
                };
                return 1;
            }
            if (cursor == 3) {
                ++cursor;
                const uint8_t packet[] = {3, 3, 0xfe, 0x0f, 4, 9, 'B', 1, 'K'};
                turn->link.kind = COFFEE_RADIO_LINK_ADVERTISEMENT;
                turn->link.generation = scan_generation;
                turn->link.rssi = -38;
                turn->link.length = sizeof(packet);
                memcpy(turn->link.advertisement, packet, sizeof(packet));
                return 1;
            }
            if (cursor == 4) {
                ++cursor;
                assert(scan_generation);
                turn->link = (coffee_radio_link_t){
                    .kind = COFFEE_RADIO_LINK_SCAN_COMPLETE, .generation = scan_generation,
                };
                return 1;
            }
            if (cursor++ > 2) return 0;
            assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_SUBSCRIBING,
                COFFEE_SCALE_STAGE_SUBSCRIBE, 10020));
            assert(coffee_scale_lifecycle_transition_locked(COFFEE_SCALE_READY,
                COFFEE_SCALE_STAGE_SUBSCRIBE, 10030));
            coffee_tare_input_t pending = {
                .automatic = 1, .ticket = 2, .generation = 42, .now_us = 10000,
            };
            assert(coffee_tare_step(COFFEE_TARE_CMD_ENQUEUED, &pending, NULL));
            assert(coffee_scale_reserve_scan_locked());
            coffee_scale_submitted_locked(true);
            return 0;
        }
        if (!cursor && !stale) {
            dial();
            stale = true;
            turn->link = (coffee_radio_link_t){
                .kind = COFFEE_RADIO_LINK_BEGIN, .connection = 8, .generation = 41,
                .status = BROKEN,
            };
            return 1;
        }
        if (!cursor) assert(scale_view().status.state == COFFEE_SCALE_CONNECTING);
        turn->link = responses[cursor++];
        turn->link.channel = 4;
        turn->link.connection = 8;
        turn->link.generation = 42;
        turn->link.received_us = 10100;
        if (scenario == EARLY && cursor == 1) {
            assert(!turn->link.mtu);
            ++cursor;
        }
        if (scenario == CONNECT_FAILED) turn->link.status = BROKEN;
        if (scenario == PEER && cursor == 2) {
            assert(coffee_scale_record_mtu_locked(8, 42, 4, 4, 64, 10100));
            turn->link.kind = COFFEE_RADIO_RX_PEER;
        }
        return 1;
    case COFFEE_RADIO_CLOCK:
        if (!waits) turn->now_us = 10000;
        if (waits == 2) turn->now_us = scenario == TIMER_EXPIRED ? 17000 : 15000;
        else if (ready && scenario == TIMER_EXPIRED) turn->now_us = 11001;
        return 0;
    case COFFEE_RADIO_READBACK: {
        uint64_t since;
        assert(!owner_mux && streams == 1 && turn->handles.cccd == 10);
        assert(coffee_scale_gatt_status_locked(&seen, &since) == 6 && since == 10100);
        assert(seen.mtu == 64 && seen.service_start == 6 && seen.service_end == 24);
        assert(seen.notify == 9 && seen.notify_end == 14 && seen.cccd == 10);
        assert(seen.command == 16 && stages == 5);
        assert(coffee_scale_notification_route(true, 8, seen.notify, 8, 9, true)
               == COFFEE_SCALE_GATT_NOTIFY_ACCEPTED);
        if (scenario == LOCAL || scenario == TIMER_EXPIRED) start_writes();
        ++ready;
        return 0;
    }
    case COFFEE_RADIO_TERMINATE:
        assert(!owner_mux && turn->link.connection == 8 && turn->link.generation == 42);
        assert(scale_view().status.state == COFFEE_SCALE_RECONNECTING);
        assert(turn->result == (scenario == FAILED ? BROKEN : TIMEOUT));
        ++retries;
        return 0;
    case COFFEE_RADIO_REARM_CALLBACKS:
        assert((scenario == LOCAL || scenario == TIMER_EXPIRED) && waits == 1);
        return 0;
    default: return 0;
    }
}

int main(void) {
    coffee_radio_driver_t driver = { .startup = startup, .service = service,
        .gatt = { NULL, exchange, discover, characteristics, descriptors, subscribe, -1, clock_us } };
    for (scenario = EARLY; scenario <= INVALID_CALLBACK; ++scenario) {
        stale = taken = false;
        streams = tares = waits = cursor = stages = retries = ready = probes = 0;
        memset(&seen, 0, sizeof(seen));
        coffee_scale_lifecycle_reset_host();
        assert(coffee_scale_lifecycle_request_start_locked(100));
        coffee_scale_task(&driver);
        assert(tares == (scenario == LOCAL));
        if (scenario == INVALID_CALLBACK) {
            assert(cursor == 2 && !streams && !retries);
            assert(scale_view().status.state == COFFEE_SCALE_FAILED);
            assert(scale_view().status.stage == COFFEE_SCALE_STAGE_HOST_SYNC);
            assert(scale_view().status.error_code == -2);
            continue;
        }
        if (scenario == DISCONNECTED) {
            assert(scans == 2 && disconnects == 2);
            coffee_scale_link_diag_snapshot_t history;
            coffee_scale_link_diag_snapshot(&history);
            assert(history.status.count == 2 && !history.status.pending_active);
            assert(history.events[1].kind == COFFEE_SCALE_LINK_DIAG_DISCONNECT);
            assert(history.events[1].flags & COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED);
            scale_candidate_t rows[COFFEE_BLE_MAX_CANDIDATES];
            uint32_t generation;
            assert(coffee_scale_candidates_locked(rows, &generation) == 1);
            assert(generation == scan_generation && rows[0].rssi == -38);
            assert(rows[0].has_service && !strcmp(rows[0].name, "B?K"));
            assert(scale_view().status.state == COFFEE_SCALE_SELECTABLE);
        }
        if (scenario == LOCAL) {
            coffee_bookoo_timer_status_t status;
            portENTER_CRITICAL(&owner_mux);
            coffee_timer_snapshot(&status);
            const coffee_tare_input_t zero = {
                .valid = true, .generation = 42, .sequence = 1, .received_us = 12006,
            };
            assert(coffee_tare_step(COFFEE_TARE_CMD_OBSERVE, &zero, NULL));
            portEXIT_CRITICAL(&owner_mux);
            assert(status.completed_us == 12004 && status.transport_status == BROKEN);
            assert(status.reset_state == COFFEE_BOOKOO_TIMER_COMMAND_ERROR);
        }
        assert(streams == ready);
        if (scenario == CALL_FAILED || scenario == CONNECT_FAILED) {
            assert(!retries && !ready && !stages);
            assert(coffee_scale_lifecycle_retry_deadline_locked() == 510000);
            assert(scale_view().runtime_stage == (scenario == CALL_FAILED ?
                COFFEE_SCALE_STAGE_CONNECT_CALL : COFFEE_SCALE_STAGE_CONNECT_EVENT));
            assert(scale_view().runtime_error == BROKEN);
        } else if (scenario == TIMER_EXPIRED) {
            assert(timer_writes == 1 && retries == 1 && ready == 1 && !coffee_timer_write_pending());
        } else if (scenario == LOCAL) {
            assert(!retries && ready == 1 && stages == 5 && writes == 1);
        } else if (scenario <= MTU_REJECTED) {
            coffee_scale_diag_probe_t view;
            uint16_t mtu, descriptor;
            coffee_scale_probe_snapshot_locked(&view, &mtu, &descriptor);
            assert(!retries && ready == 1 && taken && view.request_id == 1);
            assert(view.connection == 8 && view.generation == 42);
            if (scenario == MTU_REJECTED) {
                assert(view.state == COFFEE_SCALE_DIAG_STATE_FAILED && view.status == BROKEN);
            } else {
                assert(view.state == COFFEE_SCALE_DIAG_STATE_COMPLETE && !view.status);
                if (scenario == EARLY) assert(stages == 7 && view.value == 17 && descriptor == 17);
                else assert(stages == 5 && view.value == 185);
            }
        } else {
            assert(!ready && !probes && retries == (scenario != DISCONNECTED));
            assert(stages == (scenario == FAILED ? 2 : 1));
        }
    }
    return 0;
}
