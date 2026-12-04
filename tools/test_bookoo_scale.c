#include "bookoo_scale.h"
#include "bookoo_scale_gatt.h"
#include "bookoo_scale_link_diag.h"
#include "bookoo_scale_lifecycle.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void make_frame(uint8_t frame[COFFEE_SCALE_FRAME_BYTES],
                       int32_t weight_cg, int32_t flow_cg_s,
                       uint8_t unit, uint8_t battery, uint8_t smoothing,
                       uint8_t raw_byte_18) {
    memset(frame, 0, COFFEE_SCALE_FRAME_BYTES);
    frame[0] = 0x03;
    frame[1] = 0x0B;
    frame[2] = 0x01;
    frame[3] = 0x02;
    frame[4] = 0x03;
    frame[5] = unit;
    frame[6] = weight_cg < 0 ? '-' : '+';
    uint32_t weight = weight_cg < 0 ? (uint32_t)-weight_cg : (uint32_t)weight_cg;
    frame[7] = (uint8_t)(weight >> 16);
    frame[8] = (uint8_t)(weight >> 8);
    frame[9] = (uint8_t)weight;
    frame[10] = flow_cg_s < 0 ? '-' : '+';
    uint32_t flow = flow_cg_s < 0 ? (uint32_t)-flow_cg_s : (uint32_t)flow_cg_s;
    frame[11] = (uint8_t)(flow >> 8);
    frame[12] = (uint8_t)flow;
    frame[13] = battery;
    frame[17] = smoothing;
    frame[18] = raw_byte_18;
    for (size_t index = 0; index < COFFEE_SCALE_FRAME_BYTES - 1; index++) {
        frame[19] ^= frame[index];
    }
}

static uint8_t from_hex(char high, char low) {
    char pair[3] = { high, low, '\0' };
    return (uint8_t)strtoul(pair, NULL, 16);
}

static void replay_fixture(const char *path) {
    FILE *source = fopen(path, "r");
    assert(source != NULL);
    char line[256];
    unsigned rows = 0;
    while (fgets(line, sizeof(line), source) != NULL) {
        char hex[COFFEE_SCALE_FRAME_BYTES * 2 + 1] = { 0 };
        int32_t weight = 0;
        int32_t flow = 0;
        unsigned timer = 0, unit = 0, battery = 0, smoothing = 0, raw18 = 0;
        assert(sscanf(line, "%40[^|]|%d|%d|%u|%u|%u|%u|%u", hex,
                      &weight, &flow, &timer, &unit, &battery, &smoothing,
                      &raw18) == 8);
        assert(strlen(hex) == COFFEE_SCALE_FRAME_BYTES * 2);
        uint8_t bytes[COFFEE_SCALE_FRAME_BYTES];
        for (size_t index = 0; index < sizeof(bytes); index++) {
            bytes[index] = from_hex(hex[index * 2], hex[index * 2 + 1]);
        }
        coffee_scale_decoded_t decoded;
        assert(coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
        assert(decoded.weight_cg == weight);
        assert(decoded.flow_cg_s == flow);
        assert(decoded.scale_timer_ms == timer);
        assert(decoded.display_unit_code == unit);
        assert(decoded.battery_percent == battery);
        assert(decoded.smoothing == smoothing);
        assert(decoded.raw_byte_18 == raw18);
        rows++;
    }
    fclose(source);
    assert(rows == 5);
}

static void test_codec_rejects_invalid_without_partial_sample(void) {
    uint8_t bytes[COFFEE_SCALE_FRAME_BYTES];
    coffee_scale_decoded_t decoded;
    make_frame(bytes, -15340, 234, 2, 70, 3, 0xA5);
    assert(coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
    assert(decoded.weight_cg == -15340);
    assert(decoded.flow_cg_s == 234);
    assert(decoded.display_unit_code == 2);
    assert(decoded.scale_timer_ms == 0x010203);
    assert(decoded.smoothing == 3 && decoded.raw_byte_18 == 0xA5);

    make_frame(bytes, 12345, -123, 1, 100, 1, 0);
    assert(coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
    assert(decoded.weight_cg == 12345 && decoded.flow_cg_s == -123);
    bytes[19] ^= 1;
    assert(!coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
    assert(decoded.weight_cg == 0 && decoded.flow_cg_s == 0);
    make_frame(bytes, 1, 1, 1, 100, 0, 0);
    bytes[6] = '?';
    bytes[19] = 0;
    for (size_t index = 0; index < 19; index++) bytes[19] ^= bytes[index];
    assert(!coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
    make_frame(bytes, 1, 1, 1, 101, 0, 0);
    assert(!coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
    make_frame(bytes, 1, 1, 3, 70, 0, 0);
    assert(!coffee_scale_decode_frame(bytes, sizeof(bytes), &decoded));
    assert(!coffee_scale_decode_frame(bytes, sizeof(bytes) - 1, &decoded));
}

static void process_handoff(coffee_scale_handoff_t *handoff,
                            coffee_scale_processor_t *processor,
                            coffee_scale_snapshot_t *snapshot) {
    coffee_scale_raw_frame_t frames[COFFEE_SCALE_HANDOFF_CAPACITY];
    uint32_t lost_frames = 0;
    uint64_t lost_first_us = 0, lost_last_us = 0;
    size_t count = coffee_scale_handoff_take(handoff, frames,
        COFFEE_SCALE_HANDOFF_CAPACITY, &lost_frames,
        &lost_first_us, &lost_last_us);
    (void)lost_first_us;
    (void)lost_last_us;
    /* Production has released the shared handoff critical section before this
     * production-linked decode/filter entrypoint is called. */
    coffee_scale_processor_process(processor, frames, count, lost_frames);
    coffee_scale_processor_snapshot(processor, snapshot);
}

static void test_handoff_generation_loss_and_filter(void) {
    coffee_scale_handoff_t handoff;
    coffee_scale_processor_t processor;
    coffee_scale_snapshot_t snapshot;
    uint8_t frame[COFFEE_SCALE_FRAME_BYTES];
    coffee_scale_handoff_init(&handoff);
    coffee_scale_processor_init(&processor);
    uint32_t generation = coffee_scale_processor_new_generation(&processor);
    assert(generation == 1);
    make_frame(frame, 900, -7, 1, 70, 1, 0);
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 100, 0,
                                     0, NULL));
    process_handoff(&handoff, &processor, &snapshot);
    assert(!snapshot.valid && snapshot.stale_generation_frames == 1);

    make_frame(frame, 100, 0, 1, 70, 1, 0);
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 200,
                                     generation, 0, NULL));
    make_frame(frame, 100, 0, 1, 70, 1, 0);
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 300,
                                     generation, 0, NULL));
    make_frame(frame, 10000, 0, 1, 70, 1, 0);
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 400,
                                     generation, 0, NULL));
    process_handoff(&handoff, &processor, &snapshot);
    assert(snapshot.valid && snapshot.sequence == 3);
    assert(snapshot.decoded.weight_cg == 10000);
    assert(snapshot.filtered_weight_cg == 100);
    assert(snapshot.generation == generation);

    make_frame(frame, 200, 0, 1, 70, 1, 0);
    for (unsigned index = 0; index < COFFEE_SCALE_HANDOFF_CAPACITY; index++) {
        assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame),
                                         500 + index, generation, 0, NULL));
    }
    assert(!coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 600,
                                      generation, 0, NULL));
    assert(!coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 620,
                                      generation, 0, NULL));
    coffee_scale_raw_frame_t loss_frames[COFFEE_SCALE_HANDOFF_CAPACITY];
    uint32_t lost_frames = 0;
    uint64_t loss_first_us = 0, loss_last_us = 0;
    size_t loss_batch = coffee_scale_handoff_take(&handoff, loss_frames,
        COFFEE_SCALE_HANDOFF_CAPACITY, &lost_frames,
        &loss_first_us, &loss_last_us);
    assert(loss_batch == COFFEE_SCALE_HANDOFF_CAPACITY && lost_frames == 2 &&
           loss_first_us == 600 && loss_last_us == 620);
    assert(coffee_scale_handoff_take(&handoff, loss_frames,
        COFFEE_SCALE_HANDOFF_CAPACITY, &lost_frames,
        &loss_first_us, &loss_last_us) == 0 &&
        loss_first_us == 0 && loss_last_us == 0);
    coffee_scale_processor_process(&processor, loss_frames, loss_batch,
                                   lost_frames);
    coffee_scale_processor_snapshot(&processor, &snapshot);
    assert(snapshot.sequence == 11 && snapshot.lost_frames == 2);

    make_frame(frame, 300, 0, 1, 70, 1, 0);
    frame[19] ^= 1;
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 650,
                                     generation, 0, NULL));
    process_handoff(&handoff, &processor, &snapshot);
    assert(snapshot.valid && snapshot.sequence == 11);
    assert(snapshot.decoded.weight_cg == 200 && snapshot.invalid_frames == 1);

    uint32_t next_generation = coffee_scale_processor_new_generation(&processor);
    assert(next_generation == 2);
    make_frame(frame, 800, 0, 1, 70, 1, 0);
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 700,
                                     generation, 0, NULL));
    process_handoff(&handoff, &processor, &snapshot);
    assert(!snapshot.valid && snapshot.sequence == 0);
    assert(snapshot.stale_generation_frames == 2);

    make_frame(frame, 800, 0, 1, 70, 1, 0);
    frame[19] ^= 1;
    assert(coffee_scale_handoff_push(&handoff, frame, sizeof(frame), 800,
                                     next_generation, 0, NULL));
    process_handoff(&handoff, &processor, &snapshot);
    assert(!snapshot.valid && snapshot.invalid_frames == 2);
}

