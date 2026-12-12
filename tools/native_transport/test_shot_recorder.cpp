#include "shot_recorder.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        return false; \
    } \
} while (0)

struct RecorderHarness {
    coffee_shot_event_t events[256];
    uint16_t count;
    uint32_t next_generation;
    uint8_t fail_type;
    uint8_t fail_once;
    uint8_t recipe_revision;
    uint32_t next_id;

    RecorderHarness() : count(0), next_generation(41), fail_type(0),
        fail_once(0), recipe_revision(1), next_id(1) {
        memset(events, 0, sizeof(events));
    }
};

static bool emit_event(void *context, coffee_shot_event_t *event,
                       uint32_t *generation) {
    RecorderHarness *harness = static_cast<RecorderHarness *>(context);
    if (harness->fail_once && event->type == harness->fail_type) {
        harness->fail_once = 0;
        *generation = harness->next_generation;
        return false;
    }
    if (harness->count >= sizeof(harness->events) / sizeof(harness->events[0]))
        return false;
    harness->events[harness->count++] = *event;
    return true;
}

static bool make_start(void *context, uint64_t at_us,
                       coffee_shot_start_t *start) {
    RecorderHarness *harness = static_cast<RecorderHarness *>(context);
    snprintf(start->id, sizeof(start->id), "shot-%u", harness->next_id++);
    snprintf(start->recipe_id, sizeof(start->recipe_id), "recipe-a");
    start->recipe_revision = harness->recipe_revision;
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-test");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "fw-test");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile-test");
    start->start_monotonic_us = at_us;
    start->start_utc_us = 1760000000000000LL;
    start->metric_definition_revision = 1;
    return true;
}

static void initialize(CoffeeShotRecorder *recorder, RecorderHarness *harness) {
    recorder->configure(emit_event, harness, make_start, harness);
    recorder->qualified_cycle(100, 90.0f, 10.0f, false);
}

static void feed_frame(CoffeeShotRecorder *recorder, uint8_t origin,
                       const uint8_t *bytes, size_t length, uint64_t at_us,
                       uint8_t flags = COFFEE_CAPTURE_COMPLETE,
                       uint16_t admitted = 0, uint8_t timing = COFFEE_TIMING_TX_ENQUEUE) {
    coffee_capture_record_t record = {};
    record.direction = COFFEE_DIR_LCC_TO_GICAR;
    record.origin = origin;
    record.flags = flags;
    record.length = static_cast<uint16_t>(length);
    record.tx_fifo_enqueued = admitted == 0 ?
        static_cast<uint16_t>(length) : admitted;
    record.tx_fifo_enqueued_us = at_us;
    record.timing_flags = timing;
    if (origin == COFFEE_ORIGIN_CONTROL) {
        record.output_length = static_cast<uint8_t>(length);
        memcpy(record.output_bytes, bytes, length);
        memcpy(record.bytes, bytes, length);
    } else {
        memcpy(record.bytes, bytes, length);
    }
    recorder->capture_output(record);
}

static void lcc_frame(bool heater_on, uint8_t frame[5]) {
    frame[0] = 0x80;
    frame[1] = 0;
    frame[2] = heater_on ? 0x08 : 0;
    frame[3] = 0;
    frame[4] = static_cast<uint8_t>((frame[0] + frame[1] + frame[2] +
                                     frame[3]) & 0x7fU);
}

static const coffee_shot_event_t *find_sample(const RecorderHarness &harness,
                                              const char *id,
                                              uint16_t index) {
    for (uint16_t i = 0; i < harness.count; ++i) {
        const coffee_shot_event_t &event = harness.events[i];
        if (event.type == COFFEE_SHOT_EVENT_SAMPLE &&
            strcmp(event.start.id, id) == 0 && event.sample_index == index)
            return &event;
    }
    return nullptr;
}

static uint16_t count_events(const RecorderHarness &harness, uint8_t type,
                             const char *id = nullptr) {
    uint16_t count = 0;
    for (uint16_t i = 0; i < harness.count; ++i) {
        if (harness.events[i].type == type &&
            (id == nullptr || strcmp(harness.events[i].start.id, id) == 0)) ++count;
    }
    return count;
}

static const coffee_shot_event_t *find_event(const RecorderHarness &harness,
                                              uint8_t type, const char *id) {
    for (uint16_t i = 0; i < harness.count; ++i) {
        const coffee_shot_event_t &event = harness.events[i];
        if (event.type == type && strcmp(event.start.id, id) == 0)
            return &event;
    }
    return nullptr;
}

