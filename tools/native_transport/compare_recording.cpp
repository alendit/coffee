// Compile this driver once with each recorder. Compare the events the
// storage queue sees, including unobservable heat and late quality reports.
#include "shot_recorder.h"
#include <cstdio>

static unsigned observations, valid, losses;

static bool emit(void *, coffee_shot_event_t *event, uint32_t *) {
    if (event->type == COFFEE_SHOT_EVENT_SAMPLE) {
        observations += event->heater_observations;
        if (event->heat_valid) ++valid;
    }
    if (event->quality_flags & COFFEE_SHOT_QUALITY_HEAT_LOSS) ++losses;
    std::printf("%u %llu %u %u %u %u %a\n", event->type,
                static_cast<unsigned long long>(event->event_at_us),
                event->quality_flags, event->sample_index, event->heater_observations,
                event->heat_valid, static_cast<double>(event->heater_percent));
    return true;
}

static bool start(void *, uint64_t now, coffee_shot_start_t *shot) {
    std::snprintf(shot->id, sizeof(shot->id), "replay");
    std::snprintf(shot->recipe_id, sizeof(shot->recipe_id), "replay");
    shot->recipe_revision = 1;
    shot->start_monotonic_us = now;
    return true;
}

int main() {
    for (unsigned trial = 0; trial < 2048; ++trial) {
        BrewCupMetrics cup{};
        CoffeeShotRecorder recorder(cup);
        recorder.configure(emit, nullptr, start, nullptr);
        recorder.qualified_cycle(100, 90, 10, false);
        recorder.qualified_cycle(200, 90, 10, true);
        uint8_t stream[320];
        for (unsigned i = 0; i < sizeof(stream); i += 5) {
            uint8_t heat = ((i + trial) % 3) ? 8 : 0;
            uint8_t data[] = {128, 0, heat, 0, heat};
            if (i && (trial & 1) && i % 15 == 0)
                data[trial % 5] ^= (trial >> 1) & 255;
            memcpy(stream + i, data, 5);
        }
        // Split across every chunk width, including repeated stray headers.
        if (trial % 13 == 0) memset(stream + 64, 128, 80);
        unsigned step = 0;
        for (unsigned offset = 0; offset < sizeof(stream); ++step) {
            unsigned size = trial % 64 + 1;
            if (offset + size > sizeof(stream)) size = sizeof(stream) - offset;
            coffee_capture_record_t record = {};
            record.origin = (trial + step) % 3;
            auto data = record.origin == COFFEE_ORIGIN_CONTROL ?
                record.output_bytes : record.bytes;
            memcpy(data, stream + offset, size);
            record.tx_fifo_enqueued_us = 210 + step * 100;
            record.length = record.output_length = record.tx_fifo_enqueued = size;
            record.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
            if (step == 3) {
                switch ((trial / 64) % 8) {
                    case 1: record.flags = 1; break;
                    case 2: record.tx_fifo_enqueued_us = 0; break;
                    case 3: record.timing_flags = 0; break;
                    case 4: --record.tx_fifo_enqueued; break;
                    case 5: record.length = record.output_length = 65; break;
                    case 6: record.direction = COFFEE_DIR_GICAR_TO_LCC; break;
                    case 7: record.origin = 255; break;
                }
            }
            recorder.capture_output(record);
            recorder.qualified_cycle(300 + step * 100, 90, 10, true);
            offset += size;
        }
        recorder.qualified_cycle(300 + step * 100, 90, 10, false);
    }
    return observations && valid && losses ? 0 : 1;
}
