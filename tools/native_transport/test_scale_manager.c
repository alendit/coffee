/* Run the actual manager and handoff ring. The driver models radio activity,
 * including producers that replenish queues as quickly as they drain. */
#include "scale_manager.h"
#include "bookoo_scale_lifecycle.h"
#include "bookoo_scale_att_trace.h"
#include <assert.h>
#include <string.h>
#include "scale_host.h"

static bool connecting;
static unsigned expire, fences, parked, started, wakes, requests, callbacks,
    records, publications, rearms, connections;
static const uint8_t address[6] = { 6, 5, 4, 3, 2, 1 };

static void push(uint32_t generation, uint64_t time, int length) {
    uint8_t bytes[20] = {3, 11, 0, 0, 0, 1, '+', 0, 0, 75, '-', 0, 11, 60};
    if (generation == 2) bytes[9] = 0;
    for (unsigned i = 0; i < 19; ++i) bytes[19] ^= bytes[i];
    bool accepted = coffee_scale_handoff_push(bytes, length, time, generation, 1, address);
    assert(accepted == (time < 109 || generation == 2));
}

static void tare_receipt(uint32_t id, uint64_t received, uint32_t sequence) {
    coffee_tare_input_t input = {
        .automatic = 1, .generation = 2, .sequence = sequence, .address_type = 1,
        .received_us = received, .now_us = received - 1, .ticket = id,
    };
    memcpy(input.address, address, sizeof(input.address));
    portENTER_CRITICAL(&owner_mux);
    assert(coffee_tare_step(COFFEE_TARE_CMD_ENQUEUED, &input, NULL));
    assert(coffee_tare_step(COFFEE_TARE_CMD_SUBMIT, &input, NULL));
    assert(coffee_tare_step(COFFEE_TARE_CMD_RECEIPT, &input, NULL));
    portEXIT_CRITICAL(&owner_mux);
}

// Substitute only the clock, NimBLE startup and the OS park. The
// production task checks the same three deadline boundaries on the host.
static int startup(uint8_t command, coffee_radio_turn_t *turn) {
    assert(!owner_mux);
    switch (command) {
    case COFFEE_RADIO_BEGIN:
        turn->config.timeout = 81;
        turn->config.no_memory = 82;
        turn->now_us = 101;
        break;
    case COFFEE_RADIO_INIT: break;
    case COFFEE_RADIO_FENCE:
        turn->now_us = ++fences == expire ? 15000100 : 101 + fences;
        break;
    case COFFEE_RADIO_HOST_START:
        ++started;
        break;
    case COFFEE_RADIO_PARK: ++parked; break;
    default: assert(false); return -1;
    }
    return 0;
}

bool coffee_scale_enqueue_tare_locked(uint32_t ticket, bool automatic) {
    assert(automatic);
    (void)ticket;
    assert(false);
    return false;
}