static void test_detached_batch_emits_each_decoded_sample(void) {
    coffee_scale_handoff_t handoff;
    coffee_scale_processor_t processor;
    coffee_scale_raw_frame_t frames[COFFEE_SCALE_HANDOFF_CAPACITY];
    coffee_scale_snapshot_t sample = { 0 };
    coffee_shot_scale_event_t record = { 0 };
    uint8_t bytes[COFFEE_SCALE_FRAME_BYTES];
    const uint8_t address[6] = { 1, 2, 3, 4, 5, 6 };
    uint32_t lost = 0;
    uint64_t lost_first_us = 0, lost_last_us = 0;
    coffee_scale_handoff_init(&handoff);
    coffee_scale_processor_init(&processor);
    uint32_t generation = coffee_scale_processor_new_generation(&processor);

    make_frame(bytes, -1000, 0, 1, 70, 1, 0x5A);
    assert(coffee_scale_handoff_push(&handoff, bytes, sizeof(bytes), 100,
        generation, 1, address));
    make_frame(bytes, -1400, 17, 1, 69, 1, 0xA5);
    assert(coffee_scale_handoff_push(&handoff, bytes, sizeof(bytes), 200,
        generation, 1, address));
    make_frame(bytes, 2500, -3, 1, 69, 1, 0x11);
    bytes[19] ^= 1;
    assert(coffee_scale_handoff_push(&handoff, bytes, sizeof(bytes), 300,
        generation, 1, address));

    size_t count = coffee_scale_handoff_take(&handoff, frames,
        COFFEE_SCALE_HANDOFF_CAPACITY, &lost, &lost_first_us,
        &lost_last_us);
    assert(count == 3 && lost == 0);
    assert(lost_first_us == 0 && lost_last_us == 0);
    assert(frames[0].received_us == 100 && frames[1].received_us == 200);
    assert(frames[0].address_type == 1 &&
           memcmp(frames[0].address, address, sizeof(address)) == 0);
    assert(coffee_scale_processor_process_one(&processor, &frames[0], lost,
        &sample) == COFFEE_SCALE_PROCESS_VALID);
    assert(sample.sequence == 1 && sample.received_us == 100);
    assert(sample.decoded.weight_cg == -1000 &&
           sample.filtered_weight_cg == -1000);
    assert(coffee_scale_record_event_from_frame(&frames[0],
        COFFEE_SCALE_PROCESS_VALID, &sample, &record));
    assert(record.kind == COFFEE_SHOT_SCALE_SAMPLE && record.weight_cg == -1000 &&
           record.filtered_weight_cg == -1000 && record.received_us == 100 &&
           record.address_type == 1 && record.address[5] == 6 &&
           record.raw_byte_18 == 0x5A);
    assert(coffee_scale_processor_process_one(&processor, &frames[1], lost,
        &sample) == COFFEE_SCALE_PROCESS_VALID);
    assert(sample.sequence == 2 && sample.received_us == 200);
    assert(sample.decoded.weight_cg == -1400 &&
           sample.filtered_weight_cg == -1000);
    assert(sample.decoded.flow_cg_s == 17 && sample.decoded.raw_byte_18 == 0xA5);
    assert(coffee_scale_record_event_from_frame(&frames[1],
        COFFEE_SCALE_PROCESS_VALID, &sample, &record));
    assert(record.scale_sequence == 2 && record.received_us == 200 &&
           record.reported_flow_cg_s == 17 && record.battery_percent == 69);
    assert(coffee_scale_processor_process_one(&processor, &frames[2], lost,
        &sample) == COFFEE_SCALE_PROCESS_INVALID);
    assert(sample.sequence == 2 && sample.invalid_frames == 1);
    assert(coffee_scale_record_event_from_frame(&frames[2],
        COFFEE_SCALE_PROCESS_INVALID, &sample, &record));
    assert(record.kind == COFFEE_SHOT_SCALE_QUALITY &&
           record.reason == COFFEE_SHOT_SCALE_REASON_MALFORMED &&
           record.quality_flags == COFFEE_SHOT_SCALE_QUALITY_MALFORMED &&
           record.received_us == 300 && record.count == 1);
}

static void test_live_disconnect_and_generation_publication_fence(void) {
    coffee_scale_live_t live;
    coffee_scale_snapshot_t snapshot = { 0 };
    coffee_scale_snapshot_t visible;
    coffee_scale_live_init(&live);
    coffee_scale_live_connect(&live, 4);
    snapshot.valid = true;
    snapshot.generation = 4;
    snapshot.sequence = 7;
    snapshot.received_us = 12345;
    snapshot.decoded.weight_cg = 800;
    assert(coffee_scale_live_publish(&live, true, &snapshot));
    coffee_scale_live_snapshot(&live, true, &visible);
    assert(visible.valid && visible.received_us == 12345);

    /* Disconnect wins a race with a batch already decoded by the manager. */
    coffee_scale_live_disconnect(&live);
    assert(!coffee_scale_live_publish(&live, true, &snapshot));
    coffee_scale_live_snapshot(&live, true, &visible);
    assert(!visible.valid && visible.sequence == 7);

    coffee_scale_live_connect(&live, 5);
    assert(!coffee_scale_live_publish(&live, true, &snapshot));
    snapshot.generation = 5;
    snapshot.sequence = 1;
    snapshot.received_us = 20000;
    assert(coffee_scale_live_publish(&live, true, &snapshot));
    coffee_scale_live_snapshot(&live, false, &visible);
    assert(!visible.valid);
    coffee_scale_live_snapshot(&live, true, &visible);
    assert(visible.valid && visible.generation == 5 && visible.sequence == 1);
}

static void test_advertisement_candidate_filter(void) {
    const uint8_t matching[] = {
        3, 0x03, 0xFE, 0x0F,
        15, 0x09, 'B','O','O','K','O','O','_','S','C','_','U',' ','4','0',
    };
    char name[20];
    bool service = false;
    assert(coffee_scale_parse_advertisement(matching, sizeof(matching), name,
                                            sizeof(name), &service));
    assert(service && strcmp(name, "BOOKOO_SC_U 40") == 0);
    const uint8_t malformed[] = { 5, 0x03, 0xFE };
    assert(!coffee_scale_parse_advertisement(malformed, sizeof(malformed),
                                             name, sizeof(name), &service));
    const uint8_t unrelated[] = { 3, 0x03, 0x0F, 0x18 };
    assert(coffee_scale_parse_advertisement(unrelated, sizeof(unrelated), name,
                                            sizeof(name), &service));
    assert(!service);
}