static bool test_irregular_cycles_and_output_sources() {
    RecorderHarness harness;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    initialize(&recorder, &harness);
    const uint64_t first_times[] = {210, 317, 425, 542, 650};
    const float first_temps[] = {90, 92, 94, 96, 98};
    recorder.qualified_cycle(first_times[0], first_temps[0], 10.0f, true);
    for (size_t i = 1; i < 4; ++i)
        recorder.qualified_cycle(first_times[i], first_temps[i], 10.0f, true);

    uint8_t on[5], off[5];
    lcc_frame(true, on);
    lcc_frame(false, off);
    feed_frame(&recorder, COFFEE_ORIGIN_MIRRORED, on, 2, 490);
    feed_frame(&recorder, COFFEE_ORIGIN_MIRRORED, on + 2, 3, 500);

    coffee_capture_record_t transformed = {};
    transformed.direction = COFFEE_DIR_LCC_TO_GICAR;
    transformed.origin = COFFEE_ORIGIN_CONTROL;
    transformed.flags = COFFEE_CAPTURE_COMPLETE;
    transformed.length = sizeof(on);
    transformed.tx_fifo_enqueued = sizeof(off);
    transformed.tx_fifo_enqueued_us = 600;
    transformed.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
    transformed.output_length = sizeof(off);
    memcpy(transformed.bytes, on, sizeof(on));
    memcpy(transformed.output_bytes, off, sizeof(off));
    recorder.capture_output(transformed);
    recorder.qualified_cycle(first_times[4], first_temps[4], 10.0f, true);

    feed_frame(&recorder, COFFEE_ORIGIN_GENERATED, on, sizeof(on), 690);
    const uint64_t second_times[] = {760, 870, 980, 1090, 1200};
    const float second_temps[] = {95, 96, 97, 98, 99};
    for (size_t i = 0; i < 5; ++i)
        recorder.qualified_cycle(second_times[i], second_temps[i], 10.0f, true);

    const coffee_shot_event_t *first = find_sample(harness, "shot-1", 0);
    const coffee_shot_event_t *second = find_sample(harness, "shot-1", 1);
    CHECK(first != nullptr && second != nullptr);
    CHECK(first->cycle_count == 5 && first->interval_start_us == 210 &&
          first->interval_end_us == 650);
    CHECK(fabs(first->temperature_mean_c - 94.0f) < 0.001f);
    if (first->heater_observations != 2 || !first->heat_valid ||
        fabs(first->heater_percent - 50.0f) >= 0.001f) {
        fprintf(stderr, "first heater sample: count=%u valid=%u percent=%f quality=%x events=%u\n",
                first->heater_observations, first->heat_valid,
                first->heater_percent, first->quality_flags, harness.count);
        for (uint16_t i = 0; i < harness.count; ++i)
            fprintf(stderr, "event[%u] type=%u seq=%llu at=%llu flags=%x index=%u\n",
                i, harness.events[i].type,
                static_cast<unsigned long long>(harness.events[i].sequence),
                static_cast<unsigned long long>(harness.events[i].event_at_us),
                harness.events[i].quality_flags, harness.events[i].sample_index);
    }
    CHECK(first->heater_observations == 2 && first->heat_valid &&
          fabs(first->heater_percent - 50.0f) < 0.001f);
    CHECK(second->cycle_count == 5 && second->interval_start_us == 650 &&
          second->interval_end_us == 1200);
    CHECK(second->heater_observations == 1 && second->heat_valid &&
          second->heater_percent == 100.0f);
    coffee_shot_live_summary_t review = {};
    recorder.live_summary(&review);
    CHECK(review.review.temperature_min_c == first->temperature_mean_c &&
          review.review.temperature_max_c == second->temperature_mean_c);
    CHECK(review.review.temperature_intervals == 2 && review.review.heater_observations == 3);
    CHECK(fabs(review.review.heat_sum / review.review.heater_observations - 200.0 / 3) < .001);

    harness.recipe_revision = 2;
    recorder.qualified_cycle(1240, 101.0f, 10.0f, true);
    CHECK(recorder.active());
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_TERMINAL, "shot-1") == 0);
    recorder.qualified_cycle(1350, 100.0f, 10.0f, true);
    recorder.qualified_cycle(1460, 100.0f, 10.0f, false);
    const coffee_shot_event_t *partial = find_sample(harness, "shot-1", 2);
    CHECK(partial != nullptr && partial->cycle_count == 3 &&
          partial->interval_start_us == 1200 && partial->interval_end_us == 1460);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_TERMINAL, "shot-1") == 1);
    recorder.live_summary(&review);
    CHECK(review.completed.available && review.completed.review.temperature_intervals == 3);
    CHECK(review.completed.review.temperature_min_c == first->temperature_mean_c &&
          review.completed.review.temperature_max_c == partial->temperature_mean_c);
    CHECK(review.completed.review.heater_observations == 3);
    recorder.qualified_cycle(1470, 100.0f, 10.0f, false);
    recorder.qualified_cycle(1480, 100.0f, 10.0f, true);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START, "shot-2") == 1);
    recorder.live_summary(&review);
    CHECK(review.review.temperature_intervals == 0 && review.review.heater_observations == 0);
    bool second_revision = false;
    for (uint16_t i = 0; i < harness.count; ++i) {
        if (harness.events[i].type == COFFEE_SHOT_EVENT_START &&
            strcmp(harness.events[i].start.id, "shot-2") == 0)
            second_revision = harness.events[i].start.recipe_revision == 2;
    }
    CHECK(second_revision);
    return true;
}