static int service(uint8_t command, coffee_radio_turn_t *turn,
                   coffee_scale_raw_frame_t *batch,
                   const coffee_shot_scale_event_t *event) {
    assert(!owner_mux);
    // Complete after CONNECT returns so the production manager has
    // published the dialing peer before the asynchronous reply arrives.
    if (connecting) {
        connecting = false;
        scale_complete(7, connections);
    }
    switch (command) {
    case COFFEE_RADIO_WAIT: {
        static const uint32_t waits[] = {3, 0, 1, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
        assert(wakes < 7);
        uint32_t expected = expire == 4 && wakes == 2 ? UINT32_MAX : waits[wakes];
        assert(turn->wait_ms == expected);
        if (wakes == 1 && expire == 5) {
            assert(coffee_scale_att_trace_stop(102002));
            assert(coffee_scale_att_trace_start(102003, 1));
        }
        if (wakes == 3) assert(coffee_scale_att_trace_state() == COFFEE_SCALE_ATT_TRACE_EXPIRED);
        ++wakes;
        if (wakes == 1) {
            for (uint64_t at = 70; at <= 72; ++at) coffee_scale_missed_locked(false, at);
        } else if (expire == 4 && wakes == 2) {
            assert(scale_view().status.state == COFFEE_SCALE_FAILED);
            assert(scale_view().status.stage == COFFEE_SCALE_STAGE_NOTIFY);
            assert(scale_view().status.error_code == 82);
            coffee_scale_missed_locked(true, 73);
            uint32_t callbacks_lost, advertisements_lost;
            coffee_scale_drops_locked(&callbacks_lost, &advertisements_lost);
            assert(callbacks_lost == 4 && advertisements_lost == 1);
        }
        return wakes == (expire == 4 ? 3U : 7U) ? -1 : 0;
    }
    case COFFEE_RADIO_TIMER_WRITE: assert(false); return -1;
    case COFFEE_RADIO_REQUEST:
        if (expire == 4) return 0;
        return 1;
    case COFFEE_RADIO_DEQUEUE:
        if (!requests++) {
            scale_select();
            turn->address_type = 1;
            memcpy(turn->address, address, 6);
            turn->dial = true;
        }
        return 1;
    case COFFEE_RADIO_CALLBACK:
        if (expire == 4) return 0;
        // Replenish the queue with a late reply from another generation.
        turn->link = (coffee_radio_link_t){ .kind = COFFEE_RADIO_RX_SERVICE, .generation = 999 };
        if (wakes == 6 && callbacks == 4 * COFFEE_RADIO_CALLBACKS) {
            tare_receipt(3, 2700001, 1);
            turn->link.kind = COFFEE_RADIO_LINK_HOST_RESET;
            turn->link.received_us = 2700002;
            turn->link.status = 89;
        }
        if (callbacks++ == COFFEE_RADIO_CALLBACKS) {
            assert(turn->sequence == 6);
            scale_select();
            turn->address_type = 1;
            memcpy(turn->address, address, 6);
            turn->dial = true;
        }
        return 1;
    case COFFEE_RADIO_CONNECT:
        ++connections;
        assert(turn->generation == connections);
        connecting = true;
        return 0;
    case COFFEE_RADIO_CLOCK:
        turn->now_us = wakes == 0 ? 100000 : wakes == 1 ? 102002 :
            wakes == 2 ? 103002 : wakes == 3 ? 103003 :
            wakes == 6 ? 2700003 : 2700000;
        return 0;
    case COFFEE_RADIO_DETACH:
        assert(batch && wakes >= 2);
        if (wakes == 2 && expire != 4) {
            push(0, 101, 20); /* stale generation */
            push(1, 102, 3);  /* malformed */
            for (int i = 103; i <= 110; i++) push(1, i, 20);
        } else if (wakes == 4) {
            tare_receipt(1, 120, 0);
            push(2, 130, 20);
        } else if (wakes == 5) {
            tare_receipt(2, 140, 1);
        }
        return (int)coffee_scale_handoff_take(batch,
            COFFEE_SCALE_HANDOFF_CAPACITY, &turn->lost,
            &turn->handoff_first, &turn->handoff_last);
    case COFFEE_RADIO_RECORD:
        if (expire == 4) {
            assert(!records && wakes == 2);
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS);
            assert(event->loss_first_us == 70 && event->loss_last_us == 72);
            assert(event->count == 3 && event->quality_flags == COFFEE_SHOT_SCALE_QUALITY_CALLBACK_LOSS);
            ++records;
            return 1;
        }
        if (wakes == 6) {
            assert(event && !batch && event->generation == 2 && event->scale_sequence == 1);
            assert(event->kind == COFFEE_SHOT_SCALE_QUALITY && event->count == 1);
            assert(event->detail_status == 89);
            if (records == 12) {
                assert(event->reason == COFFEE_SHOT_SCALE_REASON_HOST_FAILURE);
                assert(event->address_type == 1 && !memcmp(event->address, address, 6));
                assert(event->quality_flags == COFFEE_SHOT_SCALE_QUALITY_HOST_FAILURE);
                assert(event->received_us == 2700002 && !event->request_id);
            } else {
                assert(records == 13 && event->reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN);
                assert(event->received_us == 2700003 && event->request_id == 3);
                assert(event->address_type == 1 && !memcmp(event->address, address, 6));
            }
            ++records;
            return 1;
        }
        assert(event && !batch && event->address_type == 1);
        assert(!memcmp(event->address, address, 6));
        if (wakes >= 4) {
            assert(event->generation == 2);
            if (records == 9) {
                assert(wakes == 4 && event->kind == COFFEE_SHOT_SCALE_SAMPLE);
                assert(event->weight_cg == 0 && event->scale_sequence == 1);
            } else {
                assert(event->kind == COFFEE_SHOT_SCALE_QUALITY && event->count == 1);
                assert(event->quality_flags == COFFEE_SHOT_SCALE_QUALITY_TARE);
                if (wakes == 4) {
                    assert(event->reason == COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED);
                    assert(event->request_id == 1 && event->received_us == 130);
                    assert(!event->detail_status && event->scale_sequence == 0);
                } else {
                    assert(event->reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN);
                    assert(event->request_id == 2 && event->received_us == turn->now_us);
                    assert(event->detail_status == BLE_HS_ETIMEOUT && event->scale_sequence == 1);
                }
            }
            ++records;
            return 1;
        }
        assert(wakes == 2); /* No duplicate losses on the empty second turn. */
        if (records == 0) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS);
            assert(event->loss_first_us == 109 && event->loss_last_us == 110);
            assert(event->count == 2 && event->generation == 1);
            assert(event->quality_flags == COFFEE_SHOT_SCALE_QUALITY_HANDOFF_LOSS);
        } else if (records == 1) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_STALE_GENERATION);
        } else if (records == 2) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_MALFORMED);
        } else {
            assert(event->kind == COFFEE_SHOT_SCALE_SAMPLE && event->weight_cg == 75);
            assert(event->scale_sequence == records - 2);
            assert(event->received_us == 100 + records);
        }
        ++records;
        return 1;
    case COFFEE_RADIO_REARM: {
        coffee_scale_snapshot_t detached;
        coffee_scale_sample_locked(&detached);
        const coffee_scale_snapshot_t *sample = &detached;
        if (expire == 4) {
            assert(records == 1 && !sample->valid);
            return 0;
        }
        assert(!batch && !event && records == (wakes < 4 ? 9U : wakes == 4 ? 11U : wakes == 5 ? 12U : 14U));
        assert(sample->generation == connections && sample->lost_frames == 2);
        assert(sample->stale_generation_frames == 1 && sample->invalid_frames == 1);
        ++publications;
        if (wakes == 6) {
            assert(!sample->valid && scale_view().status.state == COFFEE_SCALE_FAILED);
            assert(scale_view().status.error_code == 89);
        } else if (publications == 1) {
            assert(sample->valid && sample->decoded.flow_cg_s == -11);
            assert(sample->sequence == 6 && sample->filtered_weight_cg == 75);
        } else if (wakes == 3) {
            assert(!sample->valid && sample->sequence == 0);
        } else {
            assert(sample->valid && sample->sequence == 1 && sample->decoded.weight_cg == 0);
        }
        assert(signals == (wakes < 5 ? wakes - 1 : 3));
        ++rearms;
        assert(requests == rearms * COFFEE_RADIO_REQUESTS);
        assert(callbacks == rearms * COFFEE_RADIO_CALLBACKS);
        assert(publications == rearms);
        return 0;
    }
    default: assert(false); return -1;
    }
}

int main(void) {
    coffee_radio_driver_t driver = { .startup = startup, .service = service };
    for (expire = 1; expire <= 5; ++expire) {
        parked = started = fences = 0;
        // Restart the host replay after testing the terminal overrun.
        // Begin the healthy run at the already-due deadline.
        wakes = expire == 5 ? 1 : 0;
        records = 0;
        static coffee_scale_att_trace_record_t packets[2];
        coffee_scale_att_trace_init();
        assert(coffee_scale_att_trace_set_storage(packets, 2));
        assert(coffee_scale_att_trace_start(99001, 3));
        coffee_scale_lifecycle_reset_host();
        assert(coffee_scale_lifecycle_request_start_locked(100));
        coffee_scale_task(&driver);
        if (expire <= 3) {
            assert(scale_view().status.state == COFFEE_SCALE_FAILED && scale_view().status.error_code == 81);
            assert(parked == 1 && started == (expire == 3) && !wakes);
        }
    }
    assert(!parked && rearms == 5 && connections == 2);
    return 0;
}
