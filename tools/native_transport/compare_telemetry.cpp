// Compare the wire, calibration and history boundaries with the upstream
// owners on captured traffic, damaged traffic and a deterministic soak.
#include "data_plane.h"
#include "brew_safety.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace original {
constexpr int16_t kNoGraphPoint = INT16_MIN;
constexpr uint32_t kFreshMs = 5000;
struct TelemetryState {
    coffee_brew_input_t brew_input{};
    struct {
        void native_close_thermal_recovery(uint64_t, int) {}
    } shot_recorder;
    uint64_t heater_times[1024]{}, graph_timestamps_us[COFFEE_GRAPH_POINTS]{};
    bool heater_values[1024]{};
    size_t heater_head{}, heater_count{};
    uint32_t heater_on{}, graph_epoch = 1;
    uint8_t graph_count{}, steam_mode_source = COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW;
    int16_t graph[COFFEE_GRAPH_POINTS]{}, heater_graph[COFFEE_GRAPH_POINTS]{};
    uint64_t graph_at_us{}, graph_sequence{}, last_frame_us{}, steam_mode_on_us{};
    uint64_t steam_rearm_after_us{}, steam_pump_since_us{};
    bool steam_mode{}, steam_mode_known = true, steam_button_armed{};
    bool lcc_pump_edge_armed{}, steam_pump_pending{};
    float temperature_c{};
    uint8_t gicar_buffer[36]{}, lcc_buffer[10]{};
    uint64_t gicar_times[36]{}, lcc_times[10]{};
    size_t gicar_length{}, lcc_length{};
    uint64_t first{};
    bool accepted{};
};

bool begin_stale_gap(TelemetryState *, uint64_t) { return false; }
void reset_machine_activity_after_gap(TelemetryState *) {}
bool parse_lcc(TelemetryState *s, const uint8_t *frame, size_t n, uint64_t) {
    s->first = s->lcc_times[0];
    return s->accepted = coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_LCC_COMMAND, frame, n);
}
bool parse_gicar(TelemetryState *s, const uint8_t *frame, uint64_t) {
    s->first = s->gicar_times[0];
    return s->accepted = coffee_builtin_frame_validate(COFFEE_BUILTIN_FRAME_GICAR_REPLY, frame, 18);
}
#include "original_telemetry.hpp"
}

static void check_stream() {
    CoffeeFrames rx;
    unsigned bytes = 0, frames = 0;
    for (int pass = 0; pass < 2; ++pass) {
        original::TelemetryState old;
        rx.discard();
        for (;;) {
            uint64_t at;
            uint8_t kind, byte;
            assert(fread(&at, 8, 1, stdin) == 1);
            if (!at) break;
            assert(fread(&kind, 1, 1, stdin) && fread(&byte, 1, 1, stdin));
            ++bytes;
            old.accepted = false;
            if (kind) original::feed_gicar(&old, &byte, 1, at);
            else original::feed_lcc(&old, &byte, 1, at);
            const auto &f = rx.next(kind ? COFFEE_RX_GICAR : COFFEE_RX_LCC, &byte, 1, at);
            assert(f.used == 1 && f.ready == old.accepted);
            assert(rx.gicar_length() == old.gicar_length && rx.lcc_length() == old.lcc_length);
            if (!f.ready) continue;
            ++frames;
            assert(f.first_us == old.first);
            const auto *raw = kind ? old.gicar_buffer : old.lcc_buffer;
            assert(!memcmp(f.bytes, raw, kind ? 18 : 5));
            if (kind) {
                assert(f.steam == coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, raw));
                assert(f.water == coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON, raw));
                assert(f.brew == coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, raw));
            } else {
                assert(f.valve == coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, raw));
                assert(f.pump == coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, raw));
                assert(f.heater == coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, raw));
            }
        }
    }
    assert(frames && bytes);
    printf("PASS telemetry prefixes, %u bytes and %u timed frames\n", bytes, frames);
}

int main() {
    check_stream();
    CoffeeFrames rx;
    for (unsigned adc = 0; adc < 32768; ++adc) {
        uint8_t raw[18] = {0x81};
        raw[8] = adc >> 8;
        raw[9] = adc & 127;
        raw[10] = adc & 128 ? 127 : 0;
        raw[17] = (raw[0] + raw[8] + raw[9] + raw[10]) & 127;
        float old = original::sensor_temperature(original::adc_value(raw + 8));
        const auto &f = rx.next(COFFEE_RX_GICAR, raw, 18, adc + 1);
        assert(f.ready && f.used == 18);
        assert((isnan(old) && isnan(f.sensor)) || !memcmp(&old, &f.sensor, sizeof old));
    }
    original::TelemetryState old;
    CoffeeMeter meter;
    uint64_t now = 0;
    for (unsigned i = 0; i < 100000; ++i) {
        now += i % 8111 == 0 ? 5000001 : i % 2 ? 311 : 921;
        if (i % 18733 == 0) {
            original::reset_steam_mode_after_gap(&old, now);
            meter.step(COFFEE_METER_GAP, now);
        }
        const bool pressed = (i % 11113) < 1100;
        const bool pump = (i % 7017) >= 222;
        assert(original::observe_steam_button(&old, pressed, now) ==
               meter.step(COFFEE_METER_BUTTON, now, pressed));
        assert(original::observe_lcc_pump_command(&old, pump, now) ==
               meter.step(COFFEE_METER_PUMP, now, pump));
        original::heater_add(&old, now, (i & 7) < 3);
        meter.step(COFFEE_METER_HEATER, now, (i & 7) < 3);
        if (i % 17) continue;
        if (i % 16384 < 5000) old.last_frame_us = now;
        old.temperature_c = (i % 2500) * 0.125f - 35.0f;
        original::publish(&old, now);
        meter.step(COFFEE_METER_SETTLE, now);
        meter.sample(now, old.last_frame_us, old.temperature_c, original::kFreshMs);
        const auto &v = meter.view();
        assert(v.heater_count == old.heater_count && v.heater_percent == old.heater_on * 100 / old.heater_count);
        assert(v.steam_mode == old.steam_mode && v.steam_mode_on_us == old.steam_mode_on_us);
        assert(v.steam_mode_source == old.steam_mode_source && v.steam_pump_pending == old.steam_pump_pending);
        assert(v.graph_epoch == old.graph_epoch && v.graph_sequence == old.graph_sequence);
        assert(v.graph_count == old.graph_count && v.graph_at_us == old.graph_at_us);
        assert(!memcmp(old.graph, v.graph, sizeof v.graph));
        assert(!memcmp(old.heater_graph, v.heater_graph, sizeof v.heater_graph));
        assert(!memcmp(old.graph_timestamps_us, v.graph_timestamps_us, sizeof v.graph_timestamps_us));
    }
    puts("PASS 32768 thermistor codes and 100000 heater and steam observations");
}