static bool test_start_utc_uses_capture_clock_pair() {
    const int64_t wall_at_processing = 1760000000123456LL;
    CHECK(coffee_shot_start_utc_for_capture(
        wall_at_processing, 9000000, 8999500) == wall_at_processing - 500);
    CHECK(coffee_shot_start_utc_for_capture(
        wall_at_processing, 9000000, 9000001) == 0);
    CHECK(coffee_shot_start_utc_for_capture(100, 9000000, 8999500) == 0);
    return true;
}

static bool test_native_lifecycle_ignores_lcc_edges_and_uses_request_time() {
    RecorderHarness harness = {};
    harness.recipe_revision = 3;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    initialize(&recorder, &harness);
    recorder.native_request(1000);
    CHECK(!recorder.active());
    recorder.qualified_cycle(1500, 90.0f, 10.0f, true);
    CHECK(!recorder.active());
    recorder.native_start(2000);
    CHECK(recorder.active());
    const coffee_shot_event_t *start = find_event(
        harness, COFFEE_SHOT_EVENT_START, "shot-1");
    CHECK(start != nullptr && start->event_at_us == 2000 &&
          start->start.start_monotonic_us == 2000 &&
          start->start.requested_monotonic_us == 1000);
    recorder.qualified_cycle(2500, 90.0f, 10.0f, false);
    CHECK(recorder.active());
    recorder.native_stop(4000, COFFEE_SHOT_COMPLETE);
    CHECK(!recorder.active());
    const coffee_shot_event_t *terminal = find_event(
        harness, COFFEE_SHOT_EVENT_TERMINAL, "shot-1");
    CHECK(terminal != nullptr && terminal->event_at_us == 4000 &&
          terminal->terminal_status == COFFEE_SHOT_COMPLETE);
    return true;
}

static bool test_capture_gap_discards_partial_and_waits_for_owner_restart() {
    RecorderHarness harness;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    recorder.configure(emit_event, &harness, make_start, &harness);
    recorder.qualified_cycle(100, 90.0f, 10.0f, false);
    recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    recorder.qualified_cycle(300, 91.0f, 10.0f, true);
    recorder.qualified_cycle(400, 92.0f, 10.0f, true);
    recorder.transport_gap(550, COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
    const uint64_t times[] = {600, 700, 800, 900, 1000};
    for (size_t i = 0; i < 5; ++i)
        recorder.qualified_cycle(times[i], 94.0f + i, 10.0f, true);
    CHECK(!recorder.active());
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) == 1);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_TERMINAL) == 1);
    bool interrupted = false;
    for (uint16_t i = 0; i < harness.count; ++i) {
        const coffee_shot_event_t &event = harness.events[i];
        if (event.type == COFFEE_SHOT_EVENT_TERMINAL)
            interrupted = event.terminal_status == COFFEE_SHOT_INTERRUPTED;
    }
    CHECK(interrupted);
    CHECK(find_sample(harness, "shot-1", 0) == nullptr);

    recorder.qualified_cycle(1200, 95.0f, 10.0f, false);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) == 1);
    recorder.qualified_cycle(1300, 95.0f, 10.0f, true);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) == 2);
    return true;
}

