// Compile this driver once with each recorder. Compare the events the
// storage queue sees, including unobservable heat and late quality reports.
#include "shot_recorder.h"
#include <cstdio>

static unsigned observations, valid, losses, pressure, scale, thermal;

static bool emit(void *, coffee_shot_event_t *event, uint32_t *) {
    if (event->type == COFFEE_SHOT_EVENT_SAMPLE) {
        observations += event->heater_observations;
        if (event->heat_valid) ++valid;
    }
    if (event->quality_flags & COFFEE_SHOT_QUALITY_HEAT_LOSS) ++losses;
    std::printf("%u %llu %u %u %u %u %a ", event->type,
                static_cast<unsigned long long>(event->event_at_us),
                event->quality_flags, event->sample_index, event->heater_observations,
                event->heat_valid, static_cast<double>(event->heater_percent));
    std::printf("%s %llu %u %u %d", event->start.id,
                static_cast<unsigned long long>(event->sequence),
                event->scale_quality_flags, event->scale_metrics.has_scale_baseline,
                event->scale_metrics.scale_baseline_weight_cg);
    if (event->type == COFFEE_SHOT_EVENT_SCALE) {
        ++scale;
        std::printf(" %u %d", event->scale.scale_sequence, event->scale.weight_cg);
    } else if (event->type == COFFEE_SHOT_EVENT_PRESSURE) {
        ++pressure;
        std::printf(" %u %d", event->pressure.sequence, event->pressure.raw_pressure_millibar);
    } else if (event->type == COFFEE_SHOT_EVENT_THERMAL) {
        ++thermal;
        std::printf(" %d", event->thermal.sensor_temperature_milli_c);
    }
    std::puts("");
    return true;
}

static bool start(void *, uint64_t now, coffee_shot_start_t *shot) {
    std::snprintf(shot->id, sizeof(shot->id), "shot-%llu", static_cast<unsigned long long>(now));
    std::snprintf(shot->recipe_id, sizeof(shot->recipe_id), "replay");
    shot->recipe_revision = 1;
    shot->start_monotonic_us = now;
    return true;
}

int main() {
    for (unsigned trial = 0; trial < 2048; ++trial) {
#ifdef COFFEE_ORIGINAL_RECORDER
        BrewCupMetrics cup{};
        CoffeeShotRecorder recorder(cup);
#else
        CoffeeShotRecorder recorder{};
#endif
        recorder.configure(emit, nullptr, start, nullptr);
        recorder.qualified_cycle(100, 90, 10, false);
        coffee_shot_scale_event_t sample = {};
        sample.kind = COFFEE_SHOT_SCALE_QUALITY;
        sample.address[1] = 17;
        sample.address_type = 1;
        sample.count = 1;
        sample.received_us = 105;
        sample.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
        recorder.scale_event(sample);
        sample.received_us = 125;
        sample.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
        recorder.scale_event(sample);
        sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
        sample.reason = 0;
        sample.generation = 1;
        sample.received_us = 160;
        recorder.scale_event(sample);
        recorder.advance_scale_watermark(180);
        coffee_pressure_event_t gauge = {};
        gauge.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
        gauge.generation = 1;
        gauge.has_sample = gauge.pressure_valid = 1;
        gauge.calibration_version = COFFEE_PRESSURE_CALIBRATION_VERSION;
        coffee_shot_thermal_observation_t observation = {};
        observation.at_us = 160;
        observation.sample.sensor_temperature_valid = 1;
        recorder.thermal_observation(observation);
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
            // Delay samples past the current cycle, then let the watermark
            // advance in bursts. Include backlogs crossing the next shot.
            gauge.sequence = step + 1;
            gauge.raw_pressure_millibar = 6050 + step;
            gauge.received_us = 210 + step * 100 - ((trial + step) % 4) * 55;
            sample.received_us = 220 + step * 100 - ((trial ^ step) % 3) * 85;
            sample.weight_cg = step * 18;
            sample.scale_sequence = step + 1;
            recorder.pressure_event(gauge);
            recorder.scale_event(sample);
            observation.at_us = 310 + step * 100;
            observation.sample.sensor_temperature_milli_c = 88000 + step;
            recorder.thermal_observation(observation);
            if (step % (trial % 41 + 1) == 0) {
                recorder.advance_scale_watermark(observation.at_us);
                recorder.advance_pressure_watermark(observation.at_us);
            }
            offset += size;
        }
        recorder.qualified_cycle(300 + step * 100, 90, 10, false);
        const uint64_t end = 300 + step * 100;
        recorder.qualified_cycle(end + 100, 91, 9, true);
        gauge.received_us = end - 20;
        ++gauge.sequence;
        recorder.pressure_event(gauge);
        sample.received_us = end - 10;
        ++sample.scale_sequence;
        recorder.scale_event(sample);
        recorder.advance_pressure_watermark(end + 100);
        recorder.advance_scale_watermark(end + 100);
        recorder.qualified_cycle(end + 200, 91, 9, false);
    }
    return observations && valid && losses && pressure && scale && thermal ? 0 : 1;
}
