#include "bookoo_scale.h"
#include "shot_recorder.h"

#include <stdio.h>
#include <string.h>

struct SinkStats {
    uint32_t rejected_scale_samples;
};

static bool reject_crossing_sample(void *context,
                                   coffee_shot_event_t *event,
                                   uint32_t *loss_generation) {
    SinkStats *stats = static_cast<SinkStats *>(context);
    if (loss_generation != nullptr) *loss_generation = 0;
    if (event != nullptr && event->type == COFFEE_SHOT_EVENT_SCALE &&
        event->scale.kind == COFFEE_SHOT_SCALE_SAMPLE &&
        event->scale.filtered_weight_cg >= 4000) {
        ++stats->rejected_scale_samples;
        if (loss_generation != nullptr) *loss_generation = 7;
        return false;
    }
    return true;
}

static bool make_pinoro_start(void *, uint64_t at_us,
                              coffee_shot_start_t *start) {
    memset(start, 0, sizeof(*start));
    snprintf(start->id, sizeof(start->id), "pinoro-captured-40g");
    snprintf(start->recipe_id, sizeof(start->recipe_id), "pinoro");
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-capture");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision),
             "firmware-capture");
    snprintf(start->profile_revision, sizeof(start->profile_revision),
             "profile-capture");
    start->recipe_revision = 1;
    start->metric_definition_revision = 1;
    start->start_monotonic_us = at_us;
    return true;
}

static void captured_scale_frame(uint8_t frame[COFFEE_SCALE_FRAME_BYTES],
                                 int32_t weight_cg, int32_t flow_cg_s,
                                 uint8_t raw_byte_18) {
    memset(frame, 0, COFFEE_SCALE_FRAME_BYTES);
    frame[0] = 0x03;
    frame[1] = 0x0b;
    frame[2] = 0x01;
    frame[3] = 0x02;
    frame[4] = 0x03;
    frame[5] = 1;
    frame[6] = weight_cg < 0 ? '-' : '+';
    const uint32_t weight = weight_cg < 0 ?
        static_cast<uint32_t>(-weight_cg) : static_cast<uint32_t>(weight_cg);
    frame[7] = static_cast<uint8_t>(weight >> 16);
    frame[8] = static_cast<uint8_t>(weight >> 8);
    frame[9] = static_cast<uint8_t>(weight);
    frame[10] = '+';
    frame[11] = static_cast<uint8_t>(flow_cg_s >> 8);
    frame[12] = static_cast<uint8_t>(flow_cg_s);
    frame[13] = 70;
    frame[17] = 1;
    frame[18] = raw_byte_18;
    for (size_t i = 0; i + 1 < COFFEE_SCALE_FRAME_BYTES; ++i)
        frame[COFFEE_SCALE_FRAME_BYTES - 1] ^= frame[i];
}

static bool feed_captured_scale(CoffeeShotRecorder *recorder,
                                coffee_scale_processor_t *processor,
                                const uint8_t address[6], uint64_t received_us,
                                int32_t weight_cg, int32_t flow_cg_s,
                                uint8_t raw_byte_18) {
    uint8_t bytes[COFFEE_SCALE_FRAME_BYTES];
    captured_scale_frame(bytes, weight_cg, flow_cg_s, raw_byte_18);
    coffee_scale_raw_frame_t raw = {};
    memcpy(raw.bytes, bytes, sizeof(bytes));
    raw.length = COFFEE_SCALE_FRAME_BYTES;
    raw.address_type = 1;
    memcpy(raw.address, address, sizeof(raw.address));
    raw.received_us = received_us;
    raw.generation = 1;
    coffee_scale_snapshot_t snapshot = {};
    if (coffee_scale_processor_process_one(processor, &raw, 0, &snapshot) !=
            COFFEE_SCALE_PROCESS_VALID) return false;
    coffee_shot_scale_event_t event = {};
    if (!coffee_scale_record_event_from_frame(&raw,
            COFFEE_SCALE_PROCESS_VALID, &snapshot, &event)) return false;
    recorder->scale_event(event);
    recorder->advance_scale_watermark(received_us);
    return true;
}

static void scale_quality(CoffeeShotRecorder *recorder,
                          const uint8_t address[6], uint8_t reason,
                          uint64_t at_us, uint32_t quality_flags,
                          uint32_t request_id = 0, int32_t detail_status = 0) {
    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.reason = reason;
    event.address_type = 1;
    memcpy(event.address, address, sizeof(event.address));
    event.generation = 1;
    event.count = 1;
    event.quality_flags = quality_flags;
    event.request_id = request_id;
    event.detail_status = detail_status;
    event.received_us = at_us;
    recorder->scale_event(event);
    recorder->advance_scale_watermark(at_us);
}