static bool test_stale_gap_requires_fresh_toggle() {
    RecorderHarness harness;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    initialize(&recorder, &harness);
    recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    recorder.qualified_cycle(300, 91.0f, 10.0f, true);
    recorder.stale_machine(400);
    CHECK(!recorder.active());
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) == 1);
    bool interrupted = false;
    for (uint16_t i = 0; i < harness.count; ++i) {
        if (harness.events[i].type == COFFEE_SHOT_EVENT_TERMINAL)
            interrupted = harness.events[i].terminal_status ==
                          COFFEE_SHOT_INTERRUPTED;
    }
    CHECK(interrupted);
    recorder.qualified_cycle(500, 92.0f, 10.0f, false);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) == 1);
    recorder.qualified_cycle(600, 92.0f, 10.0f, false);
    recorder.qualified_cycle(700, 93.0f, 10.0f, true);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) == 2);
    return true;
}

static bool test_late_output_failure_and_pending_overflow() {
    RecorderHarness late_harness;
    BrewCupMetrics late_recorder_cup{};
    CoffeeShotRecorder late_recorder{late_recorder_cup};
    initialize(&late_recorder, &late_harness);
    late_recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    late_recorder.qualified_cycle(300, 91.0f, 10.0f, true);
    late_recorder.qualified_cycle(400, 92.0f, 10.0f, true);
    late_recorder.qualified_cycle(500, 93.0f, 10.0f, true);
    late_recorder.qualified_cycle(600, 94.0f, 10.0f, true);
    late_recorder.qualified_cycle(700, 95.0f, 10.0f, true);
    uint8_t on[5];
    lcc_frame(true, on);
    feed_frame(&late_recorder, COFFEE_ORIGIN_GENERATED, on, sizeof(on), 350);
    bool late = false;
    for (uint16_t i = 0; i < late_harness.count; ++i) {
        const coffee_shot_event_t &event = late_harness.events[i];
        if (event.type == COFFEE_SHOT_EVENT_QUALITY &&
            strcmp(event.start.id, "shot-1") == 0 &&
            (event.quality_flags & COFFEE_SHOT_QUALITY_LATE_OBSERVATION) != 0)
            late = true;
    }
    CHECK(late);

    RecorderHarness failure_harness;
    BrewCupMetrics failure_recorder_cup{};
    CoffeeShotRecorder failure_recorder{failure_recorder_cup};
    initialize(&failure_recorder, &failure_harness);
    failure_recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    failure_recorder.qualified_cycle(300, 91.0f, 10.0f, true);
    failure_recorder.qualified_cycle(400, 92.0f, 10.0f, true);
    feed_frame(&failure_recorder, COFFEE_ORIGIN_MIRRORED, on, 2, 350);
    feed_frame(&failure_recorder, COFFEE_ORIGIN_CONTROL, on + 2, 3, 380,
               COFFEE_CAPTURE_PARTIAL, 1);
    feed_frame(&failure_recorder, COFFEE_ORIGIN_MIRRORED, on + 2, 3, 390);
    const uint64_t times[] = {500, 600, 700, 800};
    for (size_t i = 0; i < 4; ++i)
        failure_recorder.qualified_cycle(times[i], 93.0f + i, 10.0f, true);
    const coffee_shot_event_t *failed_sample =
        find_sample(failure_harness, "shot-1", 0);
    CHECK(failed_sample != nullptr && failed_sample->heat_valid == 0);
    CHECK((failed_sample->quality_flags & COFFEE_SHOT_QUALITY_HEAT_LOSS) != 0);

    RecorderHarness overflow_harness;
    BrewCupMetrics overflow_recorder_cup{};
    CoffeeShotRecorder overflow_recorder{overflow_recorder_cup};
    initialize(&overflow_recorder, &overflow_harness);
    overflow_recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    for (uint64_t i = 0; i <= COFFEE_SHOT_PENDING_OBSERVATIONS; ++i)
        feed_frame(&overflow_recorder, COFFEE_ORIGIN_MIRRORED, on,
                   sizeof(on), 1000 + i);
    const uint64_t interval[] = {300, 400, 500, 600, 700};
    for (size_t i = 0; i < 5; ++i)
        overflow_recorder.qualified_cycle(interval[i], 94.0f, 10.0f, true);
    const coffee_shot_event_t *overflow_sample =
        find_sample(overflow_harness, "shot-1", 0);
    CHECK(overflow_sample != nullptr && overflow_sample->heat_valid == 0);
    CHECK((overflow_sample->quality_flags &
           COFFEE_SHOT_QUALITY_HEAT_UNKNOWN_ALL) != 0);
    return true;
}

