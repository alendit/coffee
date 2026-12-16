/* Run the actual manager and handoff ring. The driver models radio activity,
 * including producers that replenish queues as quickly as they drain. */
#include "scale_manager.h"
#include "bookoo_scale_lifecycle.h"
#include <assert.h>
#include <string.h>

static coffee_scale_lifecycle_t lifecycle;
static coffee_scale_handoff_t ring;
static unsigned expire, fences, parked, started, wakes, requests, callbacks,
    timers, writes, overruns, records, publications, rearms, connections;
static const uint8_t address[6] = { 6, 5, 4, 3, 2, 1 };

static void push(uint32_t generation, uint64_t time, int length) {
    uint8_t bytes[20] = {3, 11, 0, 0, 0, 1, '+', 0, 0, 75, '-', 0, 11, 60};
    for (unsigned i = 0; i < 19; ++i) bytes[19] ^= bytes[i];
    bool accepted = coffee_scale_handoff_push(&ring, bytes, length, time, generation, 1, address);
    assert(accepted == (time < 109));
}

static int startup(uint8_t command, coffee_radio_turn_t *turn) {
    switch (command) {
    case COFFEE_RADIO_BEGIN:
        return coffee_scale_lifecycle_begin_activation(&lifecycle);
    case COFFEE_RADIO_INIT: return 0;
    case COFFEE_RADIO_FENCE:
        if (++fences == expire) assert(coffee_scale_lifecycle_expire_startup(&lifecycle, 81));
        return 0;
    case COFFEE_RADIO_INIT_RESULT:
        return coffee_scale_lifecycle_nimble_init_result(&lifecycle, turn->result);
    case COFFEE_RADIO_HOST_ALLOWED:
        return lifecycle.state == COFFEE_SCALE_STARTING;
    case COFFEE_RADIO_HOST_START:
        ++started;
        return 0;
    case COFFEE_RADIO_HOST_RESULT:
        return coffee_scale_lifecycle_host_task_result(&lifecycle, turn->result);
    case COFFEE_RADIO_PARK: ++parked; return 0;
    default: assert(false); return -1;
    }
}

static int service(uint8_t command, coffee_radio_turn_t *turn,
                   coffee_scale_raw_frame_t *batch,
                   const coffee_shot_scale_event_t *event,
                   const coffee_scale_snapshot_t *sample) {
    switch (command) {
    case COFFEE_RADIO_DEADLINES:
        turn->now_us = 100000;
        memset(turn->deadlines, 0xff, sizeof(turn->deadlines));
        if (wakes == 0) {
            turn->deadlines[0] = 300000;
            turn->deadlines[3] = 102001; /* idle diagnostic trace */
            turn->deadlines[4] = 105000;
        } else if (wakes == 1) turn->deadlines[1] = 99999;
        else if (wakes == 2) turn->deadlines[2] = 100001;
        return 0;
    case COFFEE_RADIO_WAIT: {
        static const uint32_t waits[] = {3, 0, 1, UINT32_MAX};
        assert(wakes < 4 && turn->wait_ms == waits[wakes]);
        ++wakes;
        return wakes == 1 ? 1 : (wakes == 4 ? -1 : 0);
    }
    case COFFEE_RADIO_OVERRUN:
        ++overruns;
        return 0;
    case COFFEE_RADIO_TIMER_EVENTS: ++timers; return 0;
    case COFFEE_RADIO_TIMER_WRITE: ++writes; return 0;
    case COFFEE_RADIO_REQUEST:
        assert(timers == 1 + 3 * rearms);
        if (!requests++) turn->dial = true;
        return 1;
    case COFFEE_RADIO_CALLBACK:
        assert(timers == 2 + 3 * rearms);
        if (callbacks++ == COFFEE_RADIO_CALLBACKS) {
            assert(turn->sequence == 6);
            turn->dial = true;
        }
        return 1;
    case COFFEE_RADIO_CONNECT:
        ++connections;
        assert(turn->generation == connections);
        return 0;
    case COFFEE_RADIO_CLOCK: return 0;
    case COFFEE_RADIO_TIMEOUTS:
        assert(timers == 3 + 3 * rearms);
        return 0;
    case COFFEE_RADIO_DETACH:
        assert(batch && wakes >= 2 && overruns == 1);
        if (wakes == 2) {
            push(0, 101, 20); /* stale generation */
            push(1, 102, 3);  /* malformed */
            for (int i = 103; i <= 110; i++) push(1, i, 20);
            turn->dropped = 3;
            turn->callback_first = 70;
            turn->callback_last = 72;
        }
        turn->address_type = 1;
        memcpy(turn->address, address, 6);
        return (int)coffee_scale_handoff_take(&ring, batch,
            COFFEE_SCALE_HANDOFF_CAPACITY, &turn->lost,
            &turn->handoff_first, &turn->handoff_last);
    case COFFEE_RADIO_RECORD:
        assert(event && !batch && !sample && event->address_type == 1);
        assert(!memcmp(event->address, address, 6));
        assert(wakes == 2); /* No duplicate losses on the empty second turn. */
        if (records == 0) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS);
            assert(event->loss_first_us == 109 && event->loss_last_us == 110);
            assert(event->count == 2 && event->generation == 1);
            assert(event->quality_flags == COFFEE_SHOT_SCALE_QUALITY_HANDOFF_LOSS);
        } else if (records == 1) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_CALLBACK_LOSS);
            assert(event->loss_first_us == 70 && event->loss_last_us == 72);
            assert(event->count == 3 && event->quality_flags == COFFEE_SHOT_SCALE_QUALITY_CALLBACK_LOSS);
        } else if (records == 2) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_STALE_GENERATION);
        } else if (records == 3) {
            assert(event->reason == COFFEE_SHOT_SCALE_REASON_MALFORMED);
        } else {
            assert(event->kind == COFFEE_SHOT_SCALE_SAMPLE && event->weight_cg == 75);
            assert(event->scale_sequence == records - 3);
            assert(event->received_us == 99 + records);
        }
        ++records;
        return 1;
    case COFFEE_RADIO_PUBLISH:
        assert(sample && !batch && !event && records == 10);
        assert(sample->generation == connections && sample->lost_frames == 2);
        assert(sample->stale_generation_frames == 1 && sample->invalid_frames == 1);
        if (!publications++) {
            assert(sample->valid && sample->decoded.flow_cg_s == -11);
            assert(sample->sequence == 6 && sample->filtered_weight_cg == 75);
        } else assert(!sample->valid && sample->sequence == 0);
        return 0;
    case COFFEE_RADIO_REARM:
        ++rearms;
        assert(requests == rearms * COFFEE_RADIO_REQUESTS);
        assert(callbacks == rearms * COFFEE_RADIO_CALLBACKS);
        assert(publications == rearms && writes == rearms * 2);
        return 0;
    default: assert(false); return -1;
    }
}

int main(void) {
    coffee_radio_driver_t driver = { .startup = startup, .service = service };
    for (expire = 1; expire <= 4; ++expire) {
        parked = started = fences = 0;
        coffee_scale_lifecycle_init(&lifecycle);
        assert(coffee_scale_lifecycle_request_start(&lifecycle));
        coffee_scale_task(&driver);
        if (expire <= 3) {
            assert(lifecycle.state == COFFEE_SCALE_FAILED && lifecycle.error_code == 81);
            assert(parked == 1 && started == (expire == 3) && !wakes);
        }
    }
    assert(!parked && rearms == 2 && connections == 2);
    return 0;
}