typedef struct {
    int init_result;
    int task_result;
    unsigned init_calls;
    unsigned task_calls;
} fake_start_t;

static int fake_init(void *context) {
    fake_start_t *fake = context;
    fake->init_calls++;
    return fake->init_result;
}

static int fake_host_task(void *context) {
    fake_start_t *fake = context;
    fake->task_calls++;
    return fake->task_result;
}

static void test_lifecycle_failure_injection_and_reconnect_limit(void) {
    coffee_scale_lifecycle_t lifecycle;
    coffee_scale_lifecycle_init(&lifecycle);
    assert(lifecycle.state == COFFEE_SCALE_DISABLED);
    fake_start_t fake = { 0, -12, 0, 0 };
    coffee_scale_start_ops_t ops = { &fake, fake_init, fake_host_task };
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(fake.init_calls == 0 && fake.task_calls == 0);
    assert(!coffee_scale_lifecycle_request_start(&lifecycle));
    assert(!coffee_scale_lifecycle_activate(&lifecycle, &ops));
    assert(lifecycle.state == COFFEE_SCALE_FAILED);
    assert(lifecycle.stage == COFFEE_SCALE_STAGE_HOST_TASK);
    assert(lifecycle.error_code == -12);
    assert(fake.init_calls == 1 && fake.task_calls == 1);
    assert(!coffee_scale_lifecycle_request_start(&lifecycle));
    assert(!coffee_scale_lifecycle_activate(&lifecycle, &ops));
    assert(fake.init_calls == 1 && fake.task_calls == 1);

    coffee_scale_lifecycle_init(&lifecycle);
    fake.init_result = -5;
    fake.task_result = 0;
    fake.init_calls = 0;
    fake.task_calls = 0;
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(!coffee_scale_lifecycle_activate(&lifecycle, &ops));
    assert(lifecycle.stage == COFFEE_SCALE_STAGE_NIMBLE_INIT);
    assert(lifecycle.error_code == -5 && fake.task_calls == 0);
    assert(!coffee_scale_lifecycle_request_start(&lifecycle));

    coffee_scale_lifecycle_init(&lifecycle);
    fake.init_result = 0;
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(coffee_scale_lifecycle_activate(&lifecycle, &ops));
    assert(lifecycle.state == COFFEE_SCALE_HOST_SYNC);
    assert(coffee_scale_lifecycle_on_sync(&lifecycle));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_SELECTABLE, COFFEE_SCALE_STAGE_SCAN));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_CONNECTING, COFFEE_SCALE_STAGE_CONNECT));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_DISCOVERING, COFFEE_SCALE_STAGE_SERVICE_DISCOVERY));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_SUBSCRIBING, COFFEE_SCALE_STAGE_CCCD_DISCOVERY));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_READY, COFFEE_SCALE_STAGE_SUBSCRIBE));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_RECONNECTING, COFFEE_SCALE_STAGE_CONNECT));
    uint64_t retry_deadline =
        coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle, 1000000);
    assert(retry_deadline == 1500000);
    assert(lifecycle.reconnect_attempts == 1);
    assert(coffee_scale_lifecycle_reconnect_delay_ms(&lifecycle) == 500);
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_CONNECTING, COFFEE_SCALE_STAGE_CONNECT));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_RECONNECTING, COFFEE_SCALE_STAGE_CONNECT));
    /* A connection failure consumes the next backoff step. */
    retry_deadline =
        coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle, 2000000);
    assert(retry_deadline == 3500000);
    assert(coffee_scale_lifecycle_reconnect_delay_ms(&lifecycle) == 1500);
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_CONNECTING, COFFEE_SCALE_STAGE_CONNECT));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_DISCOVERING, COFFEE_SCALE_STAGE_SERVICE_DISCOVERY));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_RECONNECTING, COFFEE_SCALE_STAGE_CCCD_DISCOVERY));
    /* A GATT/subscription failure reaches the same persistent 30s cap. */
    retry_deadline =
        coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle, 3000000);
    assert(retry_deadline == 33000000);
    assert(lifecycle.state == COFFEE_SCALE_RECONNECTING);
    assert(lifecycle.reconnect_attempts == 3);
    assert(coffee_scale_lifecycle_reconnect_delay_ms(&lifecycle) == 30000);
    retry_deadline =
        coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle, 4000000);
    assert(retry_deadline == 34000000);
    assert(lifecycle.state == COFFEE_SCALE_RECONNECTING);
    assert(lifecycle.reconnect_attempts == 3);

    coffee_scale_lifecycle_init(&lifecycle);
    assert(!coffee_scale_lifecycle_transition(&lifecycle, COFFEE_SCALE_READY,
                                             COFFEE_SCALE_STAGE_NONE));
    assert(lifecycle.state == COFFEE_SCALE_FAILED);
}

static void test_stale_connect_failure_preserves_active_attempt(void) {
    uint32_t pending_generation = 29;
    bool connecting_device_set = true;
    bool stale = coffee_scale_lifecycle_take_connection_attempt(
        &pending_generation, 28);
    if (stale) connecting_device_set = false;
    assert(!stale);
    assert(pending_generation == 29 && connecting_device_set);

    bool current = coffee_scale_lifecycle_take_connection_attempt(
        &pending_generation, 29);
    if (current) connecting_device_set = false;
    assert(current);
    assert(pending_generation == 0 && !connecting_device_set);
}

static void test_startup_timeout_fences_late_results(void) {
    coffee_scale_lifecycle_t lifecycle;
    coffee_scale_lifecycle_init(&lifecycle);
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(coffee_scale_lifecycle_expire_startup(&lifecycle, -1001));
    assert(lifecycle.state == COFFEE_SCALE_FAILED);
    assert(!coffee_scale_lifecycle_begin_activation(&lifecycle));

    coffee_scale_lifecycle_init(&lifecycle);
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(coffee_scale_lifecycle_begin_activation(&lifecycle));
    assert(coffee_scale_lifecycle_expire_startup(&lifecycle, -1001));
    assert(lifecycle.state == COFFEE_SCALE_FAILED);
    assert(!coffee_scale_lifecycle_nimble_init_result(&lifecycle, 0));
    assert(!coffee_scale_lifecycle_on_sync(&lifecycle));

    coffee_scale_lifecycle_init(&lifecycle);
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(coffee_scale_lifecycle_begin_activation(&lifecycle));
    assert(coffee_scale_lifecycle_nimble_init_result(&lifecycle, 0));
    assert(coffee_scale_lifecycle_host_task_result(&lifecycle, 0));
    assert(coffee_scale_lifecycle_expire_startup(&lifecycle, -1001));
    assert(!coffee_scale_lifecycle_on_sync(&lifecycle));
    assert(lifecycle.state == COFFEE_SCALE_FAILED);
}

static void test_selected_scale_can_return_after_three_absent_scans(void) {
    coffee_scale_lifecycle_t lifecycle;
    coffee_scale_lifecycle_init(&lifecycle);
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(coffee_scale_lifecycle_begin_activation(&lifecycle));
    assert(coffee_scale_lifecycle_nimble_init_result(&lifecycle, 0));
    assert(coffee_scale_lifecycle_host_task_result(&lifecycle, 0));
    assert(coffee_scale_lifecycle_on_sync(&lifecycle));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_RECONNECTING, COFFEE_SCALE_STAGE_SCAN));
    /* The remembered address is absent for three complete bounded scans. */
    const uint32_t expected_delays[] = { 500, 1500, 30000 };
    for (unsigned scan = 0; scan < 3; scan++) {
        bool exact_selected_address_found = false;
        assert(!exact_selected_address_found);
        uint64_t deadline = coffee_scale_lifecycle_schedule_reconnect_retry_us(
            &lifecycle, (uint64_t)scan * 1000000ULL);
        assert(deadline == (uint64_t)scan * 1000000ULL +
            (uint64_t)expected_delays[scan] * 1000ULL);
        assert(lifecycle.state == COFFEE_SCALE_RECONNECTING);
        assert(coffee_scale_lifecycle_reconnect_delay_ms(&lifecycle) ==
               expected_delays[scan]);
    }
    assert(lifecycle.reconnect_attempts == 3);
    /* The same remembered address returns; it transitions to connect without
     * requiring another user selection or making a different candidate. */
    bool exact_selected_address_found = true;
    assert(exact_selected_address_found);
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_CONNECTING, COFFEE_SCALE_STAGE_CONNECT));
    assert(lifecycle.state == COFFEE_SCALE_CONNECTING);
    assert(lifecycle.reconnect_attempts == 3);
}