static bool test_event_loss_keeps_live_recorder_progress() {
    const uint8_t failed_types[] = {COFFEE_SHOT_EVENT_START,
                                    COFFEE_SHOT_EVENT_SAMPLE,
                                    COFFEE_SHOT_EVENT_TERMINAL};
    for (size_t case_index = 0;
         case_index < sizeof(failed_types) / sizeof(failed_types[0]);
         ++case_index) {
        RecorderHarness harness;
        BrewCupMetrics recorder_cup{};
        CoffeeShotRecorder recorder{recorder_cup};
        initialize(&recorder, &harness);
        harness.fail_type = failed_types[case_index];
        harness.fail_once = 1;
        recorder.qualified_cycle(200, 90.0f, 10.0f, true);
        if (failed_types[case_index] == COFFEE_SHOT_EVENT_SAMPLE) {
            recorder.qualified_cycle(300, 91.0f, 10.0f, true);
            recorder.qualified_cycle(400, 92.0f, 10.0f, true);
            recorder.qualified_cycle(500, 93.0f, 10.0f, true);
            recorder.qualified_cycle(600, 94.0f, 10.0f, true);
        } else if (failed_types[case_index] == COFFEE_SHOT_EVENT_TERMINAL) {
            recorder.qualified_cycle(300, 91.0f, 10.0f, false);
        }
        CHECK(!recorder.blocked());
        const bool active_before_ack = recorder.active();
        const uint8_t cycles_before_ack = recorder.partial_cycles();
        coffee_shot_live_summary_t before_ack = {};
        recorder.live_summary(&before_ack);
        recorder.acknowledge_loss(harness.next_generation);
        coffee_shot_live_summary_t after_ack = {};
        recorder.live_summary(&after_ack);
        CHECK(!recorder.blocked() && recorder.active() == active_before_ack &&
              recorder.partial_cycles() == cycles_before_ack &&
              memcmp(&before_ack, &after_ack, sizeof(before_ack)) == 0);
        if (recorder.active())
            recorder.qualified_cycle(5000200, 95.0f, 10.0f, true);
        recorder.qualified_cycle(5100000, 95.0f, 10.0f, false);
        recorder.qualified_cycle(5200000, 95.0f, 10.0f, true);
        CHECK(!recorder.blocked());
        CHECK(count_events(harness, COFFEE_SHOT_EVENT_START) ==
              (failed_types[case_index] == COFFEE_SHOT_EVENT_START ? 1 : 2));
    }
    return true;
}

static bool test_connected_scale_start_event_order() {
    RecorderHarness harness;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    initialize(&recorder, &harness);
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};

    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.received_us = 150;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, address, sizeof(address));
    recorder.scale_event(selected);

    coffee_shot_scale_event_t ready = selected;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.received_us = 160;
    recorder.scale_event(ready);
    recorder.advance_scale_watermark(160);

    coffee_shot_scale_event_t prebrew = {};
    prebrew.kind = COFFEE_SHOT_SCALE_SAMPLE;
    prebrew.received_us = 180;
    prebrew.address_type = 1;
    memcpy(prebrew.address, address, sizeof(address));
    prebrew.generation = 1;
    recorder.scale_event(prebrew);
    recorder.advance_scale_watermark(180);

    recorder.qualified_cycle(200, 90.0f, 0.0f, true);
    CHECK(harness.count >= 2);
    CHECK(harness.events[0].type == COFFEE_SHOT_EVENT_START &&
          harness.events[0].sequence == 1);
    CHECK(harness.events[1].type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
          harness.events[1].sequence == 2);
    CHECK(strcmp(harness.events[0].start.id, "shot-1") == 0 &&
          strcmp(harness.events[1].start.id, "shot-1") == 0);
    return true;
}