int main() {
    constexpr uint64_t start_us = 10000000;
    const uint8_t address[6] = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65};
    SinkStats sink = {};
    BrewCupMetrics recorder_cup{};
    CoffeeShotRecorder recorder{recorder_cup};
    recorder.configure(reject_crossing_sample, &sink,
                       make_pinoro_start, nullptr);
    recorder.qualified_cycle(start_us - 800000, 92.0f, 0.0f, false);
    scale_quality(&recorder, address,
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
        start_us - 700000, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    scale_quality(&recorder, address, COFFEE_SHOT_SCALE_REASON_STREAM_READY,
        start_us - 600000, 0);

    coffee_scale_processor_t processor = {};
    coffee_scale_processor_init(&processor);
    if (coffee_scale_processor_new_generation(&processor) != 1) return 1;
    uint8_t raw_tag = 0;
    for (uint64_t at_us = start_us - 600000;
         at_us <= start_us - 100000; at_us += 100000) {
        if (!feed_captured_scale(&recorder, &processor, address, at_us,
                                 0, 0, raw_tag++)) return 2;
    }

    recorder.qualified_cycle(start_us, 94.0f, 10.0f, true);
    const uint32_t startup_tare_id = 1;
    scale_quality(&recorder, address, COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED,
        start_us + 10000, COFFEE_SHOT_SCALE_QUALITY_TARE,
        startup_tare_id, COFFEE_SHOT_SCALE_TARE_AT_SHOT_START);
    coffee_shot_live_summary_t live = {};
    recorder.live_summary(&live);
    if (live.has_last_weight_delta) return 8;
    scale_quality(&recorder, address, COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED,
        start_us + 50000, COFFEE_SHOT_SCALE_QUALITY_TARE, startup_tare_id);
    for (uint64_t at_us = start_us + 100000;
         at_us <= start_us + 500000; at_us += 100000) {
        recorder.qualified_cycle(at_us, 94.0f, 10.0f, true);
        const int32_t captured_weight_cg = at_us < start_us + 200000 ?
            0 : 4000;
        if (!feed_captured_scale(&recorder, &processor, address, at_us,
                                 captured_weight_cg, 101, raw_tag++)) return 3;
    }

    recorder.live_summary(&live);
    if (sink.rejected_scale_samples == 0 || recorder.blocked() ||
        !recorder.active() || live.phase != COFFEE_SHOT_LIVE_MACHINE ||
        !live.scale_eligible || !live.has_last_weight_delta ||
        live.last_weight_delta_cg < 4000 || live.scale_quality_flags != 0)
        return 4;
    coffee_shot_stop_scale_sample_t consumed = {};
    recorder.stop_input_scale_sample(&consumed);
    coffee_scale_snapshot_t latest = {};
    coffee_scale_processor_snapshot(&processor, &latest);
    if (!consumed.valid || consumed.received_us != start_us + 500000 ||
        consumed.sequence != latest.sequence ||
        consumed.reported_flow_cg_s != latest.decoded.flow_cg_s ||
        consumed.reported_flow_cg_s != 101) return 5;

    printf("{\"scenario\":\"Pinoro40g\",\"phase\":\"machine\","
           "\"shot_id\":\"%s\",\"start_us\":%llu,"
           "\"eligible\":%u,\"has_delta\":%u,\"delta_cg\":%d,"
           "\"flow_cg_s\":%d,\"scale_sequence\":%u,"
           "\"scale_received_us\":%llu,\"startup_tare_id\":%u,"
           "\"quality_flags\":%u,\"rejected_persistence_samples\":%u,"
           "\"active\":%u,\"blocked\":%u}\n",
           live.shot_id,
           static_cast<unsigned long long>(live.start_monotonic_us),
           live.scale_eligible, live.has_last_weight_delta,
           live.last_weight_delta_cg, consumed.reported_flow_cg_s,
           consumed.sequence,
           static_cast<unsigned long long>(consumed.received_us),
           startup_tare_id,
           live.scale_quality_flags,
           sink.rejected_scale_samples, recorder.active(), recorder.blocked());

    scale_quality(&recorder, address, COFFEE_SHOT_SCALE_REASON_GAP,
        start_us + 600000, COFFEE_SHOT_SCALE_QUALITY_GAP);
    consumed = {};
    recorder.stop_input_scale_sample(&consumed);
    if (!consumed.valid || consumed.reported_flow_cg_s != 0) return 6;
    printf("{\"scenario\":\"scale-quality\",\"flow_cg_s\":%d,"
           "\"valid\":%u}\n", consumed.reported_flow_cg_s,
           consumed.valid);

    const uint8_t other_address[6] = {0x65, 0x54, 0x43, 0x32, 0x11, 0x10};
    scale_quality(&recorder, other_address,
        COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
        start_us + 700000, COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    consumed = {};
    recorder.stop_input_scale_sample(&consumed);
    if (consumed.valid || consumed.reported_flow_cg_s != 0) return 7;
    printf("{\"scenario\":\"scale-change\",\"flow_cg_s\":%d,"
           "\"valid\":%u}\n", consumed.reported_flow_cg_s,
           consumed.valid);

    scale_quality(&recorder, other_address, COFFEE_SHOT_SCALE_REASON_DISCONNECT,
        start_us + 800000, COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    recorder.live_summary(&live);
    printf("{\"scenario\":\"scale-gap\",\"phase\":\"machine\","
           "\"shot_id\":\"%s\",\"start_us\":%llu,"
           "\"eligible\":%u,\"has_delta\":%u,\"delta_cg\":%d,"
           "\"quality_flags\":%u,\"active\":%u,\"blocked\":%u}\n",
           live.shot_id,
           static_cast<unsigned long long>(live.start_monotonic_us),
           live.scale_eligible, live.has_last_weight_delta,
           live.last_weight_delta_cg, live.scale_quality_flags,
           recorder.active(), recorder.blocked());
    return 0;
}