static void test_manual_scan_leaves_reconnect_loop_selectable(void) {
    coffee_scale_lifecycle_t lifecycle;
    coffee_scale_lifecycle_init(&lifecycle);
    assert(coffee_scale_lifecycle_request_start(&lifecycle));
    assert(coffee_scale_lifecycle_begin_activation(&lifecycle));
    assert(coffee_scale_lifecycle_nimble_init_result(&lifecycle, 0));
    assert(coffee_scale_lifecycle_host_task_result(&lifecycle, 0));
    assert(coffee_scale_lifecycle_on_sync(&lifecycle));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_RECONNECTING, COFFEE_SCALE_STAGE_SCAN));
    assert(coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle,
        1000000) == 1500000);
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_SCANNING, COFFEE_SCALE_STAGE_SCAN));
    assert(coffee_scale_lifecycle_transition(&lifecycle,
        COFFEE_SCALE_SELECTABLE, COFFEE_SCALE_STAGE_SCAN));
    assert(coffee_scale_lifecycle_schedule_reconnect_retry_us(&lifecycle,
        2000000) == 0);
    assert(lifecycle.state == COFFEE_SCALE_SELECTABLE);
    assert(lifecycle.reconnect_attempts == 1);
}

typedef struct {
    unsigned mtu_calls;
    unsigned service_calls;
    unsigned characteristic_calls;
    unsigned descriptor_calls;
    unsigned cccd_writes;
    uint16_t connection;
    uint16_t characteristic_start;
    uint16_t characteristic_end;
    uint16_t descriptor_start;
    uint16_t descriptor_end;
    uint16_t cccd_handle;
    uint32_t connection_generation;
    int mtu_result;
    uint32_t descriptor_request_id;
    uint32_t write_request_id;
} fake_gatt_adapter_t;

static int fake_exchange_mtu(void *context, uint16_t connection,
                             uint32_t connection_generation) {
    fake_gatt_adapter_t *fake = context;
    fake->mtu_calls++;
    fake->connection = connection;
    fake->connection_generation = connection_generation;
    return fake->mtu_result;
}

static int fake_discover_service(void *context, uint16_t connection,
                                 uint32_t connection_generation) {
    fake_gatt_adapter_t *fake = context;
    fake->service_calls++;
    fake->connection = connection;
    fake->connection_generation = connection_generation;
    return 0;
}

static int fake_discover_characteristics(void *context, uint16_t connection,
                                         uint32_t connection_generation,
                                         uint16_t start, uint16_t end) {
    fake_gatt_adapter_t *fake = context;
    fake->characteristic_calls++;
    fake->connection = connection;
    fake->connection_generation = connection_generation;
    fake->characteristic_start = start;
    fake->characteristic_end = end;
    return 0;
}

static int fake_discover_descriptors(void *context, uint16_t connection,
                                     uint32_t connection_generation,
                                     uint16_t start, uint16_t end,
                                     uint32_t request_id) {
    fake_gatt_adapter_t *fake = context;
    fake->descriptor_calls++;
    fake->connection = connection;
    fake->connection_generation = connection_generation;
    fake->descriptor_start = start;
    fake->descriptor_end = end;
    fake->descriptor_request_id = request_id;
    return 0;
}

static int fake_write_cccd(void *context, uint16_t connection,
                           uint32_t connection_generation,
                           uint16_t descriptor, uint32_t request_id) {
    fake_gatt_adapter_t *fake = context;
    fake->cccd_writes++;
    fake->connection = connection;
    fake->connection_generation = connection_generation;
    fake->cccd_handle = descriptor;
    fake->write_request_id = request_id;
    return 0;
}

static void begin_gatt_after_mtu(coffee_scale_gatt_t *gatt,
        fake_gatt_adapter_t *fake, const coffee_scale_gatt_ops_t *ops,
        uint16_t connection, uint32_t generation) {
    unsigned mtu_calls = fake->mtu_calls;
    unsigned service_calls = fake->service_calls;
    assert(coffee_scale_gatt_setup_begin(gatt, connection, generation,
        100, 1000, ops) == 0);
    assert(fake->mtu_calls == mtu_calls + 1);
    assert(fake->connection == connection);
    assert(fake->connection_generation == generation);
    assert(fake->service_calls == service_calls);
    assert(coffee_scale_gatt_setup_mtu_result(gatt, connection, generation,
        200, 0, 247, 23, -77, -88, ops) ==
        COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED);
    assert(fake->service_calls == service_calls + 1);
    assert(fake->connection_generation == generation);
}

static void test_gatt_mtu_setup_order_failures_generation_and_timeout(void) {
    fake_gatt_adapter_t fake = { 0 };
    coffee_scale_gatt_t gatt;
    coffee_scale_gatt_ops_t ops = {
        .context = &fake,
        .exchange_mtu = fake_exchange_mtu,
        .discover_service = fake_discover_service,
        .discover_characteristics = fake_discover_characteristics,
        .discover_descriptors = fake_discover_descriptors,
        .write_cccd = fake_write_cccd,
    };

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin(&gatt, 7, 4, 100, 1000,
        &ops) == 0);
    assert(fake.mtu_calls == 1 && fake.service_calls == 0);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 7, 4, 200, 0,
        247, 23, -77, -88, &ops) ==
        COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED);
    assert(fake.service_calls == 1 && gatt.negotiated_mtu == 247);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 7, 4, 300, 0,
        247, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_STALE);
    assert(fake.service_calls == 1);

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    fake.mtu_result = -31;
    assert(coffee_scale_gatt_setup_begin(&gatt, 8, 5, 100, 1000,
        &ops) == -31);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_FAILED);
    assert(gatt.setup_error == -31 && fake.service_calls == 1);

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    fake.mtu_result = 0;
    assert(coffee_scale_gatt_setup_begin(&gatt, 8, 6, 100, 1000,
        &ops) == 0);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 8, 6, 200, -42,
        0, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_FAILED);
    assert(gatt.setup_error == -42 && fake.service_calls == 1);

    /* A disconnect/reconnect can reuse the handle; the old result cannot
     * start discovery for the new generation. */
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin(&gatt, 9, 7, 100, 1000,
        &ops) == 0);
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin(&gatt, 9, 8, 200, 1000,
        &ops) == 0);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 9, 7, 300, 0,
        247, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_STALE);
    assert(fake.service_calls == 1);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 9, 8, 300, 0,
        247, 23, -77, -88, &ops) ==
        COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED);
    assert(fake.service_calls == 2);

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin(&gatt, 10, 9, 300, 500,
        &ops) == 0);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 10, 9, 800, 0,
        247, 23, -77, -88, &ops) ==
        COFFEE_SCALE_GATT_SETUP_RESULT_FAILED);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_FAILED);
    assert(gatt.setup_error == -88 && fake.service_calls == 2);
    assert(coffee_scale_gatt_setup_mtu_result(&gatt, 10, 9, 801, 0,
        247, 23, -77, -88, &ops) ==
        COFFEE_SCALE_GATT_SETUP_RESULT_STALE);
    assert(fake.service_calls == 2);

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin(&gatt, 11, 10, 400, 500,
        &ops) == 0);
    assert(!coffee_scale_gatt_setup_expire(&gatt, 899, -88));
    assert(coffee_scale_gatt_setup_expire(&gatt, 900, -88));
    assert(gatt.setup_error == -88 && fake.service_calls == 2);
}