static bool test_pressure_events_follow_machine_time_not_arrival_order() {
    RecorderHarness harness;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    initialize(&recorder, &harness);
    recorder.qualified_cycle(210, 93.0f, 10.0f, true);
    CHECK(recorder.active());

    coffee_pressure_event_t delayed = {};
    delayed.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
    delayed.sequence = 1;
    delayed.generation = 1;
    delayed.received_us = 250;
    delayed.has_sample = 1;
    delayed.pressure_valid = 1;
    delayed.adc_code = 6000;
    delayed.sensor_voltage_uv = 2287500;
    delayed.raw_pressure_millibar = 7150;
    delayed.filtered_pressure_millibar = 7150;
    delayed.has_filtered_pressure = 1;
    delayed.calibration_version = COFFEE_PRESSURE_CALIBRATION_VERSION;
    recorder.pressure_event(delayed);
    recorder.advance_pressure_watermark(300);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_PRESSURE) == 0);

    recorder.qualified_cycle(317, 94.0f, 10.0f, true);
    recorder.advance_pressure_watermark(318);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_PRESSURE, "shot-1") == 1);

    recorder.qualified_cycle(425, 94.0f, 10.0f, false);
    CHECK(!recorder.active());
    coffee_pressure_event_t late_in_shot = delayed;
    late_in_shot.sequence = 2;
    late_in_shot.received_us = 400;
    recorder.pressure_event(late_in_shot);
    recorder.advance_pressure_watermark(500);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_PRESSURE, "shot-1") == 2);

    coffee_pressure_event_t after_end = delayed;
    after_end.sequence = 3;
    after_end.received_us = 426;
    recorder.pressure_event(after_end);
    recorder.advance_pressure_watermark(500);
    recorder.qualified_cycle(600, 94.0f, 10.0f, true);
    after_end.sequence = 4;
    after_end.received_us = 500; // idle interval: must not enter shot-2.
    recorder.pressure_event(after_end);
    recorder.advance_pressure_watermark(700);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_PRESSURE) == 2);
    CHECK(count_events(harness, COFFEE_SHOT_EVENT_PRESSURE, "shot-2") == 0);
    for (uint16_t i = 0; i < harness.count; ++i) {
        const coffee_shot_event_t &event = harness.events[i];
        if (event.type == COFFEE_SHOT_EVENT_PRESSURE) {
            CHECK(event.event_at_us <= 425);
            CHECK(strcmp(event.start.id, "shot-1") == 0);
        }
    }
    return true;
}

static bool test_cleaning_discard_cancels_live_and_completed_provisional() {
    RecorderHarness live_harness;
    BrewCupMetrics live_recorder_cup{};
    CoffeeShotRecorder live_recorder{live_recorder_cup};
    initialize(&live_recorder, &live_harness);
    live_recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    CHECK(live_harness.count == 1 &&
          live_harness.events[0].type == COFFEE_SHOT_EVENT_START);
    char discarded_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(live_recorder.discard_current(350, 200, discarded_id,
                                        sizeof(discarded_id)));
    CHECK(strcmp(discarded_id, "shot-1") == 0);
    CHECK(live_harness.count == 2 &&
          live_harness.events[1].type == COFFEE_SHOT_EVENT_DISCARD &&
          strcmp(live_harness.events[1].start.id, "shot-1") == 0);
    CHECK(!live_recorder.active());
    coffee_shot_live_summary_t live = {};
    live_recorder.live_summary(&live);
    CHECK(live.phase == COFFEE_SHOT_LIVE_IDLE && live.shot_id[0] == '\0');
    live_recorder.qualified_cycle(400, 91.0f, 10.0f, true);
    CHECK(live_harness.count == 3 &&
          live_harness.events[2].type == COFFEE_SHOT_EVENT_START &&
          strcmp(live_harness.events[2].start.id, "shot-2") == 0);

    RecorderHarness completed_harness;
    BrewCupMetrics completed_recorder_cup{};
    CoffeeShotRecorder completed_recorder{completed_recorder_cup};
    initialize(&completed_recorder, &completed_harness);
    completed_recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    completed_recorder.qualified_cycle(300, 90.0f, 10.0f, false);
    coffee_shot_live_summary_t completed = {};
    completed_recorder.live_summary(&completed);
    CHECK(completed.phase == COFFEE_SHOT_LIVE_IDLE &&
          completed.completed.available &&
          strcmp(completed.completed.shot_id, "shot-1") == 0);
    memset(discarded_id, 0, sizeof(discarded_id));
    CHECK(completed_recorder.discard_current(350, 200, discarded_id,
                                             sizeof(discarded_id)));
    completed_recorder.live_summary(&completed);
    CHECK(strcmp(discarded_id, "shot-1") == 0 &&
          completed.completed.available == 0 &&
          completed_recorder.partial_cycles() == 0);
    CHECK(completed_harness.count == 4 &&
          completed_harness.events[3].type == COFFEE_SHOT_EVENT_DISCARD);
    return true;
}