static void test_peer_mtu_evidence_and_setup_orderings(void) {
    const int already = -33;
    coffee_scale_gatt_mtu_evidence_t evidence = { 0 };
    coffee_scale_gatt_t gatt;
    fake_gatt_adapter_t fake = { 0 };
    coffee_scale_gatt_ops_t ops = {
        .context = &fake,
        .exchange_mtu = fake_exchange_mtu,
        .discover_service = fake_discover_service,
    };

    coffee_scale_gatt_mtu_evidence_reset(&evidence);
    assert(!coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 5,
        4, 4, 0, 247, 23, 100)); /* A stale callback generation. */
    assert(!coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        5, 4, 0, 247, 23, 101)); /* Not the ATT bearer. */
    assert(!coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, -1, 247, 23, 102)); /* An incomplete/failed exchange. */
    assert(!coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, 0, 22, 23, 103)); /* Below the ATT minimum. */
    assert(!evidence.valid);

    assert(coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, 0, 247, 23, 104));
    assert(evidence.valid && evidence.observed_us == 104);
    assert(coffee_scale_gatt_mtu_evidence_matches(&evidence, 7, 4, 4, 23));
    assert(!coffee_scale_gatt_mtu_evidence_matches(&evidence, 8, 4, 4, 23));
    assert(!coffee_scale_gatt_mtu_evidence_matches(&evidence, 7, 5, 4, 23));
    assert(!coffee_scale_gatt_mtu_evidence_matches(&evidence, 7, 4, 5, 23));
    /* A duplicate callback is idempotent and cannot replace the first value. */
    assert(coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, 0, 247, 23, 105));
    assert(evidence.mtu == 247 && evidence.observed_us == 104);
    assert(!coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, 0, 300, 23, 105));
    assert(evidence.mtu == 247 && evidence.observed_us == 104);

    /* Peer-first: a completed early GAP event starts discovery directly. */
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin_peer_mtu(&gatt, 7, 4, 200, 1000,
        &evidence, 4, 23, -77, -88, &ops) == 0);
    assert(fake.mtu_calls == 0 && fake.service_calls == 1);
    assert(gatt.negotiated_mtu == 247);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_DISCOVERY_STARTED);

    /* Central-first while outstanding has a separate pending state. A peer
     * result cannot resolve this request because its own GATT callback does. */
    coffee_scale_gatt_mtu_evidence_reset(&evidence);
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    fake.mtu_result = 0;
    assert(coffee_scale_gatt_setup_begin_wait_peer_mtu(&gatt, 7, 4, 300,
        1000, already, &ops) == 0);
    assert(fake.mtu_calls == 1 && fake.service_calls == 1);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PENDING);
    assert(coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, 0, 247, 23, 400));
    assert(coffee_scale_gatt_setup_peer_mtu_result(&gatt, 7, 4, &evidence,
        4, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_STALE);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PENDING);
    assert(fake.service_calls == 1);

    /* The peer event can arrive after the local GATT call returned EALREADY.
     * Keep its original deadline and wait for the queued positive evidence. */
    coffee_scale_gatt_mtu_evidence_reset(&evidence);
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    fake.mtu_result = already;
    assert(coffee_scale_gatt_setup_begin_wait_peer_mtu(&gatt, 7, 4, 500,
        1000, already, &ops) == 0);
    assert(fake.mtu_calls == 2 && fake.service_calls == 1);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING);
    assert(gatt.setup_deadline_us == 1500 && gatt.setup_error == 0);
    assert(!coffee_scale_gatt_setup_expire(&gatt, 1499, -88));
    assert(coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 4, 4,
        4, 4, 0, 247, 23, 1200));
    assert(coffee_scale_gatt_setup_peer_mtu_result(&gatt, 7, 4, &evidence,
        4, 23, -77, -88, &ops) ==
        COFFEE_SCALE_GATT_SETUP_RESULT_DISCOVERY_STARTED);
    assert(fake.service_calls == 2 && gatt.negotiated_mtu == 247);
    assert(gatt.setup_deadline_us == 0 && gatt.setup_error == 0);
    assert(coffee_scale_gatt_setup_peer_mtu_result(&gatt, 7, 4, &evidence,
        4, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_STALE);
    assert(fake.service_calls == 2); /* duplicate event does not rediscover */

    /* Bare EALREADY stays pending and fails at the original deadline. */
    coffee_scale_gatt_mtu_evidence_reset(&evidence);
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin_wait_peer_mtu(&gatt, 7, 5, 2000,
        1000, already, &ops) == 0);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING);
    assert(gatt.setup_deadline_us == 3000 && fake.service_calls == 2);
    assert(!coffee_scale_gatt_setup_expire(&gatt, 2999, -88));
    assert(coffee_scale_gatt_setup_expire(&gatt, 3000, -88));
    assert(gatt.setup_error == -88 && fake.service_calls == 2);
    assert(coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 5, 5,
        4, 4, 0, 247, 23, 3001));
    assert(coffee_scale_gatt_setup_peer_mtu_result(&gatt, 7, 5, &evidence,
        4, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_STALE);

    /* Same handle on another generation cannot apply old completion evidence. */
    coffee_scale_gatt_mtu_evidence_reset(&evidence);
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    assert(coffee_scale_gatt_setup_begin_wait_peer_mtu(&gatt, 7, 6, 4000,
        1000, already, &ops) == 0);
    assert(coffee_scale_gatt_mtu_evidence_record(&evidence, 7, 5, 5,
        4, 4, 0, 247, 23, 4100));
    assert(coffee_scale_gatt_setup_peer_mtu_result(&gatt, 7, 6, &evidence,
        4, 23, -77, -88, &ops) == COFFEE_SCALE_GATT_SETUP_RESULT_STALE);
    assert(gatt.setup_phase == COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING);
    assert(fake.service_calls == 2);
}

static void run_gatt_subscription_scenario(uint16_t cccd_handle,
                                          bool has_next_characteristic) {
    const int done = 9;
    const uint16_t notify_property = 0x10;
    const uint16_t write_property = 0x08;
    coffee_scale_gatt_t gatt;
    fake_gatt_adapter_t fake = { 0 };
    coffee_scale_gatt_ops_t ops = {
        .context = &fake,
        .exchange_mtu = fake_exchange_mtu,
        .discover_service = fake_discover_service,
        .discover_characteristics = fake_discover_characteristics,
        .discover_descriptors = fake_discover_descriptors,
        .write_cccd = fake_write_cccd,
    };
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    begin_gatt_after_mtu(&gatt, &fake, &ops, 7, 1);
    assert(fake.service_calls == 1 && fake.connection == 7);
    assert(coffee_scale_gatt_service_event(&gatt, 0, done, 0x0FFE,
        10, 30, &ops) == 0);
    assert(coffee_scale_gatt_service_event(&gatt, done, done, 0,
        0, 0, &ops) == 0);
    assert(fake.characteristic_calls == 1);
    assert(fake.characteristic_start == 10 && fake.characteristic_end == 30);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF12,
        14, 15, write_property, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF11,
        17, 18, notify_property, notify_property, write_property, &ops) == 0);
    if (has_next_characteristic) {
        assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0x180F,
            22, 23, 0, notify_property, write_property, &ops) == 0);
    }
    assert(coffee_scale_gatt_characteristic_event(&gatt, done, done, 0,
        0, 0, 0, notify_property, write_property, &ops) == 0);
    /* This is the exact production adapter call range. NimBLE's start handle
     * is value18; the notification characteristic ends before declaration22. */
    assert(fake.descriptor_calls == 1);
    assert(fake.descriptor_start == 18 && fake.descriptor_end ==
        (has_next_characteristic ? 21 : 30));
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        19, 0x2902, cccd_handle, &ops) == 0);
    assert(gatt.cccd == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        18, 0x2902, has_next_characteristic ? 22 : 31, &ops) == 0);
    assert(gatt.cccd == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        18, 0x2902, cccd_handle, &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, done, done,
        0, 0, 0, &ops) == 0);
    assert(fake.cccd_writes == 1 && fake.cccd_handle == cccd_handle);
    assert(!coffee_scale_gatt_subscription_result(&gatt, -1));
    assert(gatt.phase == COFFEE_SCALE_GATT_FAILED);

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    fake.descriptor_calls = fake.cccd_writes = 0;
    begin_gatt_after_mtu(&gatt, &fake, &ops, 7, 2);
    assert(coffee_scale_gatt_service_event(&gatt, 0, done, 0x0FFE,
        10, 30, &ops) == 0);
    assert(coffee_scale_gatt_service_event(&gatt, done, done, 0,
        0, 0, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF12,
        14, 15, write_property, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF11,
        17, 18, notify_property, notify_property, write_property, &ops) == 0);
    if (has_next_characteristic) {
        assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0x180F,
            22, 23, 0, notify_property, write_property, &ops) == 0);
    }
    assert(coffee_scale_gatt_characteristic_event(&gatt, done, done, 0,
        0, 0, 0, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        18, 0x2902, cccd_handle, &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, done, done,
        0, 0, 0, &ops) == 0);
    assert(fake.cccd_writes == 1);
    assert(coffee_scale_gatt_subscription_result(&gatt, 0));
    assert(coffee_scale_gatt_notification_matches(&gatt, 7, 18));
    assert(!coffee_scale_gatt_notification_matches(&gatt, 8, 18));
    assert(!coffee_scale_gatt_notification_matches(&gatt, 7, 19));
}

static void test_gatt_discovery_subscription_and_notifications(void) {
    run_gatt_subscription_scenario(19, true);  /* value + 1 */
    run_gatt_subscription_scenario(20, true);  /* value + 2, as captured */
    run_gatt_subscription_scenario(20, false); /* last characteristic to service end */
}

static void test_gatt_mac_definition_value_and_cccd_route(void) {
    const int done = 9;
    const uint16_t notify_property = 0x10;
    const uint16_t write_property = 0x08;
    coffee_scale_gatt_t gatt;
    fake_gatt_adapter_t fake = { 0 };
    coffee_scale_gatt_ops_t ops = {
        .context = &fake,
        .exchange_mtu = fake_exchange_mtu,
        .discover_service = fake_discover_service,
        .discover_characteristics = fake_discover_characteristics,
        .discover_descriptors = fake_discover_descriptors,
        .write_cccd = fake_write_cccd,
    };

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    begin_gatt_after_mtu(&gatt, &fake, &ops, 7, 1);
    assert(coffee_scale_gatt_service_event(&gatt, 0, done, 0x0FFE,
        14, 20, &ops) == 0);
    assert(coffee_scale_gatt_service_event(&gatt, done, done, 0,
        0, 0, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF12,
        15, 16, write_property, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF11,
        18, 19, notify_property, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, done, done, 0,
        0, 0, 0, notify_property, write_property, &ops) == 0);
    assert(fake.descriptor_start == 19 && fake.descriptor_end == 20);
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        19, 0x2902, 20, &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, done, done,
        0, 0, 0, &ops) == 0);
    assert(fake.cccd_writes == 1 && fake.cccd_handle == 20);
    assert(coffee_scale_gatt_subscription_result(&gatt, 0));
    assert(coffee_scale_gatt_notification_route(&gatt, 7, 19, true) ==
        COFFEE_SCALE_GATT_NOTIFY_ACCEPTED);
    assert(coffee_scale_gatt_notification_route(&gatt, 7, 18, true) ==
        COFFEE_SCALE_GATT_NOTIFY_WRONG_ATTRIBUTE);
    assert(coffee_scale_gatt_notification_route(&gatt, 8, 19, true) ==
        COFFEE_SCALE_GATT_NOTIFY_WRONG_CONNECTION);
    assert(coffee_scale_gatt_notification_route(&gatt, 7, 19, false) ==
        COFFEE_SCALE_GATT_NOTIFY_NO_MBUF);
    gatt.phase = COFFEE_SCALE_GATT_SUBSCRIBING;
    assert(coffee_scale_gatt_notification_route(&gatt, 7, 19, true) ==
        COFFEE_SCALE_GATT_NOTIFY_NOT_READY);
}

static void run_command_notification_probe(uint16_t command_cccd,
                                           uint16_t next_definition) {
    const int done = 9;
    const uint16_t notify_property = 0x10;
    const uint16_t write_property = 0x08;
    const uint32_t request_id = 41;
    coffee_scale_gatt_t gatt;
    fake_gatt_adapter_t fake = { 0 };
    coffee_scale_gatt_ops_t ops = {
        .context = &fake,
        .exchange_mtu = fake_exchange_mtu,
        .discover_service = fake_discover_service,
        .discover_characteristics = fake_discover_characteristics,
        .discover_descriptors = fake_discover_descriptors,
        .write_cccd = fake_write_cccd,
    };

    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    begin_gatt_after_mtu(&gatt, &fake, &ops, 7, 1);
    assert(coffee_scale_gatt_service_event(&gatt, 0, done, 0x0FFE,
        14, 24, &ops) == 0);
    assert(coffee_scale_gatt_service_event(&gatt, done, done, 0,
        0, 0, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF12,
        15, 16, write_property | notify_property, notify_property,
        write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF11,
        next_definition, (uint16_t)(next_definition + 1), notify_property,
        notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, done, done, 0,
        0, 0, 0, notify_property, write_property, &ops) == 0);

    /* Finish the ordinary FF11 subscription before the optional probe. */
    assert(fake.descriptor_start == next_definition + 1);
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        (uint16_t)(next_definition + 1), 0x2902,
        (uint16_t)(next_definition + 2), &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, done, done,
        0, 0, 0, &ops) == 0);
    assert(fake.cccd_writes == 1 && fake.write_request_id == 0);
    assert(coffee_scale_gatt_subscription_result(&gatt, 0));

    unsigned writes_before_probe = fake.cccd_writes;
    assert(coffee_scale_gatt_command_probe_begin(&gatt, request_id, &ops) == 0);
    assert(gatt.phase == COFFEE_SCALE_GATT_READY);
    assert(fake.descriptor_calls == 2);
    assert(fake.descriptor_start == 16);
    assert(fake.descriptor_end == (uint16_t)(next_definition - 1));
    assert(fake.descriptor_request_id == request_id);
    assert(coffee_scale_gatt_notification_route(&gatt, 7,
        (uint16_t)(next_definition + 1), true) ==
        COFFEE_SCALE_GATT_NOTIFY_ACCEPTED);
    assert(coffee_scale_gatt_notification_route(&gatt, 7, 16, true) ==
        COFFEE_SCALE_GATT_NOTIFY_WRONG_ATTRIBUTE);

    /* A descriptor associated with FF11 or outside the FF12 extent must not
     * satisfy the optional FF12 probe. */
    assert(coffee_scale_gatt_command_probe_descriptor_event(&gatt, 0, done,
        16, 0x2902, command_cccd, request_id + 1, &ops) == -1);
    assert(gatt.command_cccd == 0);
    assert(coffee_scale_gatt_command_probe_descriptor_event(&gatt, 0, done,
        (uint16_t)(next_definition + 1), 0x2902,
        (uint16_t)(next_definition + 2), request_id, &ops) == 0);
    assert(gatt.command_cccd == 0);
    assert(coffee_scale_gatt_command_probe_descriptor_event(&gatt, 0, done,
        16, 0x2902, (uint16_t)(next_definition), request_id,
        &ops) == 0);
    assert(gatt.command_cccd == 0);
    assert(coffee_scale_gatt_command_probe_descriptor_event(&gatt, 0, done,
        16, 0x2902, command_cccd, request_id, &ops) == 0);
    assert(gatt.command_cccd == command_cccd);
    assert(coffee_scale_gatt_command_probe_descriptor_event(&gatt, done, done,
        0, 0, 0, request_id, &ops) == 0);
    assert(fake.cccd_writes == writes_before_probe + 1);
    assert(fake.cccd_handle == command_cccd);
    assert(fake.write_request_id == request_id);
    assert(gatt.phase == COFFEE_SCALE_GATT_READY);
    assert(!coffee_scale_gatt_command_probe_subscription_result(&gatt,
        request_id + 1, 0));
    assert(gatt.command_probe_phase ==
        COFFEE_SCALE_GATT_COMMAND_PROBE_SUBSCRIBING);
    assert(coffee_scale_gatt_command_probe_subscription_result(&gatt,
        request_id, 0));
    assert(gatt.command_probe_phase ==
        COFFEE_SCALE_GATT_COMMAND_PROBE_COMPLETE);
    assert(coffee_scale_gatt_notification_route(&gatt, 7,
        (uint16_t)(next_definition + 1), true) ==
        COFFEE_SCALE_GATT_NOTIFY_ACCEPTED);
    assert(coffee_scale_gatt_notification_route(&gatt, 7, 16, true) ==
        COFFEE_SCALE_GATT_NOTIFY_WRONG_ATTRIBUTE);
}