static bool test_scale_overflow_range_marks_both_shots() {
    RecorderHarness harness;
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    initialize(&recorder, &harness);
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.received_us = 150;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, address, sizeof(address));
    recorder.scale_event(selected);
    coffee_shot_scale_event_t ready = selected;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.received_us = 160;
    recorder.scale_event(ready);
    recorder.advance_scale_watermark(160);
    coffee_shot_scale_event_t prebrew = {};
    prebrew.kind = COFFEE_SHOT_SCALE_SAMPLE;
    prebrew.received_us = 180;
    prebrew.address_type = 1;
    memcpy(prebrew.address, address, sizeof(address));
    prebrew.generation = 1;
    recorder.scale_event(prebrew);
    recorder.advance_scale_watermark(180);

    const uint64_t machine_times[] = {
        200, 310, 420, 530, 640, 750, 860, 970, 1080, 1190, 1300, 1410, 1530,
    };
    recorder.qualified_cycle(machine_times[0], 90.0f, 0.0f, true);
    for (size_t i = 1; i < sizeof(machine_times) / sizeof(machine_times[0]); ++i)
        recorder.qualified_cycle(machine_times[i], 90.0f, 0.0f, true);

    for (uint32_t i = 0; i < COFFEE_SHOT_PENDING_SCALE_EVENTS; ++i) {
        coffee_shot_scale_event_t sample = {};
        sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
        sample.received_us = 1540;
        sample.address_type = 1;
        memcpy(sample.address, address, sizeof(address));
        sample.generation = 1;
        sample.scale_sequence = i + 1;
        sample.weight_cg = static_cast<int32_t>(i);
        recorder.scale_event(sample);
    }
    const uint64_t dropped_times[] = {1550, 1700, 1850, 1900};
    for (size_t i = 0; i < sizeof(dropped_times) / sizeof(dropped_times[0]); ++i) {
        coffee_shot_scale_event_t sample = {};
        sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
        sample.received_us = dropped_times[i];
        sample.address_type = 1;
        memcpy(sample.address, address, sizeof(address));
        sample.generation = 1;
        sample.scale_sequence = 100 + i;
        recorder.scale_event(sample);
    }
    CHECK(recorder.pending_scale_dropped() == 4);
    recorder.qualified_cycle(1600, 90.0f, 0.0f, false);
    recorder.qualified_cycle(1810, 90.0f, 0.0f, true);
    recorder.qualified_cycle(1920, 90.0f, 0.0f, true);

    uint8_t loss_rows = 0;
    bool loss_for_a = false;
    bool loss_for_b = false;
    for (uint16_t i = 0; i < harness.count; ++i) {
        const coffee_shot_event_t &event = harness.events[i];
        if (event.type != COFFEE_SHOT_EVENT_SCALE ||
            event.scale.reason != COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS) continue;
        ++loss_rows;
        CHECK(event.scale.count == 4 && event.scale.loss_first_us == 1550 &&
              event.scale.loss_last_us == 1900);
        if (strcmp(event.start.id, "shot-1") == 0 &&
            event.scale.received_us == 1550) loss_for_a = true;
        if (strcmp(event.start.id, "shot-2") == 0 &&
            event.scale.received_us == 1810) loss_for_b = true;
    }
    CHECK(loss_rows == 1 && !loss_for_a && loss_for_b);
    return true;
}

int main() {
    if (!test_irregular_cycles_and_output_sources() ||
        !test_start_utc_uses_capture_clock_pair() ||
        !test_native_lifecycle_ignores_lcc_edges_and_uses_request_time() ||
        !test_capture_gap_discards_partial_and_waits_for_owner_restart() ||
        !test_stale_gap_requires_fresh_toggle() ||
        !test_late_output_failure_and_pending_overflow() ||
        !test_event_loss_keeps_live_recorder_progress() ||
        !test_connected_scale_start_event_order() ||
        !test_pressure_events_follow_machine_time_not_arrival_order() ||
        !test_cleaning_discard_cancels_live_and_completed_provisional() ||
        !test_scale_overflow_range_marks_both_shots()) return 1;
    puts("PASS portable five-cycle shot recorder, qualified FIFO output and loss recovery");
    return 0;
}