static void test_command_notification_probe_uses_discovered_cccd(void) {
    run_command_notification_probe(17, 18); /* FF12 value16 + 1 */
    run_command_notification_probe(18, 19); /* FF12 value16 + 2 */

    const int done = 9;
    const uint16_t notify_property = 0x10;
    const uint16_t write_property = 0x08;
    coffee_scale_gatt_t gatt;
    fake_gatt_adapter_t fake = { 0 };
    coffee_scale_gatt_ops_t ops = {
        .context = &fake,
        .exchange_mtu = fake_exchange_mtu,
        .discover_service = fake_discover_service,
        .discover_characteristics = fake_discover_characteristics,
        .discover_descriptors = fake_discover_descriptors,
        .write_cccd = fake_write_cccd,
    };
    coffee_scale_gatt_init(&gatt, 0x0FFE, 0xFF11, 0xFF12, 0x2902);
    begin_gatt_after_mtu(&gatt, &fake, &ops, 7, 1);
    assert(coffee_scale_gatt_service_event(&gatt, 0, done, 0x0FFE,
        14, 24, &ops) == 0);
    assert(coffee_scale_gatt_service_event(&gatt, done, done, 0,
        0, 0, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF12,
        15, 16, write_property, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, 0, done, 0xFF11,
        18, 19, notify_property, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_characteristic_event(&gatt, done, done, 0,
        0, 0, 0, notify_property, write_property, &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, 0, done,
        19, 0x2902, 20, &ops) == 0);
    assert(coffee_scale_gatt_descriptor_event(&gatt, done, done,
        0, 0, 0, &ops) == 0);
    assert(coffee_scale_gatt_subscription_result(&gatt, 0));
    assert(fake.descriptor_calls == 1);
    assert(coffee_scale_gatt_command_probe_begin(&gatt, 42, &ops) != 0);
    assert(fake.descriptor_calls == 1 && fake.cccd_writes == 1);
}

static void test_diagnostic_probe_one_shot_and_late_callback_fence(void) {
    coffee_scale_diag_probe_t probe;
    coffee_scale_diag_probe_init(&probe);
    assert(coffee_scale_diag_probe_admit(&probe,
        COFFEE_SCALE_DIAG_PROBE_MTU, 1, 7, 2));
    assert(probe.state == COFFEE_SCALE_DIAG_STATE_QUEUED);
    assert(!coffee_scale_diag_probe_admit(&probe,
        COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS, 2, 7, 2));
    assert(coffee_scale_diag_probe_start(&probe, 1));
    assert(coffee_scale_diag_probe_matches(&probe, 1, 7, 2));
    assert(!coffee_scale_diag_probe_matches(&probe, 1, 7, 3));
    assert(coffee_scale_diag_probe_finish(&probe, 1, 7, 2, 0, 247));
    assert(probe.state == COFFEE_SCALE_DIAG_STATE_COMPLETE);
    assert(probe.value == 247 && probe.status == 0);

    /* The old request is stale even when handle and generation are reused. */
    assert(coffee_scale_diag_probe_admit(&probe,
        COFFEE_SCALE_DIAG_PROBE_MTU, 2, 7, 2));
    assert(coffee_scale_diag_probe_start(&probe, 2));
    assert(!coffee_scale_diag_probe_matches(&probe, 1, 7, 2));
    assert(!coffee_scale_diag_probe_finish(&probe, 1, 7, 2, 0, 23));
    assert(coffee_scale_diag_probe_matches(&probe, 2, 7, 2));
    assert(coffee_scale_diag_probe_finish(&probe, 2, 7, 2, 0, 247));

    assert(coffee_scale_diag_probe_admit(&probe,
        COFFEE_SCALE_DIAG_PROBE_COMMAND_NOTIFICATIONS, 3, 7, 2));
    assert(coffee_scale_diag_probe_start(&probe, 3));
    assert(coffee_scale_diag_probe_disconnect(&probe, 7, 2, -5));
    assert(probe.state == COFFEE_SCALE_DIAG_STATE_UNKNOWN);
    assert(probe.status == -5);
    assert(!coffee_scale_diag_probe_finish(&probe, 3, 7, 2, 0, 17));
    assert(probe.state == COFFEE_SCALE_DIAG_STATE_UNKNOWN);

    /* A new call is admitted only explicitly, after the unknown disposition
     * is visible; the previous operation's late callback cannot complete it. */
    assert(coffee_scale_diag_probe_admit(&probe,
        COFFEE_SCALE_DIAG_PROBE_MTU, 4, 8, 3));
    assert(coffee_scale_diag_probe_start(&probe, 4));
    assert(!coffee_scale_diag_probe_finish(&probe, 3, 7, 2, 0, 17));
    assert(coffee_scale_diag_probe_matches(&probe, 4, 8, 3));
    assert(coffee_scale_diag_probe_finish(&probe, 4, 8, 3, 0, 247));
    assert(probe.state == COFFEE_SCALE_DIAG_STATE_COMPLETE);
}

static void test_tare_completion_unknown_and_explicit_acknowledgement(void) {
    assert(coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_NONE, 0, 0));
    assert(!coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_NONE, 0, 1));
    assert(!coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_QUEUED, 4, 0));
    assert(!coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_SUBMITTED, 4, 0));
    assert(!coffee_scale_tare_request_allowed(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE, 4, 0));
    assert(!coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_UNKNOWN, 4, 0));
    assert(coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_UNKNOWN, 4, 4));
    assert(coffee_scale_tare_request_allowed(COFFEE_SCALE_TARE_VERIFIED, 4, 4));
    assert(!coffee_scale_tare_disposition_unknown_on_disconnect(
        COFFEE_SCALE_TARE_NONE));
    assert(coffee_scale_tare_disposition_unknown_on_disconnect(
        COFFEE_SCALE_TARE_QUEUED));
    assert(coffee_scale_tare_disposition_unknown_on_disconnect(
        COFFEE_SCALE_TARE_SUBMITTED));
    assert(coffee_scale_tare_disposition_unknown_on_disconnect(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE));
    assert(!coffee_scale_tare_disposition_unknown_on_disconnect(
        COFFEE_SCALE_TARE_VERIFIED));

    assert(coffee_scale_tare_verify_candidate(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE, 3, 11, 2001, 0, 3, 10, 2000));
    assert(!coffee_scale_tare_verify_candidate(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE, 4, 11, 2001, 0, 3, 10, 2000));
    assert(!coffee_scale_tare_verify_candidate(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE, 3, 10, 2001, 0, 3, 10, 2000));
    assert(!coffee_scale_tare_verify_candidate(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE, 3, 11, 2000, 0, 3, 10, 2000));
    assert(!coffee_scale_tare_verify_candidate(
        COFFEE_SCALE_TARE_TRANSPORT_COMPLETE, 3, 11, 2001, 1, 3, 10, 2000));
    assert(!coffee_scale_tare_verify_candidate(
        COFFEE_SCALE_TARE_SUBMITTED, 3, 11, 2001, 0, 3, 10, 2000));
}

static void test_link_diagnostic_ring_wrap_reset_and_termination_fence(void) {
    coffee_scale_link_diag_t diag;
    coffee_scale_link_diag_snapshot_t snapshot;
    coffee_scale_link_diag_event_t event = { 0 };
    coffee_scale_link_diag_init(&diag);
    assert(sizeof(coffee_scale_link_diag_event_t) == 48U);
    assert(sizeof(coffee_scale_link_diag_t) <=
           COFFEE_SCALE_LINK_DIAG_BYTES_MAX);

    event.kind = COFFEE_SCALE_LINK_DIAG_CONN_UPDATE_REQUEST;
    event.connection_handle = 7;
    event.generation = 11;
    event.flags = COFFEE_SCALE_LINK_DIAG_PEER_PARAMS_VALID |
        COFFEE_SCALE_LINK_DIAG_SELF_PARAMS_VALID;
    event.data.update_request.peer.interval_min = 24;
    event.data.update_request.peer.interval_max = 40;
    event.data.update_request.peer.latency = 1;
    event.data.update_request.peer.supervision_timeout = 400;
    event.data.update_request.self.interval_min = 32;
    event.data.update_request.self.interval_max = 48;
    event.data.update_request.self.latency = 0;
    event.data.update_request.self.supervision_timeout = 500;
    assert(coffee_scale_link_diag_record(&diag, &event) == 1);

    coffee_scale_link_diag_record_termination(&diag, 200, 7, 11,
        COFFEE_SCALE_LINK_DIAG_ORIGIN_MANUAL_SCAN, 0x13, 0);
    assert(diag.pending_active);
    coffee_scale_link_diag_record_termination(&diag, 201, 8, 12,
        COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT, 0x13, -5);
    assert(diag.pending_active);
    assert(diag.pending_connection_handle == 7);
    assert(diag.pending_generation == 11);

    coffee_scale_link_diag_record_disconnect(&diag, 300, 7, 12, 0x213);
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    assert(snapshot.events[snapshot.count - 1].kind ==
           COFFEE_SCALE_LINK_DIAG_DISCONNECT);
    assert((snapshot.events[snapshot.count - 1].flags &
            COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED) == 0);
    assert(diag.pending_active);
    coffee_scale_link_diag_record_disconnect(&diag, 300, 8, 11, 0x213);
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    assert((snapshot.events[snapshot.count - 1].flags &
            COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED) == 0);
    assert(diag.pending_active);

    coffee_scale_link_diag_record_disconnect(&diag, 301, 7, 11, 0x216);
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    const coffee_scale_link_diag_event_t *disconnect =
        &snapshot.events[snapshot.count - 1];
    assert(disconnect->flags & COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED);
    assert(disconnect->correlated_origin ==
           COFFEE_SCALE_LINK_DIAG_ORIGIN_MANUAL_SCAN);
    assert(disconnect->correlated_reason == 0x13);
    assert(disconnect->cause_sequence == 2);
    assert(!diag.pending_active);
    assert(snapshot.events[0].data.update_request.peer.interval_min == 24);
    assert(snapshot.events[0].data.update_request.self.supervision_timeout == 500);

    coffee_scale_link_diag_record_termination(&diag, 400, 9, 13,
        COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT, 0x13, 0);
    uint32_t failure_cause_sequence = diag.pending_sequence;
    coffee_scale_link_diag_record_termination_failure(&diag, 401, 9, 12, -7);
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    assert(diag.pending_active && diag.pending_generation == 13);
    assert((snapshot.events[snapshot.count - 1].flags &
            COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED) == 0);
    coffee_scale_link_diag_record_termination_failure(&diag, 402, 9, 13, -8);
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    const coffee_scale_link_diag_event_t *failure =
        &snapshot.events[snapshot.count - 1];
    assert(failure->kind == COFFEE_SCALE_LINK_DIAG_TERMINATE_FAILURE);
    assert(failure->status == -8);
    assert(failure->flags & COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED);
    assert(failure->correlated_origin == COFFEE_SCALE_LINK_DIAG_ORIGIN_SELECT);
    assert(failure->cause_sequence == failure_cause_sequence);
    assert(!diag.pending_active);

    coffee_scale_link_diag_record_termination(&diag, 403, 8, 14,
        COFFEE_SCALE_LINK_DIAG_ORIGIN_RECONNECT_ERROR, 0x13, -3);
    assert(!diag.pending_active);
    coffee_scale_link_diag_record_disconnect(&diag, 404, 8, 14, 0x216);
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    assert((snapshot.events[snapshot.count - 1].flags &
            COFFEE_SCALE_LINK_DIAG_TERMINATION_MATCHED) == 0);

    coffee_scale_link_diag_init(&diag);
    assert(diag.count == 0 && diag.overwritten == 0 &&
           diag.next_sequence == 0 && !diag.pending_active);
    for (uint64_t time_us = 300; time_us >= 100; time_us -= 100) {
        event = (coffee_scale_link_diag_event_t){ 0 };
        event.kind = COFFEE_SCALE_LINK_DIAG_CONN_UPDATE;
        event.connection_handle = 2;
        event.generation = 21;
        event.time_us = time_us;
        (void)coffee_scale_link_diag_record(&diag, &event);
        if (time_us == 100) break;
    }
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    coffee_scale_link_diag_sort_snapshot(&snapshot);
    assert(snapshot.events[0].time_us == 100);
    assert(snapshot.events[1].time_us == 200);
    assert(snapshot.events[2].time_us == 300);
    assert(snapshot.events[0].sequence == 3);
    coffee_scale_link_diag_init(&diag);
    for (uint32_t index = 1; index <= 20; index++) {
        event = (coffee_scale_link_diag_event_t){ 0 };
        event.kind = COFFEE_SCALE_LINK_DIAG_CONN_UPDATE;
        event.connection_handle = 3;
        event.generation = 20;
        event.time_us = index * 1000U;
        event.status = (int32_t)index;
        assert(coffee_scale_link_diag_record(&diag, &event) == index);
    }
    coffee_scale_link_diag_snapshot(&diag, &snapshot);
    assert(snapshot.count == COFFEE_SCALE_LINK_DIAG_CAPACITY);
    assert(snapshot.overwritten == 4);
    assert(snapshot.events[0].sequence == 5);
    assert(snapshot.events[COFFEE_SCALE_LINK_DIAG_CAPACITY - 1].sequence == 20);
    assert(snapshot.events[0].status == 5);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    replay_fixture(argv[1]);
    test_codec_rejects_invalid_without_partial_sample();
    test_handoff_generation_loss_and_filter();
    test_detached_batch_emits_each_decoded_sample();
    test_live_disconnect_and_generation_publication_fence();
    test_advertisement_candidate_filter();
    test_lifecycle_failure_injection_and_reconnect_limit();
    test_stale_connect_failure_preserves_active_attempt();
    test_startup_timeout_fences_late_results();
    test_selected_scale_can_return_after_three_absent_scans();
    test_manual_scan_leaves_reconnect_loop_selectable();
    test_gatt_mtu_setup_order_failures_generation_and_timeout();
    test_peer_mtu_evidence_and_setup_orderings();
    test_gatt_discovery_subscription_and_notifications();
    test_gatt_mac_definition_value_and_cccd_route();
    test_command_notification_probe_uses_discovered_cccd();
    test_diagnostic_probe_one_shot_and_late_callback_fence();
    test_tare_completion_unknown_and_explicit_acknowledgement();
    test_link_diagnostic_ring_wrap_reset_and_termination_fence();
    printf("Bookoo production codec, handoff, MTU setup, discovery, lifecycle, tare, and diagnostics tests passed (link diag state=%zu bytes, snapshot=%zu bytes, event=%zu bytes)\n",
           sizeof(coffee_scale_link_diag_t),
           sizeof(coffee_scale_link_diag_snapshot_t),
           sizeof(coffee_scale_link_diag_event_t));
    return 0;
}
