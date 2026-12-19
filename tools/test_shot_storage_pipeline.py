"""Exercise the production data-plane loss latch with the real SQLite store."""

from pathlib import Path
import json
import shutil
import shlex
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.test_machine_boot import replay_objects
from tools.test_network_stream import network_headers

from tools.stage_sqlite import stage
from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"
SQLITE_STAGE = Path(tempfile.gettempdir()) / "coffee-sqlite-3.54.1"


def extract(source, first, following):
    start = source.index(first)
    end = source.index(following, start)
    return source[start:end]


class ShotStoragePipelineTests(unittest.TestCase):
    def test_brew_pump_decision_component_reports_unavailable_pressure(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        witness = r'''
#include "brew_pump_decision.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    BrewPumpDecisionScratch scratch = {};
    coffee_pump_strength_init(&scratch.candidate);
    coffee_pump_strength_worker_available(&scratch.candidate, true, nullptr);
    coffee_pump_flow_learning_state_default(
        &scratch.candidate.flow_settings, &scratch.learning_prior);

    coffee_brew_runtime_snapshot_t snapshot = {};
    snapshot.input.now_us = 4150000U;
    snapshot.input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    snapshot.input.timer_known = 1U;
    snapshot.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snapshot.shot_live.start_monotonic_us = 4100000U;
    snapshot.shot_live.shot_scale_epoch = 1U;
    snapshot.shot_live.scale_flow_epoch = 1U;
    strcpy(snapshot.shot_live.shot_id, "bloom-failure");
    snapshot.pump_recipe.valid = 1U;
    snapshot.pump_recipe.pump_strength_percent = 75U;
    snapshot.pump_recipe.recipe_revision = 1U;
    snapshot.pump_recipe.target_output_g = 36.0f;
    snapshot.pump_recipe.target_time_s = 28.0f;
    snapshot.pump_recipe.preinfusion_enabled = 1U;
    snapshot.pump_recipe.preinfusion_start_percent = 26U;
    snapshot.pump_recipe.preinfusion_target_pressure_mbar = 3000U;
    snapshot.pump_recipe.bloom_duration_s = 0.5f;
    strcpy(snapshot.pump_recipe.shot_id, "bloom-failure");
    strcpy(snapshot.pump_recipe.recipe_id, "bloom-failure-recipe");
    snapshot.pump_measurements.captured_us = snapshot.input.now_us;
    snapshot.pump_measurements.pressure_received_us = 4000000U;
    snapshot.pump_measurements.filtered_pressure_mbar = 2500;

    coffee_brew_pump_decision_calculate(&scratch, &snapshot);
    const auto &result = scratch.result;

    assert(result.shot_started == 1U && result.flow_candidate_valid == 1U);
    assert(scratch.candidate.shot_active &&
           strcmp(scratch.candidate.shot_id, "bloom-failure") == 0);
    assert(scratch.candidate.preinfusion.phase == COFFEE_PREINFUSION_FAILED);
    assert(scratch.candidate.preinfusion.failure_reason ==
           COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE);
    assert(scratch.candidate.desired_percent == 0U);
    assert(result.preinfusion_changed == 1U &&
           result.preinfusion_owner_pump_enabled == 0U);
    assert(result.status.preinfusion.failure_reason ==
           COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE);
    puts("PASS direct brew decision preinfusion pressure failure");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(
                prefix="coffee-brew-decision-component-", dir="/tmp") as work:
            source_file = Path(work) / "brew_decision_component.cpp"
            executable = Path(work) / "brew_decision_component"
            source_file.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(source_file),
                str(NATIVE / "brew_pump_decision.cpp"), *rust_link_args(),
                "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run(
                [str(executable)], cwd=ROOT, text=True, capture_output=True,
                check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            self.assertIn(
                "PASS direct brew decision preinfusion pressure failure",
                completed.stdout)

    def test_preinfusion_cup_onset_waits_for_normal_brew_boundary(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        witness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "shot_recorder.h"
static coffee_shot_event_t emitted[64];
static uint8_t emitted_count;
static bool emit(void *, coffee_shot_event_t *event, uint32_t *loss) {
    *loss = 0;
    assert(emitted_count < 64);
    emitted[emitted_count++] = *event;
    return true;
}
static bool make_start(void *, uint64_t at, coffee_shot_start_t *start) {
    strcpy(start->id, "bloom-onset");
    strcpy(start->recipe_id, "latched-recipe");
    strcpy(start->runtime_id, "runtime-test");
    strcpy(start->firmware_revision, "firmware-test");
    strcpy(start->profile_revision, "profile-test");
    start->recipe_revision = 3;
    start->metric_definition_revision = 1;
    start->start_monotonic_us = at;
    start->preinfusion_enabled = 1;
    return true;
}
static void scale(CoffeeShotRecorder *recorder, uint32_t sequence,
                  uint64_t at, int32_t weight) {
    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_SAMPLE;
    event.address_type = 1;
    event.address[5] = 7;
    event.generation = 1;
    event.scale_sequence = sequence;
    event.received_us = at;
    event.weight_cg = weight;
    event.filtered_weight_cg = weight;
    recorder->scale_event(event);
    recorder->advance_scale_watermark(at);
}
int main() {
    CoffeeShotRecorder recorder{};
    recorder.configure(emit, nullptr, make_start, nullptr);
    coffee_shot_scale_event_t selection = {};
    selection.kind = COFFEE_SHOT_SCALE_QUALITY;
    selection.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selection.count = 1;
    selection.address_type = 1;
    selection.address[5] = 7;
    selection.received_us = 50000;
    recorder.scale_event(selection);
    selection.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    selection.received_us = 60000;
    recorder.scale_event(selection);
    scale(&recorder, 1, 200000, 0);
    scale(&recorder, 2, 325000, 0);
    scale(&recorder, 3, 450000, 0);
    scale(&recorder, 4, 575000, 0);
    scale(&recorder, 5, 700000, 0);
    recorder.qualified_cycle(800000, 90.0f, 0.0f, false);
    recorder.qualified_cycle(900000, 90.0f, 0.0f, true);
    assert(emitted_count >= 1 && emitted[0].type == COFFEE_SHOT_EVENT_START &&
           emitted[0].start.preinfusion_enabled == 1);

    scale(&recorder, 6, 1100000, 35);
    scale(&recorder, 7, 1250000, 40);
    scale(&recorder, 8, 1500000, 45);
    coffee_shot_live_summary_t summary = {};
    recorder.live_summary(&summary);
    assert(!summary.has_cup_onset && summary.has_last_weight_delta &&
           summary.last_weight_delta_cg == 45);

    coffee_shot_preinfusion_t phase = {};
    phase.has_bloom_start_us = 1;
    phase.bloom_start_us = 1000000;
    phase.has_bloom_end_us = 1;
    phase.bloom_end_us = 1900000;
    phase.has_normal_brew_start_us = 1;
    phase.normal_brew_start_us = 1900000;
    recorder.preinfusion_update(phase);
    scale(&recorder, 9, 2000000, 48);
    scale(&recorder, 10, 2200000, 50);
    recorder.live_summary(&summary);
    assert(summary.has_cup_onset);
    assert(summary.cup_onset_us == 1900000 &&
           summary.cup_onset_us >= phase.normal_brew_start_us);
    assert(summary.has_last_weight_delta &&
           summary.last_weight_delta_cg == 50);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-bloom-onset-",
                                         dir="/tmp") as work:
            work = Path(work)
            source_file = work / "bloom-onset.cpp"
            executable = work / "bloom-onset"
            source_file.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-I", str(ROOT / "tools/native_transport"), str(source_file),
                str(NATIVE / "shot_recorder.cpp"), *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                                       capture_output=True, timeout=30)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
    def test_real_telemetry_gicar_egress_edges_close_and_restart_shots(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        cleaning_reset = extract(source, "void telemetry_cleaning_qualification_advance(",
                                 "void reset_steam_mode_after_gap(")
        steam_button = extract(source, "bool observe_steam_button(",
                               "bool observe_lcc_pump_command(")
        publish = extract(source, "void heater_prune(", 'extern "C" void coffee_cycle_thermal(')
        publish += "\nstatic void sample_shot_thermal_context("
        publish += "TelemetryState *, uint64_t, float) {}\n"
        publish += extract(source, "void publish_machine_snapshot(",
                           "void publish_telemetry_snapshot(")
        publish += extract(source, "void publish_telemetry_snapshot(",
                           "void publish_telemetry(")
        publish += extract(source, "void publish_telemetry(",
                           "bool parse_gicar(")
        stale_gap = extract(source, "bool begin_stale_gap(",
                            "void reset_machine_activity_after_gap(")
        boundary = extract(source, "void telemetry_stop_input_boundary(",
                           "void telemetry_sync_stop_input_run(")
        sync_readiness = extract(source,
            "static void telemetry_sync_scale_readiness(",
            "\nvoid telemetry_stop_input_boundary(")
        process = extract(source, "void process_telemetry_record(",
                          "void process_telemetry_input(")
        harness = r'''
#include "shot_recorder.h"
#include "builtin_protocol.h"
#include "data_plane.h"
#include "brew_observations.hpp"
#include "coffee_ble.h"
#include "brew_safety.h"
#include "pump_strength_state.hpp"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <climits>
#include <string.h>

struct TelemetryBrewLifecycleInput {
    uint8_t kind;
    uint8_t terminal_status;
    uint8_t thermal_close_reason;
    uint8_t reserved;
    uint64_t at_us;
};

static int s_lock;
static constexpr uint32_t kFreshMs = 5000;
static coffee_machine_snapshot_t s_snapshot = {};
static BrewObservationOwner s_brew_observations = {};
[[maybe_unused]] static PumpOwner s_pump;
static coffee_ble_output_stop_snapshot_t g_ble_scale_snapshot = {};
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    *snapshot = g_ble_scale_snapshot;
    return true;
}
struct TestMachineEventRing { uint32_t sequence; uint32_t lost; };
static TestMachineEventRing *s_machine_event_ring = nullptr;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
''' + extract(source, "struct TemperatureDisplayProfile {", "struct TelemetryState {") + r'''
static bool begin_stale_gap(struct TelemetryState *, uint64_t);
static void reset_machine_activity_after_gap(struct TelemetryState *);
static uint64_t now_us();

static inline void machine_event_push_frame(const uint8_t *, uint8_t, uint64_t,
                                             const coffee_capture_record_t *) {}

struct TelemetryState {
    CoffeeMeter meter;
    CoffeeFrames frames;
    const coffee_capture_record_t *capture_record;
    CoffeeShotRecorder shot_recorder{};
    coffee_brew_input_t brew_input;
    CoffeeCycle cycle{};
};

static void reset_steam_mode_after_gap(TelemetryState *, uint64_t) {}
''' + stale_gap + r'''
static void reset_machine_activity_after_gap(TelemetryState *) {}
static unsigned pump_wakes;
static unsigned prime_cancels;
static void pump_strength_notify_worker() { ++pump_wakes; }
static void coffee_uart_startup_prime_cancel() { ++prime_cancels; }

''' + (cleaning_reset + publish +
    steam_button) + r'''
#include "data_plane_gicar_parser.inc.hpp"
#include "data_plane_telemetry_cleaning_edges.inc.hpp"
#include "data_plane_gicar_egress.inc.hpp"
''' + sync_readiness + boundary + r'''
static uint64_t current_now_us;
static uint64_t now_us() { return current_now_us; }
static void telemetry_mark_stop_input_gap(TelemetryState *, uint64_t) {}
static void feed_lcc(TelemetryState *, const uint8_t *, size_t, uint64_t) {}
''' + process + r'''
struct Events {
    coffee_shot_event_t items[32];
    uint8_t count;
    uint8_t next;
};
static bool emit(void *context, coffee_shot_event_t *event, uint32_t *loss) {
    Events *events = static_cast<Events *>(context);
    *loss = 0;
    events->items[events->count++] = *event;
    return true;
}
static bool make_start(void *context, uint64_t at, coffee_shot_start_t *start) {
    Events *events = static_cast<Events *>(context);
    snprintf(start->id, sizeof(start->id), "gicar-shot-%u", ++events->next);
    snprintf(start->recipe_id, sizeof(start->recipe_id), "unspecified");
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-gicar");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "fw-gicar");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile-gicar");
    start->recipe_revision = 1;
    start->metric_definition_revision = 1;
    start->start_monotonic_us = at;
    return true;
}
static void frame(uint8_t pressed, uint64_t at, uint8_t bytes[18],
                  bool hot_water = false, bool steam = false) {
    memset(bytes, 0, 18);
    bytes[0] = 0x81;
    bytes[8] = 2;
    bytes[9] = 64;
    bytes[10] = 127;
    bytes[1] = (pressed ? 0x08 : 0) | (steam ? 0x10 : 0) |
        (hot_water ? 0x20 : 0);
    unsigned sum = 0;
    for (size_t i = 0; i < 17; ++i) sum += bytes[i];
    bytes[17] = static_cast<uint8_t>(sum & 0x7fU);
    (void)at;
}
static uint32_t next_capture_sequence;
static void accept_mirrored_chunk(TelemetryState *state, const uint8_t *bytes,
                                  size_t length, uint64_t at,
                                  uint64_t tx_at) {
    coffee_capture_record_t record = {};
    record.sequence = ++next_capture_sequence;
    record.direction = COFFEE_DIR_GICAR_TO_LCC;
    record.origin = COFFEE_ORIGIN_MIRRORED;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = static_cast<uint16_t>(length);
    record.tx_fifo_enqueued = static_cast<uint16_t>(length);
    record.rx_read_us = at;
    record.tx_fifo_enqueued_us = tx_at;
    record.timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE;
    memcpy(record.bytes, bytes, length);
    process_telemetry_record(state, record);
}
static void accept(TelemetryState *state, bool pressed, uint64_t at) {
    uint8_t bytes[18];
    frame(pressed ? 1 : 0, at, bytes);
    accept_mirrored_chunk(state, bytes, sizeof(bytes), at, at + 100);
}
static void accept_buttons(TelemetryState *state, bool brew, bool hot_water,
                           uint64_t at) {
    uint8_t bytes[18];
    frame(brew ? 1 : 0, at, bytes, hot_water);
    accept_mirrored_chunk(state, bytes, sizeof(bytes), at, at + 100);
}
static void accept_steam_button(TelemetryState *state, bool pressed,
                                uint64_t at) {
    uint8_t bytes[18];
    frame(false, at, bytes, false, pressed);
    accept_mirrored_chunk(state, bytes, sizeof(bytes), at, at + 100);
}
static void accept_patched_bytes(TelemetryState *state,
                                 const uint8_t original[18],
                                 const uint8_t output[18], uint64_t at,
                                 uint8_t flags = COFFEE_CAPTURE_COMPLETE,
                                 uint16_t enqueued = 18,
                                 bool tx_measured = true) {
    coffee_capture_record_t record = {};
    record.sequence = ++next_capture_sequence;
    record.direction = COFFEE_DIR_GICAR_TO_LCC;
    // The capture JSON labels patched control frames as mirrored; record_type
    // and output_bytes still identify the effective GICAR egress.
    record.origin = COFFEE_ORIGIN_MIRRORED;
    record.flags = flags;
    record.length = 18;
    record.tx_fifo_enqueued = enqueued;
    record.rx_read_us = at;
    record.tx_fifo_enqueued_us = tx_measured ? at + 100 : 0;
    record.timing_flags = COFFEE_TIMING_RX |
        (tx_measured ? COFFEE_TIMING_TX_ENQUEUE : 0);
    record.record_type = 1;
    record.control_action = 1;
    record.output_length = 18;
    memcpy(record.bytes, original, 18);
    memcpy(record.output_bytes, output, 18);
    process_telemetry_record(state, record);
}
static void accept_patched(TelemetryState *state, bool original_pressed,
                           bool output_pressed, uint64_t at,
                           uint8_t flags = COFFEE_CAPTURE_COMPLETE,
                           uint16_t enqueued = 18,
                           bool tx_measured = true) {
    uint8_t original[18];
    uint8_t output[18];
    frame(original_pressed ? 1 : 0, at, original);
    frame(output_pressed ? 1 : 0, at, output);
    accept_patched_bytes(state, original, output, at, flags, enqueued,
                         tx_measured);
}
static void accept_generated(TelemetryState *state, bool pressed, uint64_t at) {
    uint8_t bytes[18];
    frame(pressed ? 1 : 0, at, bytes);
    coffee_capture_record_t record = {};
    record.sequence = ++next_capture_sequence;
    record.direction = COFFEE_DIR_GICAR_TO_LCC;
    record.origin = COFFEE_ORIGIN_GENERATED;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = sizeof(bytes);
    record.tx_fifo_enqueued = sizeof(bytes);
    record.tx_fifo_enqueued_us = at + 100;
    record.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
    memcpy(record.bytes, bytes, sizeof(bytes));
    process_telemetry_record(state, record);
}
static void accept_injected(TelemetryState *state, bool pressed, uint64_t at) {
    uint8_t bytes[18];
    frame(pressed ? 1 : 0, at, bytes);
    coffee_capture_record_t record = {};
    record.sequence = ++next_capture_sequence;
    record.direction = COFFEE_DIR_GICAR_TO_LCC;
    record.origin = COFFEE_ORIGIN_GENERATED;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = sizeof(bytes);
    record.tx_fifo_enqueued = sizeof(bytes);
    record.tx_fifo_enqueued_us = at + 100;
    record.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
    record.record_type = 2;
    record.output_length = sizeof(bytes);
    memcpy(record.bytes, bytes, sizeof(bytes));
    memcpy(record.output_bytes, bytes, sizeof(bytes));
    process_telemetry_record(state, record);
}
int main() {
    assert(coffee_target_profile(96.0f, false, nullptr));
    TelemetryState state = {};
    Events events = {};
    state.shot_recorder.configure(emit, &events, make_start, &events);
    accept(&state, false, 1000000);
    publish_telemetry(&state, 1000100);
    // ADC 704 is 101.12194 C before the ten-degree offset.
    assert(fabsf(s_snapshot.temperature_c - 91.12194f) < 0.0001f &&
           s_snapshot.timer_state == COFFEE_MACHINE_TIMER_WARMING);
    assert(coffee_target_profile(93.0f, false, nullptr));
    publish_telemetry(&state, 1000200);
    assert(s_snapshot.timer_state == COFFEE_MACHINE_TIMER_READY);
    assert(coffee_target_profile(88.0f, false, nullptr));
    publish_telemetry(&state, 1000300);
    assert(s_snapshot.timer_state == COFFEE_MACHINE_TIMER_COOLING);
    assert(coffee_target_profile(96.0f, false, nullptr));
    uint8_t split_start[18];
    frame(1, 2000000, split_start);
    accept_mirrored_chunk(&state, split_start, 7, 2000000, 2000100);
    assert(events.count == 0 && state.shot_recorder.active() == false);
    accept_mirrored_chunk(&state, split_start + 7, 11, 2000000, 2000100);
    assert(events.count == 1 && events.items[0].type == COFFEE_SHOT_EVENT_START);
    publish_telemetry(&state, 2000200);
    coffee_brew_runtime_snapshot_t published = {};
    s_brew_observations.copy_runtime_projection_locked(coffee_data_plane_status_t{}, &published);
    assert(published.machine_powered_at_us == state.cycle->powered_at_us);
    assert(s_snapshot.timer_state == 3 && s_snapshot.timer_seconds == 0 &&
           state.brew_input.timer_state == 3);
    accept(&state, false, 3000000);
    assert(state.shot_recorder.active());
    assert(events.count == 1);
    accept(&state, false, 4000000);
    accept(&state, false, 5000000);
    assert(events.count == 1 && state.shot_recorder.active());
    accept(&state, false, 6000000);
    assert(events.count == 2 && events.items[1].type == COFFEE_SHOT_EVENT_SAMPLE);
    assert(events.items[1].cycle_count == 5);
    accept(&state, false, 7000000);
    assert(state.shot_recorder.active());
    accept_patched(&state, false, true, 8000000);
    assert(state.brew_input.brew_button == 0);
    assert(state.brew_input.brew_rise_rx_us == 2000000);
    assert(state.cycle->shot_started_us == 0);
    assert(!state.shot_recorder.active());
    assert(events.count == 4);
    assert(events.items[2].type == COFFEE_SHOT_EVENT_SAMPLE);
    assert(events.items[2].cycle_count == 2);
    assert(events.items[3].type == COFFEE_SHOT_EVENT_TERMINAL);
    assert(events.items[3].terminal_status == COFFEE_SHOT_COMPLETE);
    assert(state.cycle->last_shot_ms == 6000);
    accept(&state, false, 9000000);
    accept(&state, true, 10000000);
    assert(events.count == 5 && events.items[4].type == COFFEE_SHOT_EVENT_START);
    assert(state.brew_input.brew_button == 1);
    assert(state.brew_input.brew_rise_rx_us == 10000000);
    accept(&state, false, 11000000);
    accept(&state, false, 12000000);
    accept(&state, false, 13000000);
    accept(&state, false, 14000000);
    accept(&state, false, 15000000);
    accept(&state, true, 16000000);
    assert(!state.shot_recorder.active());
    assert(events.count == 8 && events.items[7].type == COFFEE_SHOT_EVENT_TERMINAL);
    assert(events.items[7].terminal_status == COFFEE_SHOT_COMPLETE);
    assert(strcmp(events.items[0].start.id, events.items[4].start.id) != 0);
    uint8_t complete_terminals = 0;
    for (uint8_t i = 0; i < events.count; ++i)
        if (events.items[i].type == COFFEE_SHOT_EVENT_TERMINAL &&
            events.items[i].terminal_status == COFFEE_SHOT_COMPLETE)
            ++complete_terminals;
    assert(complete_terminals == 2);

    TelemetryState thermal_modes = {};
    Events thermal_mode_events = {};
    thermal_modes.shot_recorder.configure(emit, &thermal_mode_events,
        make_start, &thermal_mode_events);
    auto complete_recovery = [&thermal_modes](uint64_t request_us,
            uint64_t start_us, uint64_t stop_us) {
        thermal_modes.shot_recorder.native_request(request_us);
        thermal_modes.shot_recorder.native_admission(request_us + 1000000ULL);
        thermal_modes.shot_recorder.native_start(start_us);
        accept_buttons(&thermal_modes, false, false, start_us + 2500000ULL);
        thermal_modes.shot_recorder.native_stop(stop_us,
            COFFEE_SHOT_COMPLETE);
        return thermal_modes.shot_recorder.thermal_recovery_active();
    };
    accept_steam_button(&thermal_modes, false, 1000000ULL);
    assert(complete_recovery(2000000ULL, 3250000ULL, 9250000ULL));
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true);
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 50, true, 0, nullptr);
    assert(coffee_pump_strength_select_recipe(&s_pump.state, "espresso", 1, 72));
    assert(coffee_pump_strength_override(&s_pump.state, 61, nullptr,
        s_pump.state.idle_generation));
    assert(coffee_pump_strength_record_set_ack(&s_pump.state, 61));
    const auto old_idle_generation = s_pump.state.idle_generation;
    const auto wakes_before_steam = pump_wakes;
    const auto cancels_before_steam = prime_cancels;
    accept_steam_button(&thermal_modes, false, 9300000ULL);
    accept_steam_button(&thermal_modes, true, 9500000ULL);
    publish_telemetry(&thermal_modes, 9500100ULL);
    uint8_t target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    assert(s_snapshot.steam_mode && pump_wakes == wakes_before_steam + 1 &&
        prime_cancels == cancels_before_steam + 1);
    assert(coffee_pump_strength_target_snapshot(&s_pump.state, &target,
        &shot_active, shot_id) && target == 100 && !shot_active);
    assert(!s_pump.state.idle_request_valid &&
        s_pump.state.idle_generation != old_idle_generation);
    assert(coffee_pump_strength_record_set_ack(&s_pump.state, 100));
    assert(!coffee_pump_strength_override(&s_pump.state, 45, nullptr,
        s_pump.state.idle_generation));
    assert(thermal_mode_events.count >= 3 &&
        thermal_mode_events.items[thermal_mode_events.count - 1U].type ==
            COFFEE_SHOT_EVENT_THERMAL &&
        thermal_mode_events.items[thermal_mode_events.count - 1U].thermal.phase ==
            COFFEE_SHOT_THERMAL_CLOSE &&
        thermal_mode_events.items[thermal_mode_events.count - 1U].thermal.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_STEAM);
    const uint8_t after_steam_close = thermal_mode_events.count;
    accept_steam_button(&thermal_modes, false, 9600000ULL);
    publish_telemetry(&thermal_modes, 9600100ULL);
    assert(thermal_mode_events.count == after_steam_close);
    coffee_shot_thermal_observation_t after_steam_sample = {};
    after_steam_sample.at_us = 9700000ULL;
    thermal_modes.shot_recorder.thermal_observation(after_steam_sample);
    assert(thermal_mode_events.count == after_steam_close);
    accept_steam_button(&thermal_modes, true, 9800000ULL);
    publish_telemetry(&thermal_modes, 9800100ULL);
    assert(!s_snapshot.steam_mode && pump_wakes == wakes_before_steam + 1 &&
        s_pump.state.desired_percent == 100);
    assert(!coffee_pump_strength_override(&s_pump.state, 45, nullptr,
        old_idle_generation));
    assert(coffee_pump_strength_begin_shot(&s_pump.state, "next-shot",
        "espresso", 1, 72) && s_pump.state.desired_percent == 72);
    coffee_pump_strength_end_shot(&s_pump.state, "next-shot");

    accept_buttons(&thermal_modes, false, false, 9700000ULL);
    assert(complete_recovery(10000000ULL, 11250000ULL, 17250000ULL));
    accept_buttons(&thermal_modes, false, false, 17270000ULL);
    accept_buttons(&thermal_modes, false, true, 17300000ULL);
    assert(thermal_mode_events.count > after_steam_close &&
        thermal_mode_events.items[thermal_mode_events.count - 1U].type ==
            COFFEE_SHOT_EVENT_THERMAL &&
        thermal_mode_events.items[thermal_mode_events.count - 1U].thermal.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_WATER);
    const uint8_t after_water_close = thermal_mode_events.count;
    coffee_shot_thermal_observation_t after_water_sample = {};
    after_water_sample.at_us = 17350000ULL;
    thermal_modes.shot_recorder.thermal_observation(after_water_sample);
    assert(thermal_mode_events.count == after_water_close);

    accept_buttons(&thermal_modes, false, false, 17400000ULL);
    assert(complete_recovery(18000000ULL, 19250000ULL, 25250000ULL));
    accept_buttons(&thermal_modes, false, false, 25300000ULL);
    accept_buttons(&thermal_modes, true, false, 25400000ULL);
    accept_buttons(&thermal_modes, true, true, 25500000ULL);
    assert(thermal_mode_events.items[thermal_mode_events.count - 1U].type ==
            COFFEE_SHOT_EVENT_THERMAL &&
        thermal_mode_events.items[thermal_mode_events.count - 1U].thermal.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_CLEANING &&
        thermal_modes.cycle->cleaning.active);
    const uint8_t after_cleaning_close = thermal_mode_events.count;
    coffee_shot_thermal_observation_t after_cleaning_sample = {};
    after_cleaning_sample.at_us = 25600000ULL;
    thermal_modes.shot_recorder.thermal_observation(after_cleaning_sample);
    assert(thermal_mode_events.count == after_cleaning_close);

    TelemetryState power_gap = {};
    Events power_gap_events = {};
    power_gap.shot_recorder.configure(emit, &power_gap_events, make_start,
                                      &power_gap_events);
    power_gap.shot_recorder.native_request(40000000ULL);
    power_gap.shot_recorder.native_admission(41000000ULL);
    power_gap.shot_recorder.native_start(41250000ULL);
    power_gap.shot_recorder.native_stop(47250000ULL, COFFEE_SHOT_COMPLETE);
    accept_steam_button(&power_gap, false, 47300000ULL);
    accept_steam_button(&power_gap, false, 53000000ULL);  // Freshness expires.
    assert(power_gap_events.items[power_gap_events.count - 1U].type ==
            COFFEE_SHOT_EVENT_THERMAL &&
        power_gap_events.items[power_gap_events.count - 1U].thermal.phase ==
            COFFEE_SHOT_THERMAL_CLOSE &&
        power_gap_events.items[power_gap_events.count - 1U].thermal.close_reason ==
            COFFEE_SHOT_THERMAL_CLOSE_POWER_OR_TELEMETRY);
    const uint8_t after_power_close = power_gap_events.count;
    coffee_shot_thermal_observation_t after_power_sample = {};
    after_power_sample.at_us = 54000000ULL;
    power_gap.shot_recorder.thermal_observation(after_power_sample);
    assert(power_gap_events.count == after_power_close);

    TelemetryState cleaning = {};
    Events cleaning_events = {};
    cleaning.shot_recorder.configure(emit, &cleaning_events, make_start,
                                     &cleaning_events);
    accept_buttons(&cleaning, false, false, 1000000);
    accept_buttons(&cleaning, true, false, 2000000);
    assert(cleaning.cycle->shot_started_us == 2000100 &&
           cleaning_events.count == 1 &&
           cleaning_events.items[0].type == COFFEE_SHOT_EVENT_START &&
           cleaning.shot_recorder.active());
    accept_buttons(&cleaning, true, true, 2900000);
    assert(cleaning.cycle->cleaning.active && cleaning.cycle->shot_started_us == 0 &&
           !cleaning.shot_recorder.active() && cleaning_events.count == 2 &&
           cleaning_events.items[1].type == COFFEE_SHOT_EVENT_DISCARD &&
           strcmp(cleaning_events.items[1].start.id, "gicar-shot-1") == 0);
    cleaning.cycle.seed().cleaning.flushes_completed = 2;
    cleaning.cycle.seed().cleaning.flush_count_uncertain = 1;
    publish_telemetry(&cleaning, 2900200);
    assert(s_snapshot.timer_state == COFFEE_MACHINE_TIMER_CLEANING &&
           cleaning.brew_input.timer_state == COFFEE_MACHINE_TIMER_CLEANING);
    assert(s_snapshot.cleaning_flush_count == 2 &&
           s_snapshot.cleaning_flush_count_uncertain);
    cleaning.cycle.seed().cleaning.flush_count_uncertain = 0;
    cleaning.cycle.seed().cleaning.pump_level_known = 1;
    cleaning.cycle.seed().cleaning.previous_pump_on = 1;
    cleaning.cycle.seed().cleaning.last_original_lcc_rx_us = 2900000;
    cleaning.cycle.seed().last_frame_us = 3400201;
    publish_telemetry(&cleaning, 3400201);
    assert(cleaning.cycle->cleaning.active &&
           cleaning.cycle->cleaning.flushes_completed == 2 &&
           !cleaning.cycle->cleaning.pump_level_known &&
           cleaning.cycle->cleaning.flush_count_uncertain);
    assert(s_snapshot.cleaning_flush_count == 2 &&
           s_snapshot.cleaning_flush_count_uncertain);
    telemetry_gicar_egress_gap(&cleaning, 2950000);
    assert(cleaning.cycle->cleaning.active && cleaning_events.count == 2 &&
           strcmp(cleaning.brew_input.cleaning_shot_id,
                  "gicar-shot-1") == 0);
    current_now_us = 2950000;
    telemetry_stop_input_boundary(&cleaning, true, 8, 7, 2950000, 0);
    assert(cleaning.cycle->cleaning.active &&
           cleaning.cycle->run.run_generation == 8 &&
           cleaning.cycle->run.lifecycle_epoch == 7 &&
           strcmp(cleaning.brew_input.cleaning_shot_id,
                  "gicar-shot-1") == 0);
    accept_buttons(&cleaning, true, true, 2950000);
    assert(cleaning.cycle->cleaning.active && cleaning_events.count == 2);
    accept_buttons(&cleaning, false, false, 3000000);
    assert(cleaning.cycle->cleaning.active);
    assert(cleaning_events.count == 2);
    accept_generated(&cleaning, true, 3050000);
    assert(cleaning.cycle->cleaning.active && cleaning.cycle->shot_started_us == 0 &&
           cleaning_events.count == 2);
    accept_buttons(&cleaning, true, false, 3100000);
    assert(cleaning.cycle->cleaning.active && cleaning.cycle->shot_started_us == 0 &&
           !cleaning.shot_recorder.active() && cleaning_events.count == 2);

    TelemetryState hot_water_first = {};
    Events hot_water_events = {};
    hot_water_first.shot_recorder.configure(emit, &hot_water_events,
        make_start, &hot_water_events);
    accept_buttons(&hot_water_first, false, false, 1000000);
    accept_buttons(&hot_water_first, false, true, 2000000);
    accept_buttons(&hot_water_first, false, false, 2100000);
    accept_buttons(&hot_water_first, true, false, 2500000);
    assert(hot_water_first.cycle->cleaning.active &&
           hot_water_first.cycle->shot_started_us == 0 && hot_water_events.count == 0);

    TelemetryState simultaneous = {};
    Events simultaneous_events = {};
    simultaneous.shot_recorder.configure(emit, &simultaneous_events,
        make_start, &simultaneous_events);
    accept_buttons(&simultaneous, false, false, 1000000);
    accept_buttons(&simultaneous, true, true, 2000000);
    assert(simultaneous.cycle->cleaning.active &&
           simultaneous.cycle->shot_started_us == 0 && simultaneous_events.count == 0);

    TelemetryState exact_window = {};
    Events exact_events = {};
    exact_window.shot_recorder.configure(emit, &exact_events, make_start,
                                          &exact_events);
    accept_buttons(&exact_window, false, false, 1000000);
    accept_buttons(&exact_window, true, false, 2000000);
    accept_buttons(&exact_window, true, true, 3000000);
    assert(exact_window.cycle->cleaning.active && exact_window.cycle->shot_started_us == 0 &&
           exact_events.count == 2 &&
           exact_events.items[1].type == COFFEE_SHOT_EVENT_DISCARD);

    TelemetryState brew_released = {};
    Events brew_released_events = {};
    brew_released.shot_recorder.configure(emit, &brew_released_events,
        make_start, &brew_released_events);
    accept_buttons(&brew_released, false, false, 1000000);
    accept_buttons(&brew_released, true, false, 2000000);
    accept_buttons(&brew_released, false, false, 2100000);
    accept_buttons(&brew_released, false, true, 2200000);
    assert(!brew_released.cycle->cleaning.active &&
           brew_released.cycle->cleaning.brew_rise_us == 0);

    // Original button levels drive gesture resolution even when the forwarded
    // Brew bit is suppressed by the native button owner.
    TelemetryState native_buttons = {};
    accept_patched(&native_buttons, false, false, 1000000);
    accept_patched(&native_buttons, true, false, 1100000);
    assert(native_buttons.brew_input.brew_gesture == COFFEE_BREW_GESTURE_PENDING);
    accept_patched(&native_buttons, false, false, 1200000);
    assert(native_buttons.brew_input.brew_gesture == COFFEE_BREW_GESTURE_TAP &&
           native_buttons.brew_input.brew_rise_rx_us == 1100000 &&
           native_buttons.brew_input.brew_gesture_rx_us == 1200000);

    accept_patched(&native_buttons, true, false, 1300000);
    accept_patched(&native_buttons, true, false, 2299999);
    assert(native_buttons.brew_input.brew_gesture == COFFEE_BREW_GESTURE_PENDING);
    accept_patched(&native_buttons, true, false, 2300000);
    assert(native_buttons.brew_input.brew_gesture == COFFEE_BREW_GESTURE_FLUSH);
    accept_patched(&native_buttons, false, false, 2400000);
    assert(native_buttons.brew_input.brew_gesture == COFFEE_BREW_GESTURE_NONE);

    accept_patched(&native_buttons, true, false, 2500000);
    uint8_t chord_original[18], chord_output[18];
    frame(true, 3500000, chord_original, true);
    frame(false, 3500000, chord_output, true);
    accept_patched_bytes(&native_buttons, chord_original, chord_output, 3500000);
    assert(native_buttons.brew_input.timer_state == COFFEE_MACHINE_TIMER_CLEANING &&
           native_buttons.brew_input.brew_gesture == COFFEE_BREW_GESTURE_NONE &&
           native_buttons.cycle->shot_started_us == 0);

    TelemetryState stop_then_water = {};
    Events stop_then_water_events = {};
    stop_then_water.shot_recorder.configure(emit, &stop_then_water_events,
        make_start, &stop_then_water_events);
    accept_buttons(&stop_then_water, false, false, 1000000);
    accept_buttons(&stop_then_water, true, false, 2000000);
    accept_buttons(&stop_then_water, false, false, 2100000);
    accept_buttons(&stop_then_water, true, false, 2200000);
    accept_buttons(&stop_then_water, false, true, 2300000);
    assert(!stop_then_water.cycle->cleaning.active &&
           stop_then_water.cycle->shot_started_us == 0 &&
           !stop_then_water.shot_recorder.active());
    for (uint8_t i = 0; i < stop_then_water_events.count; ++i)
        assert(stop_then_water_events.items[i].type !=
               COFFEE_SHOT_EVENT_DISCARD);

    TelemetryState released_hot_water_first = {};
    Events released_hot_water_events = {};
    released_hot_water_first.shot_recorder.configure(emit,
        &released_hot_water_events, make_start, &released_hot_water_events);
    accept_buttons(&released_hot_water_first, false, false, 1000000);
    accept_buttons(&released_hot_water_first, false, true, 2000000);
    accept_buttons(&released_hot_water_first, false, false, 2100000);
    accept_buttons(&released_hot_water_first, true, false, 3000001);
    assert(!released_hot_water_first.cycle->cleaning.active &&
           released_hot_water_first.cycle->shot_started_us == 3000101 &&
           released_hot_water_events.count == 1 &&
           released_hot_water_events.items[0].type ==
               COFFEE_SHOT_EVENT_START);

    const uint8_t failed_flags[] = {
        COFFEE_CAPTURE_PARTIAL, COFFEE_CAPTURE_TX_ERROR,
        COFFEE_CAPTURE_TX_STALLED, COFFEE_CAPTURE_CANCELLED,
        COFFEE_CAPTURE_COMPLETE,
    };
    for (size_t failure = 0; failure < sizeof(failed_flags); ++failure) {
        TelemetryState uncertain = {};
        Events uncertain_events = {};
        uncertain.shot_recorder.configure(emit, &uncertain_events,
                                          make_start, &uncertain_events);
        const uint64_t base = 20000000 + failure * 20000000;
        accept(&uncertain, false, base);
        accept(&uncertain, true, base + 1000000);
        accept(&uncertain, false, base + 2000000);
        const uint32_t gap_before =
            uncertain.brew_input.telemetry_gap_generation;
        const uint16_t enqueued = failure == 0 ? 9 :
            failure == 4 ? 18 : 0;
        const bool tx_measured = failure != 4;
        accept_patched(&uncertain, false, true, base + 4000000,
                       failed_flags[failure], enqueued, tx_measured);
        assert(uncertain.brew_input.brew_button == 0);
        assert(uncertain.brew_input.telemetry_gap_generation > gap_before);
        assert(uncertain.cycle->shot_started_us == 0 && uncertain.cycle->brew_active == -1);
        assert(!uncertain.shot_recorder.active());
        assert(uncertain_events.items[uncertain_events.count - 1].type ==
               COFFEE_SHOT_EVENT_TERMINAL);
        assert(uncertain_events.items[uncertain_events.count - 1].terminal_status ==
               COFFEE_SHOT_INTERRUPTED);
        for (uint8_t i = 0; i < uncertain_events.count; ++i)
            assert(uncertain_events.items[i].type != COFFEE_SHOT_EVENT_TERMINAL ||
                   uncertain_events.items[i].terminal_status != COFFEE_SHOT_COMPLETE);

        accept(&uncertain, false, base + 5000000);
        accept(&uncertain, true, base + 6000000);
        assert(uncertain_events.items[uncertain_events.count - 1].type ==
               COFFEE_SHOT_EVENT_START);
        accept(&uncertain, false, base + 7000000);
        accept(&uncertain, false, base + 8000000);
        accept(&uncertain, false, base + 9000000);
        accept(&uncertain, false, base + 10000000);
        accept(&uncertain, false, base + 11000000);
        accept(&uncertain, true, base + 12000000);
        assert(!uncertain.shot_recorder.active());
        assert(uncertain_events.items[uncertain_events.count - 1].type ==
               COFFEE_SHOT_EVENT_TERMINAL);
        assert(uncertain_events.items[uncertain_events.count - 1].terminal_status ==
               COFFEE_SHOT_COMPLETE);
    }

    TelemetryState malformed = {};
    Events malformed_events = {};
    malformed.shot_recorder.configure(emit, &malformed_events,
                                      make_start, &malformed_events);
    accept(&malformed, false, 120000000);
    accept(&malformed, true, 121000000);
    accept(&malformed, false, 122000000);
    uint8_t original[18];
    uint8_t bad_output[18];
    frame(0, 128000000, original);
    frame(1, 128000000, bad_output);
    bad_output[17] ^= 1;
    const uint32_t malformed_gap_before =
        malformed.brew_input.telemetry_gap_generation;
    accept_patched_bytes(&malformed, original, bad_output, 128000000);
    assert(malformed.brew_input.brew_button == 0);
    assert(malformed.brew_input.telemetry_gap_generation >
           malformed_gap_before);
    assert(malformed.cycle->shot_started_us == 0 && malformed.cycle->brew_active == -1);
    assert(!malformed.shot_recorder.active());
    assert(malformed_events.items[malformed_events.count - 1].type ==
           COFFEE_SHOT_EVENT_TERMINAL);
    assert(malformed_events.items[malformed_events.count - 1].terminal_status ==
           COFFEE_SHOT_INTERRUPTED);

    TelemetryState generated = {};
    Events generated_events = {};
    generated.shot_recorder.configure(emit, &generated_events,
                                      make_start, &generated_events);
    accept(&generated, false, 140000000);
    accept_generated(&generated, true, 141000000);
    accept_injected(&generated, false, 142000000);
    accept_injected(&generated, false, 143000000);
    // Generated output does not refresh physical-input freshness.
    accept(&generated, false, 144000000);
    accept_injected(&generated, false, 144000000);
    accept_injected(&generated, false, 145000000);
    accept_injected(&generated, false, 146000000);
    accept_injected(&generated, true, 147000000);
    assert(!generated.shot_recorder.active());
    assert(generated.cycle->shot_started_us == 0 && generated.cycle->last_shot_ms == 6000);
    assert(generated.brew_input.brew_button == 0 &&
           generated.brew_input.brew_rise_rx_us == 0);
    assert(generated_events.items[0].type == COFFEE_SHOT_EVENT_START);
    assert(generated_events.items[generated_events.count - 1].type ==
           COFFEE_SHOT_EVENT_TERMINAL);
    assert(generated_events.items[generated_events.count - 1].terminal_status ==
           COFFEE_SHOT_COMPLETE);

    // A pressure quality event newer than the last machine cycle remains
    // queued until stale-shot finalization advances the recorder watermark.
    // Exercise the production publication -> stale gap -> pressure flush seam.
    TelemetryState stale = {};
    Events stale_events = {};
    stale.shot_recorder.configure(emit, &stale_events, make_start, &stale_events);
    stale.shot_recorder.qualified_cycle(1000000000, 90.0f, 0.0f, false);
    stale.shot_recorder.qualified_cycle(1001000000, 90.0f, 0.0f, true);
    stale.cycle.seed().last_frame_us = 1001000000;
    coffee_pressure_event_t pressure_loss = {};
    pressure_loss.kind = COFFEE_PRESSURE_EVENT_QUALITY;
    pressure_loss.reason = COFFEE_PRESSURE_REASON_INGRESS_LOSS;
    pressure_loss.quality_flags = COFFEE_PRESSURE_QUALITY_INGRESS_LOSS;
    pressure_loss.received_us = 1002000000;
    pressure_loss.loss_first_us = 1002000000;
    pressure_loss.loss_last_us = 1003000000;
    pressure_loss.count = 2;
    stale.shot_recorder.pressure_event(pressure_loss);
    assert(stale.shot_recorder.backlog().pressure_depth == 1);
    publish_telemetry(&stale, 1007000001);
    assert(!stale.shot_recorder.active() && stale.cycle->stale_gap_active);
    assert(stale.shot_recorder.backlog().pressure_depth == 0);
    assert(stale_events.count == 4);
    assert(stale_events.items[2].type == COFFEE_SHOT_EVENT_PRESSURE);
    assert(stale_events.items[2].pressure.count == 2);
    assert(stale_events.items[3].type == COFFEE_SHOT_EVENT_TERMINAL);
    assert(stale_events.items[3].terminal_status == COFFEE_SHOT_INTERRUPTED);
    assert(s_snapshot.sample_age_ms == 6000);
    puts("PASS production telemetry effective GICAR lifecycle");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-shot-gicar-",
                                         dir="/tmp") as work:
            work = Path(work)
            source_file = work / "test-shot-gicar.cpp"
            executable = work / "test-shot-gicar"
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-I", str(ROOT / "tools/native_transport"), str(source_file),
                str(NATIVE / "shot_recorder.cpp"), *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS production telemetry effective", result.stdout)

    def test_scale_input_handoff_and_loss_use_production_telemetry_owner(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        input_start = source.index("enum TelemetryInputKind : uint8_t {")
        input_end = source.index("\nQueueHandle_t s_telemetry_queue", input_start)
        input_types = source[input_start:input_end]
        submit = '#include "sensor_ingress.hpp"'
        dispatch = extract_function(source, "void process_telemetry_input(")
        loss = extract(source, "void telemetry_apply_scale_drops(",
                       "void telemetry_advance_scale_watermark_if_drained(")
        watermark = extract(source,
            "void telemetry_advance_scale_watermark_if_drained(",
            "void publish_shot_live_status(")
        sync_readiness = extract(source,
            "static void telemetry_sync_scale_readiness(",
            "\nvoid telemetry_stop_input_boundary(")
        boundary = extract(source, "void telemetry_stop_input_boundary(",
                           "void telemetry_sync_stop_input_run(")
        witness = r'''
#include "recipe_book.h"
#include "coffee_ble.h"
#include "shot_recorder.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef int BaseType_t;
typedef int portMUX_TYPE;
static const BaseType_t pdTRUE = 1;
static portMUX_TYPE s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static uint64_t g_now_us = 400;
static uint64_t now_us() { return g_now_us; }
static coffee_ble_output_stop_snapshot_t g_ble_scale_snapshot = {};
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    *snapshot = g_ble_scale_snapshot;
    return true;
}
static unsigned scale_wakes;
static bool sensor_locked;
extern "C" void coffee_slot_lock(bool enter) {
    assert(sensor_locked != enter);
    sensor_locked = enter;
}
void coffee_data_plane_control_owner_wake_for_scale(void) {
    assert(!sensor_locked);
    ++scale_wakes;
}
static coffee_data_plane_status_t counters() {
    coffee_data_plane_status_t out = {};
    coffee_telemetry_snapshot_locked(&out);
    return out;
}
''' + input_types + r'''
struct FakeTelemetryQueue {
    TelemetryInput items[128];
    uint32_t count;
    uint32_t capacity;
};
typedef FakeTelemetryQueue *QueueHandle_t;
static QueueHandle_t s_telemetry_queue;
static void (*on_send)(FakeTelemetryQueue &);
static BaseType_t xQueueSend(QueueHandle_t queue, const void *item, uint32_t) {
    assert(!sensor_locked);
    if (queue == nullptr || queue->count >= queue->capacity) return 0;
    queue->items[queue->count++] = *static_cast<const TelemetryInput *>(item);
    if (on_send) on_send(*queue);
    return pdTRUE;
}
static uint32_t uxQueueMessagesWaiting(QueueHandle_t queue) {
    return queue == nullptr ? 0 : queue->count;
}
struct TelemetryState {
    CoffeeMeter meter;
    CoffeeFrames frames;
    CoffeeShotRecorder shot_recorder{};
    coffee_brew_input_t brew_input;
    CoffeeCycle cycle{};
};
static void process_telemetry_record(TelemetryState *, const coffee_capture_record_t &) {}
static void reset_steam_mode_after_gap(TelemetryState *, uint64_t) {}
static coffee_shot_event_t emitted[16];
static uint8_t emitted_count;
static bool emit(void *, coffee_shot_event_t *event, uint32_t *loss) {
    *loss = 0;
    assert(emitted_count < sizeof(emitted) / sizeof(*emitted));
    emitted[emitted_count++] = *event;
    return true;
}
static bool make_start(void *, uint64_t at, coffee_shot_start_t *start) {
    strcpy(start->id, "input-shot");
    strcpy(start->recipe_id, "unspecified");
    strcpy(start->runtime_id, "runtime-test");
    strcpy(start->firmware_revision, "fw-test");
    strcpy(start->profile_revision, "profile-test");
    start->recipe_revision = 1;
    start->metric_definition_revision = 1;
    start->start_monotonic_us = at;
    return true;
}
''' + submit + ("\nvoid process_brew_lifecycle_input("
    "TelemetryState *, const TelemetryBrewLifecycleInput &) {}\n" +
    sync_readiness + "\n" + boundary + "\n" + dispatch +
    "\n" + loss + "\n" + watermark) + r'''
int main() {
    FakeTelemetryQueue queue = {};
    queue.capacity = 128;
    s_telemetry_queue = &queue;
    TelemetryState recovered = {};
    recovered.shot_recorder.configure(emit, nullptr, make_start, nullptr);
    recovered.shot_recorder.qualified_cycle(100000, 90.0f, 10.0f, false);
    const uint8_t recovered_address[6] = { 1, 2, 3, 4, 5, 7 };
    g_ble_scale_snapshot.selected = 1;
    g_ble_scale_snapshot.connected = 1;
    g_ble_scale_snapshot.ready = 1;
    g_ble_scale_snapshot.address_type = 1;
    g_ble_scale_snapshot.sample_generation = 3;
    memcpy(g_ble_scale_snapshot.address, recovered_address,
           sizeof(recovered_address));
    // BLE's one-shot selection and readiness events arrive before queue creation.
    s_telemetry_queue = nullptr;
    coffee_shot_scale_event_t lost_ready = {};
    assert(!coffee_data_plane_scale_event(nullptr));
    assert(!coffee_data_plane_scale_event(&lost_ready));
    assert(!scale_wakes && !counters().scale_input_dropped);
    lost_ready.kind = COFFEE_SHOT_SCALE_QUALITY;
    lost_ready.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    lost_ready.received_us = 120000;
    lost_ready.address_type = 1;
    memcpy(lost_ready.address, recovered_address, sizeof(recovered_address));
    lost_ready.count = 1;
    assert(!coffee_data_plane_scale_event(&lost_ready));
    lost_ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    lost_ready.received_us = 130000;
    assert(!coffee_data_plane_scale_event(&lost_ready));
    coffee_pressure_event_t gap = {};
    gap.kind = COFFEE_PRESSURE_EVENT_QUALITY;
    gap.reason = COFFEE_PRESSURE_REASON_INGRESS_LOSS;
    gap.count = 4;
    gap.received_us = 145000;
    gap.loss_first_us = 124000;
    gap.loss_last_us = 140000;
    assert(!coffee_data_plane_pressure_event(&gap));
    assert(scale_wakes == 2);
    // Initial binding must not erase a gap observed before queue creation.
    coffee_telemetry_bind_locked(now_us());
    assert(counters().pressure_input_depth == 0 && counters().pressure_input_dropped == 4);
    coffee_shot_scale_event_t early_loss = {};
    assert(coffee_scale_loss_locked(&early_loss) && early_loss.count == 2 &&
           early_loss.loss_first_us == 120000 && early_loss.loss_last_us == 130000);
    assert(counters().scale_input_dropped == 2);
    coffee_pressure_event_t loss = {};
    assert(coffee_pressure_loss_locked(&loss) && loss.count == 4 &&
           loss.loss_first_us == 124000 && loss.loss_last_us == 140000);
    assert(!coffee_pressure_loss_locked(&loss));
    s_telemetry_queue = &queue;
    telemetry_sync_scale_readiness(&recovered, 150000);
    for (uint32_t i = 0; i < 5; ++i) {
        coffee_shot_scale_event_t baseline = {};
        baseline.kind = COFFEE_SHOT_SCALE_SAMPLE;
        baseline.received_us = 200000 + i * 125000;
        baseline.generation = 3;
        baseline.scale_sequence = i + 1;
        baseline.filtered_weight_cg = 0;
        baseline.address_type = 1;
        memcpy(baseline.address, recovered_address,
               sizeof(recovered_address));
        assert(coffee_data_plane_scale_event(&baseline));
        TelemetryInput baseline_input = queue.items[0];
        queue.count = 0;
        process_telemetry_input(&recovered, baseline_input);
        g_now_us = baseline.received_us;
        telemetry_advance_scale_watermark_if_drained(&recovered);
    }
    recovered.shot_recorder.qualified_cycle(800000, 90.0f, 10.0f, true);
    coffee_shot_live_summary_t recovered_live = {};
    recovered.shot_recorder.live_summary(&recovered_live);
    assert(recovered_live.scale_eligible);
    coffee_shot_scale_event_t recovered_sample = {};
    recovered_sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
    recovered_sample.received_us = 900000;
    recovered_sample.generation = 3;
    recovered_sample.scale_sequence = 6;
    recovered_sample.weight_cg = 1200;
    recovered_sample.filtered_weight_cg = 1200;
    recovered_sample.address_type = 1;
    memcpy(recovered_sample.address, recovered_address,
           sizeof(recovered_address));
    assert(coffee_data_plane_scale_event(&recovered_sample));
    TelemetryInput recovered_input = queue.items[0];
    queue.count = 0;
    process_telemetry_input(&recovered, recovered_input);
    recovered.shot_recorder.qualified_cycle(950000, 91.0f, 10.0f, true);
    recovered.shot_recorder.live_summary(&recovered_live);
    bool recovered_scale_row = false;
    for (uint8_t i = 0; i < emitted_count; ++i) {
        if (emitted[i].type == COFFEE_SHOT_EVENT_SCALE &&
            emitted[i].scale.kind == COFFEE_SHOT_SCALE_SAMPLE &&
            emitted[i].scale.received_us == recovered_sample.received_us)
            recovered_scale_row = true;
    }
    assert(recovered_live.scale_eligible && recovered_live.has_last_weight_delta &&
           recovered_live.last_weight_delta_cg == 1200 && recovered_scale_row);

    // An admission fence can also discard the earlier one-shot records.
    // Use a new recorder so readiness can only come from the production boundary.
    emitted_count = 0;
    TelemetryState admitted = {};
    admitted.shot_recorder.configure(emit, nullptr, make_start, nullptr);
    admitted.shot_recorder.qualified_cycle(800000, 90.0f, 10.0f, false);
    g_ble_scale_snapshot.selected = 1;
    g_ble_scale_snapshot.connected = 1;
    g_ble_scale_snapshot.ready = 1;
    lost_ready.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    lost_ready.received_us = 900000;
    assert(coffee_data_plane_scale_event(&lost_ready));
    lost_ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    lost_ready.received_us = 950000;
    assert(coffee_data_plane_scale_event(&lost_ready));
    g_now_us = 1100000;
    telemetry_stop_input_boundary(&admitted, true, 2, 3, 1000000, 0);
    assert(admitted.cycle->run.run_active &&
           admitted.cycle->run.admission_us == 1000000 && queue.count == 2);
    TelemetryInput stale_selection = queue.items[0];
    TelemetryInput stale_ready = queue.items[1];
    queue.count = 0;
    process_telemetry_input(&admitted, stale_selection);
    process_telemetry_input(&admitted, stale_ready);
    admitted.shot_recorder.qualified_cycle(1100000, 90.0f, 10.0f, false);
    for (uint32_t i = 0; i < 5; ++i) {
        coffee_shot_scale_event_t baseline = {};
        baseline.kind = COFFEE_SHOT_SCALE_SAMPLE;
        baseline.received_us = 1200000 + i * 125000;
        baseline.generation = 3;
        baseline.scale_sequence = i + 1;
        baseline.filtered_weight_cg = 0;
        baseline.address_type = 1;
        memcpy(baseline.address, recovered_address,
               sizeof(recovered_address));
        assert(coffee_data_plane_scale_event(&baseline));
        TelemetryInput admission_input = queue.items[0];
        queue.count = 0;
        process_telemetry_input(&admitted, admission_input);
        g_now_us = baseline.received_us;
        telemetry_advance_scale_watermark_if_drained(&admitted);
    }
    admitted.shot_recorder.qualified_cycle(1800000, 90.0f, 10.0f, true);
    recovered_sample.received_us = 1900000;
    recovered_sample.scale_sequence = 6;
    recovered_sample.weight_cg = 800;
    recovered_sample.filtered_weight_cg = 800;
    assert(coffee_data_plane_scale_event(&recovered_sample));
    TelemetryInput admission_input = queue.items[0];
    queue.count = 0;
    process_telemetry_input(&admitted, admission_input);
    admitted.shot_recorder.qualified_cycle(1950000, 91.0f, 10.0f, true);
    admitted.shot_recorder.live_summary(&recovered_live);
    recovered_scale_row = false;
    for (uint8_t i = 0; i < emitted_count; ++i) {
        if (emitted[i].type == COFFEE_SHOT_EVENT_SCALE &&
            emitted[i].scale.kind == COFFEE_SHOT_SCALE_SAMPLE &&
            emitted[i].scale.received_us == recovered_sample.received_us)
            recovered_scale_row = true;
    }
    assert(recovered_live.scale_eligible && recovered_live.has_last_weight_delta &&
           recovered_live.last_weight_delta_cg == 800 && recovered_scale_row);

    emitted_count = 0;
    g_ble_scale_snapshot = {};
    TelemetryState state = {};
    state.shot_recorder.configure(emit, nullptr, make_start, nullptr);
    state.shot_recorder.qualified_cycle(100, 90.0f, 10.0f, false);
    coffee_shot_scale_event_t ready = {};
    ready.kind = COFFEE_SHOT_SCALE_QUALITY;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.received_us = 150;
    ready.address_type = 1;
    ready.address[5] = 7;
    ready.count = 1;
    assert(coffee_data_plane_scale_event(&ready));
    TelemetryInput ready_input = queue.items[0];
    queue.count = 0;
    process_telemetry_input(&state, ready_input);
    coffee_shot_scale_event_t prestart_sample = {};
    prestart_sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
    prestart_sample.received_us = 180;
    prestart_sample.generation = 3;
    prestart_sample.scale_sequence = 7;
    prestart_sample.address_type = 1;
    prestart_sample.address[5] = 7;
    assert(coffee_data_plane_scale_event(&prestart_sample));
    TelemetryInput prestart_input = queue.items[0];
    queue.count = 0;
    process_telemetry_input(&state, prestart_input);
    g_now_us = prestart_sample.received_us;
    telemetry_advance_scale_watermark_if_drained(&state);
    state.shot_recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    coffee_shot_scale_event_t sample = {};
    sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
    sample.received_us = 250;
    sample.generation = 3;
    sample.scale_sequence = 8;
    sample.weight_cg = -123;
    sample.filtered_weight_cg = -100;
    sample.reported_flow_cg_s = 12;
    sample.address_type = 1;
    sample.address[5] = 7;
    assert(coffee_data_plane_scale_event(&sample));
    assert(queue.count == 1 && counters().scale_input_depth == 1 &&
           counters().scale_input_high_water == 2 && counters().scale_input_dropped == 2);
    TelemetryInput input = queue.items[0];
    queue.count = 0;
    process_telemetry_input(&state, input);
    assert(counters().scale_input_depth == 0);
    state.shot_recorder.qualified_cycle(300, 91.0f, 10.0f, true);
    assert(emitted_count == 3 &&
           emitted[0].type == COFFEE_SHOT_EVENT_START &&
           emitted[1].type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
           emitted[2].type == COFFEE_SHOT_EVENT_SCALE &&
           emitted[2].scale.weight_cg == -123 &&
           emitted[2].scale.received_us == 250 &&
           emitted[2].scale.scale_sequence == 8);

    queue.capacity = 0;
    coffee_shot_scale_event_t dropped = {};
    dropped.kind = COFFEE_SHOT_SCALE_SAMPLE;
    dropped.received_us = 350;
    assert(!coffee_data_plane_scale_event(&dropped));
    dropped.received_us = 370;
    assert(!coffee_data_plane_scale_event(&dropped));
    assert(counters().scale_input_dropped == 4 && counters().scale_input_depth == 0);
    telemetry_apply_scale_drops(&state);
    state.shot_recorder.qualified_cycle(400, 92.0f, 10.0f, true);
    assert(emitted_count == 5 && emitted[3].type == COFFEE_SHOT_EVENT_SCALE &&
           emitted[3].scale.kind == COFFEE_SHOT_SCALE_QUALITY &&
           emitted[3].scale.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS &&
           emitted[3].scale.received_us == 350 && emitted[3].scale.count == 2 &&
           emitted[3].scale.loss_first_us == 350 &&
           emitted[3].scale.loss_last_us == 370 &&
           emitted[4].type == COFFEE_SHOT_EVENT_SCALE_UPDATE);

    queue.capacity = 128;
    queue.count = 0;
    emitted_count = 0;
    TelemetryState idle = {};
    idle.shot_recorder.configure(emit, nullptr, make_start, nullptr);
    idle.shot_recorder.qualified_cycle(1000, 90.0f, 0.0f, false);
    const uint8_t device_a[6] = { 1, 2, 3, 4, 5, 6 };
    const uint8_t device_b[6] = { 6, 5, 4, 3, 2, 1 };
    g_now_us = 1050;
    assert(coffee_submit_scale_quality(COFFEE_SHOT_SCALE_REASON_STREAM_READY,
        g_now_us, 0, 0, 1, device_a, 0, 0));
    assert(queue.count == 1 && queue.items[0].value.scale.quality_flags == 0);
    TelemetryInput idle_input = queue.items[0];
    queue.count = 0;
    process_telemetry_input(&idle, idle_input);
    telemetry_advance_scale_watermark_if_drained(&idle);
    for (uint32_t i = 0; i < 70; ++i) {
        coffee_shot_scale_event_t idle_sample = {};
        idle_sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
        idle_sample.received_us = 1100 + i * 90;
        idle_sample.generation = 1;
        idle_sample.scale_sequence = i + 1;
        idle_sample.address_type = 1;
        memcpy(idle_sample.address, device_a, sizeof(device_a));
        assert(coffee_data_plane_scale_event(&idle_sample));
        idle_input = queue.items[0];
        queue.count = 0;
        process_telemetry_input(&idle, idle_input);
        g_now_us = idle_sample.received_us;
        if (i == 0) {
            // The first observation cannot leave the reorder ring while
            // another input still waits on the shared queue.
            idle_sample.received_us += 90;
            ++idle_sample.scale_sequence;
            ++i;
            assert(coffee_data_plane_scale_event(&idle_sample));
            g_now_us = idle_sample.received_us;
            telemetry_advance_scale_watermark_if_drained(&idle);
            assert(idle.shot_recorder.backlog().scale_depth == 1);
            idle_input = queue.items[0];
            queue.count = 0;
            process_telemetry_input(&idle, idle_input);
        }
        telemetry_advance_scale_watermark_if_drained(&idle);
        assert(idle.shot_recorder.backlog().scale_depth == 0);
    }
    assert(idle.shot_recorder.backlog().scale_depth == 0 &&
           idle.shot_recorder.backlog().scale_dropped == 0 &&
           counters().scale_input_dropped == 4);
    g_now_us = 7500;
    assert(coffee_submit_scale_quality(COFFEE_SHOT_SCALE_REASON_DISCONNECT,
        g_now_us, 0, 0, 1, device_a, 0, 0));
    assert(queue.count == 1 && queue.items[0].value.scale.quality_flags == COFFEE_SHOT_SCALE_QUALITY_DISCONNECT);
    idle_input = queue.items[0]; queue.count = 0;
    process_telemetry_input(&idle, idle_input);
    telemetry_advance_scale_watermark_if_drained(&idle);
    g_now_us = 7600;
    assert(coffee_submit_scale_quality(COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
        g_now_us, 0, 0, 1, device_b, 0, 0));
    assert(queue.count == 1 && queue.items[0].value.scale.quality_flags == COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION);
    idle_input = queue.items[0]; queue.count = 0;
    process_telemetry_input(&idle, idle_input);
    telemetry_advance_scale_watermark_if_drained(&idle);
    g_now_us = 7700;
    assert(coffee_submit_scale_quality(COFFEE_SHOT_SCALE_REASON_STREAM_READY,
        g_now_us, 0, 0, 1, device_b, 0, 0));
    assert(queue.count == 1 && queue.items[0].value.scale.quality_flags == 0);
    idle_input = queue.items[0]; queue.count = 0;
    process_telemetry_input(&idle, idle_input);
    telemetry_advance_scale_watermark_if_drained(&idle);
    coffee_shot_scale_event_t selected_prestart = {};
    selected_prestart.kind = COFFEE_SHOT_SCALE_SAMPLE;
    selected_prestart.received_us = 7900;
    selected_prestart.generation = 2;
    selected_prestart.scale_sequence = 1;
    selected_prestart.address_type = 1;
    memcpy(selected_prestart.address, device_b, sizeof(device_b));
    assert(coffee_data_plane_scale_event(&selected_prestart));
    idle_input = queue.items[0]; queue.count = 0;
    process_telemetry_input(&idle, idle_input);
    g_now_us = selected_prestart.received_us;
    telemetry_advance_scale_watermark_if_drained(&idle);
    idle.shot_recorder.qualified_cycle(8000, 90.0f, 0.0f, false);
    idle.shot_recorder.qualified_cycle(8100, 91.0f, 0.0f, true);
    coffee_shot_scale_event_t after_idle = {};
    after_idle.kind = COFFEE_SHOT_SCALE_SAMPLE;
    after_idle.received_us = 8200;
    after_idle.generation = 2;
    after_idle.scale_sequence = 2;
    after_idle.address_type = 1;
    memcpy(after_idle.address, device_b, sizeof(device_b));
    assert(coffee_data_plane_scale_event(&after_idle));
    idle_input = queue.items[0]; queue.count = 0;
    process_telemetry_input(&idle, idle_input);
    g_now_us = after_idle.received_us;
    telemetry_advance_scale_watermark_if_drained(&idle);
    assert(emitted_count == 3 &&
           emitted[0].type == COFFEE_SHOT_EVENT_START &&
           emitted[1].type == COFFEE_SHOT_EVENT_SCALE_UPDATE &&
           emitted[2].type == COFFEE_SHOT_EVENT_SCALE &&
           emitted[2].scale.address[0] == device_b[0] &&
           emitted[2].scale.received_us == 8200 &&
           idle.shot_recorder.backlog().scale_dropped == 0);

    // Cleaning can start while the previous shot still accepts scale data.
    // Report losses for that tail, then discard losses once it has closed.
    idle.shot_recorder.qualified_cycle(8300, 91.0f, 0.0f, false);
    idle.cycle.seed().cleaning.active = 1;
    queue.capacity = 0;
    emitted_count = 0;
    after_idle.received_us = 8400;
    assert(!coffee_data_plane_scale_event(&after_idle));
    telemetry_apply_scale_drops(&idle);
    idle.shot_recorder.advance_scale_watermark(8400);
    assert(emitted_count && emitted[0].type == COFFEE_SHOT_EVENT_SCALE &&
           emitted[0].scale.reason == COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS &&
           emitted[0].scale.received_us == 8400);
    idle.shot_recorder.advance_scale_watermark(11000000);
    after_idle.received_us = 11000100;
    assert(!coffee_data_plane_scale_event(&after_idle));
    telemetry_apply_scale_drops(&idle);
    assert(idle.shot_recorder.backlog().scale_depth == 0);

    emitted_count = 0;
    queue.capacity = 128;
    TelemetryState overlap = {};
    overlap.shot_recorder.configure(emit, nullptr, make_start, nullptr);
    overlap.shot_recorder.qualified_cycle(100, 90.0f, 0.0f, false);
    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.received_us = 120;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, device_a, sizeof(device_a));
    overlap.shot_recorder.scale_event(selected);
    coffee_shot_scale_event_t stream_ready = selected;
    stream_ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    stream_ready.received_us = 130;
    overlap.shot_recorder.scale_event(stream_ready);
    overlap.shot_recorder.advance_scale_watermark(130);
    coffee_shot_scale_event_t prebrew_sample = {};
    prebrew_sample.kind = COFFEE_SHOT_SCALE_SAMPLE;
    prebrew_sample.received_us = 180;
    prebrew_sample.address_type = 1;
    memcpy(prebrew_sample.address, device_a, sizeof(device_a));
    prebrew_sample.generation = 1;
    overlap.shot_recorder.scale_event(prebrew_sample);
    overlap.shot_recorder.advance_scale_watermark(180);
    overlap.shot_recorder.qualified_cycle(200, 90.0f, 0.0f, true);
    overlap.shot_recorder.qualified_cycle(300, 90.0f, 0.0f, true);
    overlap.shot_recorder.qualified_cycle(400, 90.0f, 0.0f, true);
    overlap.shot_recorder.qualified_cycle(500, 90.0f, 0.0f, true);
    overlap.shot_recorder.qualified_cycle(600, 90.0f, 0.0f, true);
    overlap.shot_recorder.qualified_cycle(700, 90.0f, 0.0f, false);
    coffee_shot_scale_event_t tail_sample = prebrew_sample;
    tail_sample.received_us = 790;
    tail_sample.scale_sequence = 2;
    overlap.shot_recorder.scale_event(tail_sample);
    overlap.shot_recorder.advance_scale_watermark(790);
    overlap.shot_recorder.qualified_cycle(800, 90.0f, 0.0f, true);
    queue.capacity = 0;
    coffee_shot_scale_event_t dropped_a = {};
    dropped_a.kind = COFFEE_SHOT_SCALE_SAMPLE;
    dropped_a.received_us = 650;
    assert(!coffee_data_plane_scale_event(&dropped_a));
    coffee_shot_scale_event_t dropped_b = dropped_a;
    dropped_b.received_us = 850;
    assert(!coffee_data_plane_scale_event(&dropped_b));
    telemetry_apply_scale_drops(&overlap);
    overlap.shot_recorder.qualified_cycle(900, 90.0f, 0.0f, true);
    uint8_t loss_rows = 0;
    bool loss_for_a = false, loss_for_b = false;
    for (uint8_t i = 0; i < emitted_count; ++i) {
        if (emitted[i].type != COFFEE_SHOT_EVENT_SCALE ||
            emitted[i].scale.reason != COFFEE_SHOT_SCALE_REASON_INGRESS_LOSS)
            continue;
        ++loss_rows;
        if (emitted[i].start.start_monotonic_us == 200 &&
            emitted[i].scale.received_us == 650)
            loss_for_a = true;
        if (emitted[i].start.start_monotonic_us == 800 &&
            emitted[i].scale.received_us == 800)
            loss_for_b = true;
        assert(emitted[i].scale.count == 2 &&
               emitted[i].scale.loss_first_us == 650 &&
               emitted[i].scale.loss_last_us == 850);
    }
    assert(loss_rows == 1 && !loss_for_a && loss_for_b);

    // A higher-priority consumer may finish before xQueueSend returns.
    // Count the reservation on entry and consume the real queue item.
    queue.capacity = 1;
    on_send = [](FakeTelemetryQueue &q) {
        assert(q.count == 1 && counters().pressure_input_depth == 1);
        TelemetryState consumer = {};
        q.count = 0;
        process_telemetry_input(&consumer, q.items[0]);
        assert(!counters().pressure_input_depth);
    };
    assert(coffee_data_plane_pressure_event(&gap));
    on_send = nullptr;
    assert(!counters().pressure_input_depth && counters().pressure_input_high_water == 1);
    assert(!coffee_pressure_loss_locked(&loss));
    queue.capacity = 0;
    gap.count = UINT32_MAX;
    assert(!coffee_data_plane_pressure_event(&gap));
    assert(coffee_pressure_loss_locked(&loss) && loss.count == UINT32_MAX - 4);
    assert(counters().pressure_input_dropped == UINT32_MAX);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-scale-input-",
                                         dir="/tmp") as work:
            work = Path(work)
            source_file = work / "scale-input.cpp"
            executable = work / "scale-input"
            source_file.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-I", str(NATIVE), "-I", str(ROOT / "tools/native_transport"), str(source_file),
                str(NATIVE / "shot_recorder.cpp"),
                *rust_link_args(feature="sensor-host"), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                                       capture_output=True, timeout=30)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_native_flow_settings_data_plane_admits_full_tuning(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        flow_api = extract(source,
            'extern "C" bool coffee_data_plane_pump_flow_configure(',
            '\nextern "C" bool coffee_data_plane_steam_water_ready(')
        harness = r'''
#include "pump_strength_state.hpp"
#include <assert.h>
typedef int portMUX_TYPE;
static portMUX_TYPE s_lock;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
[[maybe_unused]] static PumpOwner s_pump;
static unsigned worker_notifications;
static void pump_strength_notify_worker() { ++worker_notifications; }
extern "C" bool coffee_data_plane_pump_flow_configure(
    bool, uint32_t, uint32_t);
extern "C" bool coffee_data_plane_pump_flow_configure_settings(
    const coffee_pump_flow_settings_t *, uint32_t);
extern "C" bool coffee_data_plane_pump_flow_configure_model(
    const coffee_pump_flow_settings_t *, const coffee_pump_flow_model_t *,
    uint32_t);
extern "C" bool coffee_data_plane_pump_flow_configure_state(
    const coffee_pump_flow_settings_t *, const coffee_pump_flow_model_t *,
    const coffee_pump_flow_learning_state_t *, uint32_t);
''' + flow_api + r'''
int main() {
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    coffee_pump_flow_settings_t settings = s_pump.state.flow_settings;
    settings.drive_exponent = 1.4f;
    settings.pressure_coefficient_per_bar = 0.4f;
    assert(coffee_data_plane_pump_flow_configure_settings(&settings, 0));
    assert(s_pump.state.flow_revision == 1);
    assert(s_pump.state.flow_settings.drive_exponent == 1.4f &&
           s_pump.state.flow_settings.pressure_coefficient_per_bar == 0.4f);

    coffee_pump_flow_settings_t invalid = settings;
    invalid.pressure_coefficient_per_bar = 2.1f;
    assert(!coffee_data_plane_pump_flow_configure_settings(&invalid, 1));
    assert(s_pump.state.flow_revision == 1);
    assert(!coffee_data_plane_pump_flow_configure_settings(&settings, 0));
    assert(s_pump.state.flow_revision == 1);

    coffee_pump_flow_model_t model = {};
    model.flow_valid = model.pressure_valid = 1;
    model.flow_cg_s[0] = 123;
    model.pressure_mbar[0] = 456;
    assert(coffee_data_plane_pump_flow_configure_model(&settings, &model, 1));
    assert(s_pump.state.flow_revision == 2 &&
           s_pump.model_revision == 2 &&
           s_pump.model.flow_cg_s[0] == 123 &&
           s_pump.model.pressure_mbar[0] == 456);
    model.pressure_mbar[0] = 12001;
    assert(!coffee_data_plane_pump_flow_configure_model(&settings, &model, 2));
    assert(s_pump.state.flow_revision == 2 &&
           s_pump.model.pressure_mbar[0] == 456);

    assert(coffee_data_plane_pump_flow_configure(false, 1250, 2));
    assert(!s_pump.state.flow_enabled &&
           s_pump.state.flow_delay_ms == 1250);
    assert(s_pump.state.flow_settings.drive_exponent == 1.4f &&
           s_pump.state.flow_settings.pressure_coefficient_per_bar == 0.4f);
    assert(worker_notifications == 0);
    strcpy(s_pump.completed, "completed");
    s_pump.revision = s_pump.state.flow_revision;
    s_pump.state.flow_shot_revision = s_pump.state.flow_revision;
    s_pump.fit.observations = 12;
    coffee_pump_flow_shot_fit_t fit = {};
    assert(!coffee_data_plane_pump_flow_shot_fit("wrong", 3, &fit));
    assert(coffee_data_plane_pump_flow_shot_fit("completed", 3, &fit) &&
        fit.observations == 12);
    coffee_pump_flow_learning_state_t learned = {};
    coffee_pump_flow_learning_state_default(&s_pump.state.flow_settings, &learned);
    learned.mean_drive_exponent = 2.0f;
    s_pump.state.shot_active = 1;
    assert(!coffee_data_plane_pump_flow_learning_commit("completed", 3, &learned));
    s_pump.state.shot_active = 0;
    assert(!coffee_data_plane_pump_flow_learning_commit("completed", 2, &learned));
    assert(!coffee_data_plane_pump_flow_learning_commit("wrong", 3, &learned));
    assert(coffee_data_plane_pump_flow_learning_commit("completed", 3, &learned));
    assert(s_pump.state.flow_settings.drive_exponent == 2.0f);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-flow-settings-") as work:
            source_file = Path(work) / "test-flow-settings.cpp"
            executable = Path(work) / "test-flow-settings"
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(source_file), *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)

    def test_native_identity_change_clears_flow_state_before_startup_restore(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        set_identity = extract(source,
            'extern "C" void coffee_data_plane_set_identity(',
            '\nextern "C" bool coffee_capture_send(')
        harness = r'''
#include "pump_strength_state.hpp"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int portMUX_TYPE;
static portMUX_TYPE s_lock;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#include "data_plane.h"
[[maybe_unused]] static PumpOwner s_pump;
static uint8_t pump_notifications;
static void pump_strength_notify_worker() { ++pump_notifications; }
''' + set_identity + r'''
int main() {
    coffee_pump_link_status_t link = {};
    coffee_drive_init(&s_pump, &link);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    assert(coffee_pump_strength_select_recipe(
        &s_pump.state, "espresso", 2, 72));
    assert(coffee_pump_strength_flow_configure(
        &s_pump.state, true, 1250, 0));
    coffee_pump_flow_settings_t tuned = s_pump.state.flow_settings;
    tuned.drive_exponent = 1.4f;
    tuned.pressure_coefficient_per_bar = 0.4f;
    assert(coffee_pump_strength_flow_configure_settings(
        &s_pump.state, &tuned, s_pump.state.flow_revision));
    assert(coffee_pump_strength_begin_shot(&s_pump.state, "session-shot",
        "espresso", 2, 72, 36.0f, 30.0f));
    s_pump.state.desired_percent = 64;
    const uint32_t before_generation = s_pump.state.desired_generation;
    coffee_data_plane_set_identity("runtime-new", "profile-new",
        "firmware-new", "transport-new");
    assert(!s_pump.state.flow_enabled &&
           s_pump.state.flow_delay_ms == 2750 &&
           s_pump.state.flow_revision == 3 &&
           fabsf(s_pump.state.flow_settings.drive_exponent - 1.7822627f) <
               0.00001f &&
           fabsf(s_pump.state.flow_settings.pressure_coefficient_per_bar -
               0.1591696f) < 0.000001f &&
           s_pump.state.desired_percent == 72 &&
           s_pump.state.desired_generation != before_generation &&
           pump_notifications == 1);
    coffee_temperature_learning_runtime_status_t current = {};
    coffee_learning_read_locked(&current);
    assert(current.reset_epoch == 2 && coffee_identity_matches_locked("runtime-new"));
    coffee_panel_power(true);
    assert(coffee_wake_request_locked("runtime-new", 3, 10, true));

    assert(coffee_pump_strength_flow_configure(
        &s_pump.state, true, 750, 3));
    coffee_data_plane_set_identity("runtime-new", "profile-next",
        "firmware-new", "transport-next");
    assert(s_pump.state.flow_enabled &&
           s_pump.state.flow_delay_ms == 750);
    uint64_t deadline;
    assert(coffee_wake_take_locked(&deadline) && deadline == 3000010);
    coffee_learning_read_locked(&current);
    assert(current.reset_epoch == 2 && pump_notifications == 1);
    puts("PASS native identity change clears target-flow state before restore");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-flow-runtime-") as work:
            work = Path(work)
            source_file = work / "test-flow-runtime.cpp"
            executable = work / "test-flow-runtime"
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(source_file), *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("PASS native identity change clears target-flow state",
                          result.stdout)

    def test_shot_queue_keeps_boundaries_and_history_after_reading_loss(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(c_compiler)
        sqlite_dir = stage(SQLITE_STAGE)
        source = read_native_source("data_plane.cpp")
        production_helpers = "\n".join((
            extract_function(source, 'extern "C" void coffee_data_plane_set_identity('),
            extract_function(source, 'extern "C" bool coffee_capture_send('),
            extract_function(source, 'extern "C" uint8_t coffee_wake_phase('),
            '#include "sensor_ingress.hpp"',
            '#include "data_plane_ota_api.inc.hpp"',
            '#include "data_plane_brew_lifecycle_events.inc.hpp"',
            extract(source, "constexpr size_t kShotJobJsonBytes =", "\n"),
            '#include "coffee_text.h"',
            extract_function(source, 'extern "C" bool coffee_query_available('),
            extract_function(source, 'extern "C" bool coffee_query_send('),
            extract_function(source, 'extern "C" bool coffee_data_plane_stop_learning_status('),
            '#include "data_plane_record_queue.inc.hpp"',
            '#include "data_plane_shot_store_events.inc.hpp"',
            extract_function(source, 'extern "C" void coffee_failure_shots('),
            extract_function(source, 'extern "C" bool coffee_failure_volume('),
            '#include "data_plane_storage_status_api.inc.hpp"',
            '#define mkdir test_directory',
            '#include "data_plane_shot_store_init.inc.hpp"',
            '#undef mkdir',
            extract(source, "struct TemperatureDisplayProfile {",
                    "struct TelemetryState {"),
            "BrewPumpDecisionScratch s_test_brew_pump_decision = {};"
            "BrewPumpDecisionScratch *s_brew_pump_decision = &s_test_brew_pump_decision;",
            "static void reset_brew_decision_scratch() {"
            " *s_brew_pump_decision = BrewPumpDecisionScratch{}; }",
            extract(source, "static bool telemetry_machine_stop_observed(",
                    "void pump_strength_startup_gate_notify(TelemetryState *state);"),
            extract(source, "static void telemetry_sync_scale_readiness(",
                    "\nvoid telemetry_stop_input_boundary("),
            extract(source, "void telemetry_cleaning_qualification_advance(",
                    "void reset_steam_mode_after_gap("),
            extract(source, "void reset_machine_activity_after_gap(",
                    "bool telemetry_apply_drop_count("),
            extract(source, "void publish_shot_live_status(",
                    "\nconstexpr int kPumpStrengthTaskStackBytes"),
            extract(source,
                    'extern "C" bool coffee_data_plane_stop_input_snapshot(',
                    'extern "C" bool coffee_data_plane_stop_learning_completion('),
            extract(source,
                    'extern "C" bool coffee_data_plane_machine_events(',
                    'extern "C" bool coffee_data_plane_brew_runtime_snapshot('),
            extract_function(source, 'extern "C" bool coffee_data_plane_brew_runtime_snapshot('),
            extract(source,
                    'extern "C" void coffee_data_plane_pump_strength_startup_notify(',
                    'extern "C" bool coffee_data_plane_pump_strength_override('),
            '#include "data_plane_gicar_parser.inc.hpp"',
            '#include "data_plane_telemetry_cleaning_edges.inc.hpp"',
            '#include "data_plane_gicar_egress.inc.hpp"',
            extract(source, "void process_telemetry_record(",
                    "void process_telemetry_input("),
            extract(source,
                    'extern "C" bool coffee_data_plane_pump_strength_override(',
                    'extern "C" bool coffee_data_plane_pump_strength_reset('),
            extract(source,
                    'extern "C" bool coffee_data_plane_pump_strength_reset(',
                    'extern "C" bool coffee_data_plane_pump_flow_configure('),
            extract(source,
                    'extern "C" bool coffee_data_plane_pump_flow_configure(',
                    'extern "C" bool coffee_data_plane_live_recipe('),
            extract(source,
                    'extern "C" bool coffee_data_plane_pump_strength_status(',
                    '\nextern "C" bool coffee_data_plane_pump_interface_select('),
            extract(source, 'extern "C" bool coffee_storage_read(',
                    'extern "C" uint32_t coffee_storage_stack_free('),
        ))
        harness = r'''
#include "data_plane_workers.hpp"
#include "data_plane.h"
#include "brew_observations.hpp"
#include "data_job_slot.h"
#include "coffee_ble.h"
#include "builtin_protocol.h"
#include "shot_recorder.h"
#include "shot_store.h"
#include "brew_pump_decision.hpp"
#include "pump_strength_state.hpp"
#include "brew_runtime.h"
#include "brew_safety.h"
extern "C" {
#include "control_probe.h"
}
#include "shot_json.h"
#include "coffee_sqlite_vfs.h"
#include <sqlite3.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>

#include "shot_storage.hpp"
typedef struct {
    coffee_shot_event_t events[64];
    uint32_t capacity;
    uint32_t count;
} FakeQueue;
typedef FakeQueue *QueueHandle_t;
static const int pdTRUE = 1;
static int s_lock = 0;
static bool s_force_stale_gap = false;
static void test_port_exit_critical(void);
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) do { (void)(lock); test_port_exit_critical(); } while (0)

coffee_data_plane_status_t s_status = {};
coffee_machine_snapshot_t s_snapshot = {};
BrewObservationOwner s_brew_observations = {};
static coffee_brew_input_t s_brew_input = {};
static coffee_brew_pump_measurements_t s_brew_pump_measurements = {};
coffee_pressure_status_t s_pressure_status = {};
[[maybe_unused]] static PumpOwner s_pump;
coffee_pump_link_status_t s_pump_link_status = {};
static uint32_t s_test_critical_exits = 0U;
static uint32_t s_test_stale_measurement_exit = 0U;
static bool s_test_bump_measurement_on_exit = false;
static bool s_test_publish_manual_stop_on_exit = false;
static bool s_test_publish_machine_stop_on_exit = false;
static bool s_test_clear_auto_stop_complete_on_exit = false;
static bool s_test_issue_override_on_exit = false;
static bool s_test_edit_recipe_on_exit = false;
static bool s_test_override_accepted = false;
static char s_test_override_shot_id[COFFEE_SHOT_ID_BYTES] = {};
static coffee_brew_runtime_snapshot_t *s_test_brew_snapshot = nullptr;
static coffee_brew_runtime_snapshot_t current_owner_observation() {
    coffee_brew_runtime_snapshot_t snapshot = {};
    s_brew_observations.copy_runtime_projection_locked(s_status, &snapshot);
    return snapshot;
}
static coffee_brew_pump_measurements_t current_owner_pump_measurements() {
    return current_owner_observation().pump_measurements;
}
static void publish_test_observation(
        const coffee_brew_runtime_snapshot_t &snapshot) {
    coffee_pressure_status_t pressure = {};
    pressure.received_us = snapshot.pump_measurements.pressure_received_us;
    pressure.sample_sequence = snapshot.pump_measurements.pressure_sequence;
    pressure.filtered_pressure_millibar =
        snapshot.pump_measurements.filtered_pressure_mbar;
    pressure.sample_valid = snapshot.pump_measurements.pressure_valid;
    pressure.sample_fresh = snapshot.pump_measurements.pressure_fresh;
    coffee_shot_stop_scale_sample_t scale = {};
    scale.valid = snapshot.pump_measurements.scale_valid;
    scale.flow_valid = snapshot.pump_measurements.scale_flow_valid;
    scale.generation = snapshot.pump_measurements.scale_generation;
    scale.sequence = snapshot.pump_measurements.scale_sequence;
    scale.flow_epoch = snapshot.pump_measurements.scale_flow_epoch;
    scale.received_us = snapshot.pump_measurements.scale_received_us;
    scale.reported_flow_cg_s = snapshot.pump_measurements.reported_flow_cg_s;
    coffee_drive_stop_t handoff = {};
    handoff.pending = snapshot.pump_measurements.auto_stop_pending;
    handoff.owner_id = snapshot.pump_measurements.auto_stop_owner_id;
    handoff.run_generation =
        snapshot.pump_measurements.auto_stop_run_generation;
    handoff.lifecycle_epoch =
        snapshot.pump_measurements.auto_stop_lifecycle_epoch;
    handoff.admitted_us = snapshot.pump_measurements.auto_stop_admitted_us;
    s_brew_observations.publish_live_state_locked(s_status, snapshot.input,
        snapshot.shot_live, snapshot.pump_measurements.captured_us, pressure,
        scale, snapshot.pump_measurements.machine_stop_observed != 0U,
        handoff, snapshot.pump_measurements.auto_stop_complete != 0U);
}
static bool s_inject_secondary_loss = false;
static void inject_secondary_loss();
static void test_port_exit_critical(void) {
    // Simulate the other producer as the storage worker releases its
    // snapshot lock, before applying and acknowledging the first loss.
    if (s_inject_secondary_loss) {
        s_inject_secondary_loss = false;
        inject_secondary_loss();
    }
    if (++s_test_critical_exits != s_test_stale_measurement_exit) return;
    if (s_test_edit_recipe_on_exit) {
        s_test_edit_recipe_on_exit = false;
        assert(coffee_pump_strength_record_set_ack(&s_pump.state, 42U));
        assert(coffee_pump_strength_select_recipe(&s_pump.state, "next", 2U, 65U));
    }
    if (s_test_bump_measurement_on_exit) {
        ++s_brew_pump_measurements.pressure_sequence;
        ++s_brew_pump_measurements.captured_us;
        if (s_test_brew_snapshot != nullptr) {
            coffee_brew_runtime_snapshot_t current = *s_test_brew_snapshot;
            current.pump_measurements = s_brew_pump_measurements;
            publish_test_observation(current);
        }
    }
    if (s_test_publish_manual_stop_on_exit) {
        s_test_publish_manual_stop_on_exit = false;
        if (s_test_brew_snapshot != nullptr) {
            coffee_brew_runtime_snapshot_t current = *s_test_brew_snapshot;
            current.input.brew_button = 1U;
            current.input.brew_button_rx_us = current.input.now_us;
            current.input.brew_rise_rx_us = current.input.now_us;
            s_brew_input = current.input;
            publish_test_observation(current);
        }
    }
    if (s_test_publish_machine_stop_on_exit) {
        s_test_publish_machine_stop_on_exit = false;
        if (s_test_brew_snapshot != nullptr) {
            coffee_brew_runtime_snapshot_t current = *s_test_brew_snapshot;
            current.pump_measurements.machine_stop_observed = 1U;
            s_brew_pump_measurements = current.pump_measurements;
            publish_test_observation(current);
        }
    }
    if (s_test_clear_auto_stop_complete_on_exit) {
        s_test_clear_auto_stop_complete_on_exit = false;
        if (s_test_brew_snapshot != nullptr) {
            coffee_brew_runtime_snapshot_t current = *s_test_brew_snapshot;
            current.pump_measurements.auto_stop_complete = 0U;
            s_brew_pump_measurements = current.pump_measurements;
            publish_test_observation(current);
        }
    }
    if (s_test_issue_override_on_exit) {
        s_test_issue_override_on_exit = false;
        s_test_override_accepted = coffee_data_plane_pump_strength_override(
            100U, s_test_override_shot_id, 0U);
    }
}
struct BrewPumpDecisionScratch;
#define COFFEE_RECIPE_FIXTURE 1
#include "shot_recipes.hpp"
ShotRecipes s_recipes;
''' + extract(source, "enum TelemetryInputKind : uint8_t {",
              "\nQueueHandle_t s_telemetry_queue") + r'''
static coffee_machine_event_ring_t machine_ring = {};
static coffee_machine_event_ring_t *s_machine_event_ring = &machine_ring;
QueueHandle_t s_telemetry_queue = nullptr;
constexpr size_t kJobSlots = 8;
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
static uint32_t s_query_ui_wake_calls = 0;
static uint32_t s_query_ui_observed_job_id = 0;
static uint8_t s_query_ui_observed_state = 0;
static uint16_t s_query_ui_observed_length = 0;
static bool s_query_ui_observed_payload = false;
static char s_query_ui_observed_error[COFFEE_SHOT_ERROR_BYTES] = {};
static bool s_query_ui_wake_pending = false;
static uint32_t s_control_owner_wake_calls;
static uint32_t last_control_wake;
extern "C" bool coffee_wake_ready() { return true; }
extern "C" void coffee_wake_take(int32_t timeout) { assert(timeout == 0); }
extern "C" void coffee_wake_give() {
    // Let the waiting client run immediately after the give.
    const auto reasons = coffee_data_plane_control_owner_wait(0);
    assert(reasons);
    if (reasons & COFFEE_CONTROL_OWNER_WAKE_CONTROL) {
        ++s_control_owner_wake_calls;
        last_control_wake = reasons;
    }
    if (!(reasons & COFFEE_CONTROL_OWNER_WAKE_UI)) return;
    ++s_query_ui_wake_calls;
    s_query_ui_wake_pending = true;
    coffee_data_job_t job;
    if (coffee_data_plane_job(s_query_ui_observed_job_id, &job)) {
        s_query_ui_observed_state = job.state;
        s_query_ui_observed_length = job.length;
        s_query_ui_observed_payload = job.length != 0;
        strncpy(s_query_ui_observed_error, job.error,
                sizeof(s_query_ui_observed_error) - 1);
        s_query_ui_observed_error[sizeof(s_query_ui_observed_error) - 1] = '\0';
    }
}
static bool check_pool;
static unsigned pool_blocks, pool_attempts;
static void *heap_caps_malloc(size_t bytes, uint32_t caps) {
    if (check_pool) {
        assert(bytes == 2048 && caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (++pool_attempts == 2) return nullptr;
        ++pool_blocks;
    }
    return malloc(bytes);
}
static void heap_caps_free(void *memory) {
    if (check_pool) { assert(pool_blocks && memory); --pool_blocks; }
    free(memory);
}
static void reset_job_slots() {
    for (size_t i = 0; i < kJobSlots; ++i) coffee_job_fixture(2, 1);
}
static coffee_data_job_t job_status(uint32_t id) {
    coffee_data_job_t job;
    assert(coffee_data_plane_job(id, &job));
    return job;
}
QueueHandle_t s_shot_event_queue = nullptr;
static ShotStorage storage = {};
static coffee_shot_request_t *s_shot_job_queue = nullptr;
static bool reject_request = false;
static bool consume_immediately = false;

static int xQueueSend(coffee_shot_request_t *queue, const coffee_shot_request_t *item, int) {
    if (reject_request) return 0;
    *queue = *item;
    if (consume_immediately) assert(coffee_storage_test_query(&storage));
    return pdTRUE;
}
static int xQueueReceive(coffee_shot_request_t *queue, coffee_shot_request_t *item, int) {
    if (!queue) return 0;
    memcpy(item, queue, sizeof(*item));
    s_shot_job_queue = nullptr;
    return pdTRUE;
}
static unsigned flushes;
static bool fail_capture_allocation;
static unsigned capture_allocations;
static void *heap_caps_calloc(size_t count, size_t size, uint32_t) {
    if (fail_capture_allocation) return nullptr;
    ++capture_allocations;
    return calloc(count, size);
}
static coffee_ble_output_stop_snapshot_t g_ble_scale_snapshot = {};
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *snapshot) {
    if (snapshot == nullptr) return false;
    *snapshot = g_ble_scale_snapshot;
    return true;
}
static uint32_t s_pump_worker_wakes;
static coffee_control_core_t s_control_core = {};
static bool s_control_core_enabled;
static uint32_t s_control_path_owner_id;
static uint64_t s_control_now_us;
static uint32_t s_preinfusion_stop_calls;
void pump_strength_notify_worker() { ++s_pump_worker_wakes; }
static coffee_bookoo_timer_event_queue_t g_timer_events = {};
static bool g_capture_timer_events;
bool coffee_ble_brew_timer_event(const coffee_bookoo_timer_event_t *event) {
    if (g_capture_timer_events)
        assert(coffee_bookoo_timer_event_queue_push(&g_timer_events, event));
    return true;
}
static uint32_t s_cancelled_auto_stop_owner = 0;
extern "C" bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id) {
    s_cancelled_auto_stop_owner = owner_id;
    return true;
}
static bool override_during_update;
static uint32_t override_generation;
extern "C" bool coffee_uart_preinfusion_update(const char *shot_id,
        uint32_t generation, bool active, bool pump_enabled) {
    if (override_during_update && active && pump_enabled) {
        override_during_update = false;
        assert(coffee_data_plane_pump_strength_override(41, shot_id, 0));
        override_generation = s_pump.state.desired_generation;
        return false;
    }
    return !s_control_core_enabled ||
        coffee_control_preinfusion_update(&s_control_core, shot_id,
            generation, s_control_path_owner_id, active, pump_enabled,
            s_control_now_us) ==
                COFFEE_CONTROL_OK;
}
extern "C" bool coffee_uart_preinfusion_stop_request(const char *shot_id,
        uint32_t generation) {
    if (s_control_core_enabled) ++s_preinfusion_stop_calls;
    return !s_control_core_enabled ||
        coffee_control_preinfusion_stop_request(&s_control_core, shot_id,
            generation, s_control_now_us) == COFFEE_CONTROL_OK;
}
extern "C" void coffee_data_plane_preinfusion_stop_failed(const char *,
        uint32_t);
extern "C" void coffee_uart_startup_prime_cancel(void) {}
static uint8_t s_random_byte = 1;
void esp_fill_random(void *buffer, size_t length) {
    memset(buffer, s_random_byte++, length);
}
static inline void machine_event_push_frame(const uint8_t *, uint8_t, uint64_t,
                                             const coffee_capture_record_t *) {}

#include "data_plane_telemetry_state.inc.hpp"
extern "C" void coffee_capture_observe(int8_t *, bool, const char *, uint64_t,
    const coffee_pump_flow_settings_t *, const coffee_pump_flow_model_t *,
    const coffee_pump_flow_learning_state_t *);
extern "C" void coffee_capture_decide(int8_t, const char *,
    const coffee_pump_flow_debug_decision_t *);
extern "C" bool coffee_capture_reserve(const char *);
extern "C" void coffee_capture_complete(const char *, const coffee_pump_flow_debug_command_t *);

static bool begin_stale_gap(TelemetryState *, uint64_t);
static bool observe_steam_button(TelemetryState *, bool, uint64_t) { return false; }
static bool begin_stale_gap(TelemetryState *state, uint64_t at_us) {
    if (!s_force_stale_gap) return false;
    s_force_stale_gap = false;
    state->shot_recorder.stale_machine(at_us);
    return true;
}

static int xQueueSend(QueueHandle_t queue, const void *item, int) {
    if (queue == nullptr || queue->count >= queue->capacity) return 0;
    queue->events[queue->count++] =
        *static_cast<const coffee_shot_event_t *>(item);
    return pdTRUE;
}
static uint32_t uxQueueMessagesWaiting(QueueHandle_t queue) {
    return queue == nullptr ? 0 : queue->count;
}
static __attribute__((unused)) uint32_t uxQueueSpacesAvailable(QueueHandle_t queue) {
    return queue == nullptr ? 0 : queue->capacity - queue->count;
}
static int xQueuePeek(QueueHandle_t queue, void *item, int) {
    if (queue == nullptr || queue->count == 0) return 0;
    memcpy(item, &queue->events[0], sizeof(queue->events[0]));
    return pdTRUE;
}
static int xQueueReceive(QueueHandle_t queue, void *item, int) {
    if (!xQueuePeek(queue, item, 0)) return 0;
    memmove(queue->events, queue->events + 1,
            (queue->count - 1) * sizeof(queue->events[0]));
    --queue->count;
    return pdTRUE;
}
static uint64_t g_now_us = 9000000ULL;
static uint64_t now_us() { return g_now_us; }
#include <sys/stat.h>
#include <errno.h>
static const char *kShotDataDirectory;
static const char *kShotDatabasePath;
struct Stage { const char *name; const char *status; bool failed; };
static Stage stages[16];
static size_t stage_count;
extern "C" void coffee_startup_diagnostics_checkpoint(const char *stage, const char *task,
        const char *status, const char *error) {
    if (!strcmp(task, "main")) return;
    assert(!strcmp(task,"storage") && stage_count < 16);
    stages[stage_count++] = {stage, status, error && error[0]};
}
#include "uart_history.h"
#include "storage_replay.hpp"
static const char *repaired_directory;
static uint32_t logged_sequence;
#include "resource_replay.hpp"
static bool initialize_shot_store(ShotStorage &s, bool startup) {
    return coffee_db_start(&s.db, s.query, &s.retry_at_us, kShotDatabasePath, startup);
}
static uint32_t range_job;
static coffee_log_request_t queued;
extern "C" bool coffee_log_available(){return true;}
extern "C" bool coffee_log_send(const coffee_log_request_t *in) {
    if (queued.job_id) return false;
    queued=*in;
    return true;
}
extern "C" bool coffee_log_receive(coffee_log_request_t *out) {
    if (!queued.job_id) return false;
    *out=queued;
    queued={};
    return true;
}
static void forward_byte(uint8_t byte) {
    coffee_uart_record(0, COFFEE_ORIGIN_MIRRORED, &byte, 1, 1, g_now_us, g_now_us,
                       0, true, true, COFFEE_CAPTURE_COMPLETE);
}
#include "update_replay.hpp"
extern "C" void coffee_storage_wait() { ++idle_waits; }
extern "C" bool coffee_storage_test_finished() {
    coffee_data_plane_status_t snapshot = {};
    assert(coffee_data_plane_status(&snapshot));
    if (cold_start) {
        assert(mount_attempts == 1 && !releases && snapshot.log_pruned_files == 1);
        assert(snapshot.storage_state == 2 && !strcmp(snapshot.storage_error,
            "cannot open capture log"));
        assert(journal_opens == 2 && storage.db.ready);
        return true;
    }
    if (++storage_turns < 12) assert(s_shot_job_queue);
    resource_test::turn(snapshot, storage_turns);
    update_test::turn(storage_turns);
    switch (storage_turns) {
    case 1:
    case 2:
        assert(!storage.db.ready && mount_attempts == 1 && bus_attempts == 1);
        assert(snapshot.storage_state == 2 && strstr(snapshot.storage_error, "mount op=ESP_FAIL"));
        // The two failed task launches precede this first mount failure.
        assert(snapshot.storage_errors == 3 && snapshot.storage_stack_min_free_bytes == 2048);
        // The queued history sample has been drained. The worker is
        // idle even though the failed mount still degrades the media.
        assert(!strcmp(snapshot.storage_operation,"idle") && !stack_warnings);
        free_stack=2047;
        g_now_us += storage_turns == 1 ? 4999999ULL : 1ULL;
        break;
    case 3:
        assert(mount_attempts == 2 && !storage.db.ready && releases == 1);
        assert(stack_warnings == 1 && snapshot.storage_stack_min_free_bytes == 2047);
        free_stack=0;
        assert(snapshot.storage_state == 2 && strstr(snapshot.storage_error, "info op=ESP_FAIL errno=5 card=ESP_OK"));
        // A failed mount still drains the bounded raw history. Exercise
        // the actual producer and check the queue on both sides of the turn.
        for (unsigned i = 0; i < 4; ++i) forward_byte(0x41);
        assert(storage_status().storage_queue_depth == 4);
        g_now_us += 4999999ULL; // relative to the end of the failed attempt
        break;
    case 4:
        assert(mount_attempts == 2 && idle_waits == 3);
        assert(!snapshot.storage_queue_depth && snapshot.storage_queue_high_water == 4);
        ++g_now_us;
        break;
    case 5:
        assert(mount_attempts == 3 && !storage.db.ready && releases == 1);
        assert(snapshot.storage_state == 1 && !snapshot.storage_error[0]);
        assert(snapshot.storage_errors == 4 && snapshot.storage_stack_min_free_bytes == 0);
        assert(!strcmp(snapshot.storage_operation,"idle"));
        free_stack=4096;
        assert(journal_opens == 2);
        assert(storage.retry_at_us == g_now_us + 5000000ULL);
        kShotDataDirectory = repaired_directory;
        break;
    case 6:
        // A live shot defers even an overdue flush.
        assert(!flushes && !storage.db.ready);
        s_pump.state.shot_active = 0;
        s_recipes.seed_status().request.valid = 1;
        s_recipes.seed_status().request.requested_us = g_now_us;
        strcpy(s_recipes.seed_status().request.shot_id, "waiting-for-input");
        s_status.touch_input_available = true;
        for (int i = 0; i < COFFEE_TOUCH_EVENT_CAPACITY + 3; ++i) {
            coffee_touch_event_t event = {};
            event.x = i;
            assert(coffee_touch_store_locked(&event));
        }
        {
            assert(coffee_layout_open());
            coffee_display_ui_command_t frame = {};
            frame.opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
            assert(coffee_data_plane_display_ui_submit_for_geometry(&frame, 1, nullptr, 0));
        }
        break;
    case 7:
        assert(!flushes);
        assert(snapshot.native_request_valid && !strcmp(snapshot.native_request_shot_id, "waiting-for-input"));
        assert(snapshot.native_request_requested_monotonic_us == s_recipes.status().request.requested_us);
        assert(snapshot.touch_input_available && snapshot.touch_events_overwritten == 3);
        assert(snapshot.display_ui_available && !snapshot.display_ui_stale && snapshot.display_sampled_at_us == g_now_us);
        s_status.touch_input_available = false;
        coffee_test_panel_invalidate();
        s_recipes.seed_status().request = {};
        forward_byte(0x42);
        logged_sequence = coffee_uart_capture_cutoff();
        {
            const uint8_t generated = 0x43;
            coffee_uart_record(1, COFFEE_ORIGIN_GENERATED, &generated, 1, 1, 0,
                               g_now_us, 0, true, true, COFFEE_CAPTURE_COMPLETE);
        }
        assert(storage_status().storage_queue_depth == 2);
        break;
    case 8:
        assert(flushes == 1 && !storage.db.ready && !snapshot.storage_queue_depth);
        assert(!snapshot.native_request_valid && !snapshot.native_request_shot_id[0]);
        assert(!snapshot.touch_input_available && snapshot.display_ui_stale);
        assert(snapshot.log_files==2 && snapshot.active_path[0]);
        range_job=coffee_data_plane_request_log_range(snapshot.active_path,0,4096);
        assert(range_job);

        g_now_us += 999999ULL;
        break;
    case 9:
        assert(flushes == 1);
        {
            coffee_data_job_t result={};
            assert(coffee_data_plane_job(range_job,&result));
            assert(result.state==2 && result.eof && result.length>0);
            std::string line(reinterpret_cast<char *>(result.bytes),result.length);
            const auto newline = line.find('\n');
            assert(newline < line.size() - 1 && line.find('\n', newline + 1) == line.size() - 1);
            const auto mirrored = line.substr(0, newline);
            const auto generated = line.substr(newline + 1);
            assert(mirrored.find("\"origin\":\"mirrored\"") != std::string::npos);
            assert(mirrored.find("\"hex\":\"42\"") != std::string::npos);
            assert(mirrored.find("\"sequence\":" + std::to_string(logged_sequence) + ",") != std::string::npos);
            assert(generated.find("\"origin\":\"generated\"") != std::string::npos);
            assert(generated.find("\"hex\":\"43\"") != std::string::npos);
            assert(generated.find("\"sequence\":" + std::to_string(logged_sequence + 1) + ",") != std::string::npos);
            // The shot keeps client a's metadata. A later UART record
            // belongs to the replacement workspace that is now attached.
            assert(line.find("\"runtime_id\":\"b\"") != std::string::npos);
            assert(line.find("\"profile_revision\":\"profile\"") != std::string::npos);
            assert(line.find("\"firmware_revision\":\"firmware\"") != std::string::npos);
            assert(line.find("\"transport_revision\":\"transport\"") != std::string::npos);
            assert(result.length==snapshot.log_total_bytes);
        }
        g_now_us += 4000000ULL;
        break;
    case 10:
        assert(flushes == 2 && !storage.db.ready);
        ++g_now_us;
        break;
    case 11:
        assert(storage.db.ready && !storage.retry_at_us);
        break;
    case 12:
        assert(!s_shot_job_queue && idle_waits == 9);
        assert(stack_samples>4 && stack_warnings==1 && snapshot.storage_stack_min_free_bytes==0);
        return true;
    default: abort();
    }
    return false;
}
static void telemetry_mark_stop_input_gap(TelemetryState *, uint64_t) {}
static void feed_lcc(TelemetryState *, const uint8_t *, size_t, uint64_t) {}
''' + production_helpers + r'''
static coffee_shot_loss_t pending_loss() {
    coffee_shot_loss_t out = {};
    coffee_loss_snapshot(&out);
    return out;
}
static bool has_loss() { return pending_loss().revision != 0; }
extern "C" int64_t esp_timer_get_time(void) { return now_us(); }
extern "C" void *coffee_data_plane_take_brew_scratch(void) {
    // The host schedules one brew turn per call. Retain the same token
    // across turns, just as the real worker does across waits.
    static void *token = coffee_boot_take_brew();
    assert(token && token == s_brew_pump_decision);
    return token;
}

static bool drain_shots(ShotStorage &owner, bool mounted) {
    return coffee_storage_test_drain(&owner, mounted);
}

static bool read_thermal(coffee_temperature_learning_runtime_status_t *out) {
    coffee_brew_runtime_snapshot_t snapshot = {};
    if (!coffee_data_plane_brew_runtime_snapshot(&snapshot)) return false;
    *out = snapshot.temperature_learning;
    return true;
}

static void learning_receipt_case() {
    coffee_shot_request_t first = {}, second = {}, reset = {};
    reset.kind = COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET;
    s_shot_job_queue = &first;
    const auto one = coffee_data_plane_shot_submit(&reset);
    s_shot_job_queue = &second;
    const auto two = coffee_data_plane_shot_submit(&reset);
    assert(one && two && one != two);
    assert(first.submitted_at_us == now_us() && first.job_id == one);
    coffee_stop_learning_runtime_status_t stop = {};
    assert(coffee_data_plane_stop_learning_status(&stop) && stop.pending);
    s_shot_job_queue = &first;
    assert(coffee_storage_test_query(&storage) && job_status(one).state == 2);
    assert(coffee_data_plane_stop_learning_status(&stop) && stop.pending);
    s_shot_job_queue = &second;
    assert(coffee_storage_test_query(&storage) && job_status(two).state == 2);
    assert(coffee_data_plane_stop_learning_status(&stop) && !stop.pending);

    coffee_shot_request_t stats = {};
    stats.kind = COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE;
    stats.payload.statistics_page.from_utc_us = 100;
    stats.payload.statistics_page.to_utc_us = 200;
    stats.limit = 2;
    s_shot_job_queue = &first;
    const auto page = coffee_data_plane_shot_submit(&stats);
    assert(page && job_status(page).kind == 6 && first.limit == 2);
    assert(first.payload.statistics_page.from_utc_us == 100 &&
           first.payload.statistics_page.to_utc_us == 200);
    stats.payload.statistics_page.to_utc_us = 100;
    assert(!coffee_data_plane_shot_submit(&stats));
    assert(coffee_storage_test_query(&storage) && job_status(page).state == 2);

    reject_request = true;
    s_shot_job_queue = &first;
    const auto failed = coffee_data_plane_shot_submit(&reset);
    assert(failed && job_status(failed).state == 3);
    assert(coffee_data_plane_stop_learning_status(&stop) && !stop.pending);
    assert(!strcmp(stop.error, "shot storage job queue is full"));
    coffee_temperature_learning_runtime_status_t model = {};
    assert(read_thermal(&model));
    const auto before = model.reset_epoch;
    coffee_shot_request_t temperature = {};
    temperature.kind = COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
    const auto rejected = coffee_data_plane_shot_submit(&temperature);
    assert(rejected && job_status(rejected).state == 3);
    assert(read_thermal(&model) &&
           model.reset_pending && !model.pending && model.reset_epoch != before &&
           !strcmp(model.error,"shot storage job queue is full"));
    reject_request = false;
    const auto admitted = coffee_data_plane_shot_submit(&temperature);
    assert(admitted && read_thermal(&model));
    assert(model.pending && model.reset_pending && !model.error[0]);
    // The first reset can finish after a second submission failed.
    // The first receipt must not clear the newer reset fence or error.
    reject_request = true;
    const auto late = coffee_data_plane_shot_submit(&temperature);
    assert(late && late != admitted && job_status(late).state == 3);
    reject_request = false;
    assert(coffee_storage_test_query(&storage) && job_status(admitted).state == 2);
    assert(read_thermal(&model) &&
           !model.pending && model.reset_pending && model.loaded &&
           !strcmp(model.error,"shot storage job queue is full"));
    s_shot_job_queue = &first;
    const auto retry = coffee_data_plane_shot_submit(&temperature);
    assert(retry && coffee_storage_test_query(&storage) && job_status(retry).state == 2);
    assert(read_thermal(&model) &&
           !model.pending && !model.reset_pending && !model.error[0] && model.loaded);

    assert(!coffee_data_plane_shot_submit(&temperature));
    assert(read_thermal(&model) &&
           !strcmp(model.error, "temperature learning reset unavailable"));

    s_shot_job_queue = &first;
    const auto recovered = coffee_data_plane_shot_submit(&temperature);
    assert(recovered && coffee_storage_test_query(&storage) && job_status(recovered).state == 2);
    assert(read_thermal(&model) && !model.reset_pending && !model.error[0]);

    // A profile write can own the descriptor itself. Exercise both
    // synchronous consumption before send returns and queue refusal.
    struct Write {
        coffee_profile_write_t profile;
        coffee_shot_request_t descriptor;
    };
    for (int refuse = 0; refuse <= 1; ++refuse) {
        auto *w = static_cast<Write *>(calloc(1,sizeof(Write)));
        assert(w);
        w->descriptor.kind = COFFEE_SHOT_REQUEST_RECIPE_CREATE;
        w->descriptor.recipe.profile = &w->profile;
        reject_request = refuse;
        consume_immediately = true;
        s_shot_job_queue = &first;
        const auto id = coffee_data_plane_shot_submit(&w->descriptor);
        assert(id && job_status(id).kind == 5 && job_status(id).state == 3);
    }
    reject_request = consume_immediately = false;
    s_shot_job_queue = nullptr;
}

static int reject_reset(void *context) {
    auto &id = *static_cast<uint32_t *>(context);
    if (!id) {
        coffee_shot_request_t reset = {};
        reset.kind = COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
        reject_request = true;
        id = coffee_data_plane_shot_submit(&reset);
        reject_request = false;
    }
    return 0;
}

static bool shot_query_owner_notification_case() {
    s_shot_event_queue = nullptr;
    char directory[] = "/tmp/coffee-shot-query-wake-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    char missing[320];
    snprintf(missing, sizeof(missing), "%s/absent/child", directory);
    kShotDataDirectory = missing;
    kShotDatabasePath = path;
    stage_count = 0;
    portENTER_CRITICAL(&s_lock);
    coffee_storage_bind_locked();
    portEXIT_CRITICAL(&s_lock);
    assert(!strcmp(storage_status().shot_store_error, "starting"));
    const auto wakes_before = s_query_ui_wake_calls;
    assert(!initialize_shot_store(storage, true));
    assert(s_query_ui_wake_calls == wakes_before+1);
    assert(!initialize_shot_store(storage, false));
    assert(s_query_ui_wake_calls == wakes_before+1);
    assert(!storage.db.ready && storage.retry_at_us == now_us() + 5000000ULL);
    assert(stage_count == 2 && !strcmp(stages[0].name,"sqlite_directory_enter") &&
           !strcmp(stages[1].name,"sqlite_directory_returned") &&
           !strcmp(stages[1].status,"degraded") && stages[1].failed);
    coffee_temperature_learning_runtime_status_t cold = {};
    assert(read_thermal(&cold) && !cold.loaded &&
           !strcmp(cold.error,storage_status().shot_store_error) &&
           !strncmp(cold.error,"database directory: errno ",26));
    kShotDataDirectory = directory;
    stage_count = 0;
    assert(initialize_shot_store(storage, true));
    assert(s_query_ui_wake_calls == wakes_before+2);
    assert(storage.db.ready && !storage.retry_at_us && storage_status().shot_store_state == 1 &&
           !storage_status().shot_store_error[0]);
    const char *expected[] = {"sqlite_directory_enter", "sqlite_open_migration_enter",
        "sqlite_open_migration_returned", "sqlite_selected_recipe_enter", "sqlite_store_ready"};
    assert(stage_count == 5);
    for (size_t i = 0; i < stage_count; ++i) {
        assert(!strcmp(stages[i].name, expected[i]) && !stages[i].failed);
        assert(!strcmp(stages[i].status, i == 2 || i == 4 ? "ok" : "enter"));
    }
    assert(read_thermal(&cold) && cold.loaded && !cold.error[0]);
    assert(initialize_shot_store(storage, true) && stage_count == 5);
    auto *seed = static_cast<sqlite3 *>(coffee_shot_store_test_db(&storage.db));
    // The row passes SQLite's schema checks but cannot fit Coffee's
    // profile key. Validation revokes the connection during restore.
    assert(sqlite3_exec(seed, "INSERT INTO stop_learning_state VALUES"
        "(1,1,1,hex(zeroblob(192)),0,'')", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&storage.db);
    stage_count = 0;
    assert(!initialize_shot_store(storage, true));
    assert(!storage.db.ready && storage.retry_at_us == now_us() + 5000000ULL);
    assert(storage_status().shot_store_state == 2 && strstr(storage_status().shot_store_error, "validate stop"));
    assert(stage_count == 5 && stages[4].failed && !strcmp(stages[4].status, "degraded"));
    coffee_stop_learning_runtime_status_t invalid = {};
    assert(coffee_data_plane_stop_learning_status(&invalid) && !invalid.loaded);
    assert(read_thermal(&cold) && !cold.loaded);
    assert(coffee_shot_store_open(&storage.db, path) == SQLITE_OK);
    seed = static_cast<sqlite3 *>(coffee_shot_store_test_db(&storage.db));
    assert(sqlite3_exec(seed, "DELETE FROM stop_learning_state", nullptr, nullptr, nullptr) == SQLITE_OK);
    coffee_shot_store_close(&storage.db);
    // Exercise the real task entry and clock deadlines. A queued request
    // survives failed mount, remount and the first database restoration.
    static char query_json[COFFEE_SHOT_JOB_RESULT_MAX] = {};
    storage.json = query_json;
    coffee_shot_request_t pending = {}, mount_request = {};
    pending.kind = COFFEE_SHOT_REQUEST_RECIPE_PAGE;
    pending.limit = 8;
    s_shot_job_queue = &mount_request;
    const auto pending_job = coffee_data_plane_shot_submit(&pending);
    assert(pending_job && job_status(pending_job).state == 1);
    stage_count = 0;
    // Mount fails twice. The filesystem then appears with an
    // inaccessible SQLite directory until after the first open.
    s_pump.state.shot_active = 1;
    s_recipes.seed_status().request.valid = 0;
    repaired_directory = directory;
    int32_t history_error;
    assert(coffee_history_set(true, &history_error) && !history_error);
    resource_test::start(directory);
    kShotDataDirectory = missing;
    StorageDriver driver = {kStorageIoBufferBytes, COFFEE_SHOT_QUERY_BYTES, &storage};
    coffee_storage_task(&driver);
    coffee_data_plane_status_t snapshot={};
    assert(coffee_data_plane_status(&snapshot) && snapshot.active_path[0]);
    assert(!unlink((resource_test::root+"/"+snapshot.active_path).c_str()));
    assert(!driver.context && mount_attempts == 3 && storage_turns == 12 &&
           !s_shot_job_queue && job_status(pending_job).state == 2);
    assert(stage_count == 4 && !strcmp(stages[3].name,"storage_initialization_returned") &&
           stages[3].failed && !storage.retry_at_us && storage.db.ready);
    coffee_storage_task(&driver);
    assert(storage_turns == 12);
    learning_receipt_case();
    reset_job_slots();
    s_query_ui_wake_calls = 0;
    s_query_ui_wake_pending = false;
    s_query_ui_observed_job_id = coffee_job_fixture(5, 1);
    coffee_shot_request_t request = {};
    request.kind = COFFEE_SHOT_REQUEST_RECIPE_PAGE;
    request.job_id = s_query_ui_observed_job_id;
    request.limit = 8;
    s_shot_job_queue = &request;
    assert(!drain_shots(storage, false) && s_shot_job_queue);
    // A reset cancels any in-flight calibration without returning an
    // old model. A pending query must survive until the next turn.
    coffee_shot_event_t close = {};
    close.type = COFFEE_SHOT_EVENT_THERMAL;
    close.thermal.phase = COFFEE_SHOT_THERMAL_CLOSE;
    strcpy(close.start.id, "pending-fit");
    strcpy(close.start.recipe_id, "standard");
    close.start.recipe_revision = 1;
    assert(coffee_db_fit_begin(&storage.db, &storage.query, sizeof(storage.query), &close));
    // A redundant startup cannot borrow the query slot during a fit.
    const auto checkpoints_before = stage_count;
    assert(initialize_shot_store(storage, true) && stage_count == checkpoints_before);
    assert(coffee_db_fit_pending(&storage.db));
    // A competing request receives a busy receipt without clobbering
    // the fit or the queued request. Its wake belongs to that request.
    auto busy = request;
    busy.job_id = coffee_job_fixture(5, 1);
    assert(coffee_db_query(&storage.db, &busy, &storage.query, storage.json,
                           &storage.retry_at_us) == SQLITE_BUSY);
    assert(job_status(busy.job_id).state == 3 && job_status(request.job_id).state == 1);
    assert(s_query_ui_wake_calls == 1 && s_query_ui_wake_pending);
    s_query_ui_wake_calls = 0;
    s_query_ui_wake_pending = false;
    // Interrupt the fit inside a real SQL call. The late calculation
    // must not write a new model or hide the queue refusal.
    coffee_temperature_learning_state_t after = {};
    auto *connection = static_cast<sqlite3 *>(coffee_shot_store_test_db(&storage.db));
    // The slot is reserved, so use the already published revision.
    coffee_temperature_learning_runtime_status_t live = {};
    assert(read_thermal(&live) && live.loaded && !live.reset_pending);
    const auto previous = live.revision;
    uint32_t rejected = 0;
    auto interrupt = [](unsigned, void *ctx, void *, void *) { return reject_reset(ctx); };
    assert(sqlite3_trace_v2(connection, SQLITE_TRACE_STMT, interrupt, &rejected) == SQLITE_OK);
    assert(drain_shots(storage, true));
    assert(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
    assert(rejected && job_status(rejected).state == 3);
    assert(read_thermal(&live) && live.reset_pending && !live.pending &&
           !strcmp(live.error, "shot storage job queue is full"));
    assert(coffee_shot_store_temperature_learning_load(&storage.db, &after) == SQLITE_OK);
    assert(after.revision == previous && !after.thermal_fit_shot_id[0]);
    assert(!coffee_db_fit_pending(&storage.db) && s_shot_job_queue && !s_query_ui_wake_calls);
    // A read used to start after four writes even with a backlog.
    // Complete start metadata makes these real SQLite purges. Rejected
    // records would cause a health wake before the query has run.
    FakeQueue incoming = {};
    incoming.capacity = 8;
    for (unsigned i = 0; i < 5; ++i) {
        coffee_shot_event_t cancel = {};
        cancel.type = COFFEE_SHOT_EVENT_DISCARD;
        snprintf(cancel.start.id, sizeof(cancel.start.id), "cancel-%u", i);
        strcpy(cancel.start.recipe_id, "unspecified");
        cancel.start.recipe_revision = 1;
        strcpy(cancel.start.runtime_id, "runtime");
        strcpy(cancel.start.firmware_revision, "firmware");
        strcpy(cancel.start.profile_revision, "profile");
        assert(xQueueSend(&incoming, &cancel, 0));
    }
    s_shot_event_queue = &incoming;
    assert(drain_shots(storage, true));
    assert(incoming.count == 1 && s_shot_job_queue && !s_query_ui_wake_calls);
    assert(!has_loss() && !storage_status().shot_store_error[0]);
    assert(drain_shots(storage, true));
    assert(!incoming.count);
    s_shot_event_queue = nullptr;
    assert(!s_shot_job_queue);
    if (!s_query_ui_wake_pending || s_query_ui_wake_calls != 1 ||
        s_query_ui_observed_state != 2 || s_query_ui_observed_length == 0 ||
        !s_query_ui_observed_payload || job_status(request.job_id).state != 2) {
        fprintf(stderr, "shot query success did not publish before UI wake\n");
        return false;
    }
    s_query_ui_wake_pending = false;
    const uint32_t consumed_success_wakes = s_query_ui_wake_calls;
    if (job_status(request.job_id).state != 2 ||
        s_query_ui_wake_calls != consumed_success_wakes ||
        s_query_ui_wake_pending) return false;

    // If the reset races the commit itself the file may already have
    // advanced. The committed fit must still leave the newer fence,
    // error and live model intact until a reset can be retried.
    coffee_shot_request_t reset = {}, queued = {};
    reset.kind = COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET;
    s_shot_job_queue = &queued;
    const auto restored = coffee_data_plane_shot_submit(&reset);
    assert(restored && coffee_storage_test_query(&storage) && job_status(restored).state == 2);
    assert(read_thermal(&live) && !live.reset_pending && !live.error[0]);
    const auto restored_revision = live.revision;
    rejected = 0;
    s_shot_job_queue = &queued;
    assert(coffee_db_fit_begin(&storage.db, &storage.query, sizeof(storage.query), &close));
    sqlite3_commit_hook(connection, reject_reset, &rejected);
    assert(drain_shots(storage, true));
    sqlite3_commit_hook(connection, nullptr, nullptr);
    s_shot_job_queue = nullptr;
    assert(rejected && job_status(rejected).state == 3 && !coffee_db_fit_pending(&storage.db));
    assert(read_thermal(&live) && live.reset_pending && !live.pending &&
           live.revision == restored_revision && !live.thermal_fit_shot_id[0] &&
           !strcmp(live.error, "shot storage job queue is full"));
    assert(coffee_shot_store_temperature_learning_load(&storage.db, &after) == SQLITE_OK);
    assert(after.revision > restored_revision && !strcmp(after.thermal_fit_shot_id, close.start.id));

    coffee_shot_store_close(&storage.db);
    s_query_ui_wake_pending = false;
    s_query_ui_observed_job_id = coffee_job_fixture(5, 1);
    s_query_ui_observed_state = 0;
    s_query_ui_observed_length = 0;
    s_query_ui_observed_payload = false;
    s_query_ui_observed_error[0] = '\0';
    const uint32_t wakes_before_error = s_query_ui_wake_calls;
    request.job_id = s_query_ui_observed_job_id;
    coffee_db_query(&storage.db, &request, &storage.query, storage.json, &storage.retry_at_us);
    if (!s_query_ui_wake_pending ||
        s_query_ui_wake_calls != wakes_before_error + 1U ||
        s_query_ui_observed_state != 3 ||
        strcmp(s_query_ui_observed_error,
               "shot database is unavailable") != 0 ||
        job_status(request.job_id).state != 3) {
        fprintf(stderr, "shot query error did not publish before UI wake\n");
        return false;
    }

    storage.json = nullptr;
    reset_job_slots();
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static void publish_and_brew_step(TelemetryState *state) {
    publish_shot_live_status(state);
    coffee_brew_runtime_snapshot_t snapshot = {};
    if (!coffee_data_plane_brew_runtime_snapshot(&snapshot)) return;
    snapshot.input.now_us = g_now_us;
    coffee_brew_pump_decision_status_t decision = {};
    (void)coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &decision);
    publish_shot_live_status(state);
}

static bool stale_brew_owner_observation_fence_case() {
    s_status = {};
    s_pump.state = {};
    s_pump.model = {};
    s_pump.model_revision = 0U;
    s_pump.generation = 1U;
    s_brew_input = {};
    s_brew_observations = BrewObservationOwner{};
    reset_brew_decision_scratch();
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    coffee_pump_flow_learning_state_default(
        &s_pump.state.flow_settings, &s_pump.prior);
    if (!coffee_pump_strength_flow_configure(
            &s_pump.state, true, 0U, s_pump.state.flow_revision))
        return false;
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    snprintf(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id), "fence-recipe");
    s_recipes.seed_selected().recipe.revision = 1U;
    s_recipes.seed_selected().recipe.pump_strength_percent = 75U;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.target_time_s = 30.0f;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }

    coffee_brew_runtime_snapshot_t snapshot = {};
    snapshot.input.now_us = 5000000U;
    snapshot.input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    snapshot.input.timer_known = 1U;
    snapshot.input.steam_mode_known = 1U;
    snapshot.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snapshot.shot_live.start_monotonic_us = 4000000U;
    snapshot.shot_live.shot_scale_epoch = 1U;
    snapshot.shot_live.scale_flow_epoch = 1U;
    snprintf(snapshot.shot_live.shot_id,
             sizeof(snapshot.shot_live.shot_id), "fence-shot");
    snapshot.pump_recipe.valid = 1U;
    snapshot.pump_recipe.pump_strength_percent = 75U;
    snapshot.pump_recipe.recipe_revision = 1U;
    snapshot.pump_recipe.target_output_g = 36.0f;
    snapshot.pump_recipe.target_time_s = 30.0f;
    snprintf(snapshot.pump_recipe.shot_id,
             sizeof(snapshot.pump_recipe.shot_id), "fence-shot");
    snprintf(snapshot.pump_recipe.recipe_id,
             sizeof(snapshot.pump_recipe.recipe_id), "fence-recipe");
    snapshot.pump_measurements.captured_us = snapshot.input.now_us;
    snapshot.pump_measurements.pressure_received_us = snapshot.input.now_us;
    snapshot.pump_measurements.pressure_sequence = 1U;
    snapshot.pump_measurements.filtered_pressure_mbar = 2500;
    snapshot.pump_measurements.pressure_valid = 1U;
    snapshot.pump_measurements.pressure_fresh = 1U;
    s_brew_observations.begin_stop_input_run_locked(3U,
        snapshot.input.now_us, 0U);
    const BrewObservationStopRun stop_run =
        s_brew_observations.stop_input_run_locked();
    snapshot.stop_input_run_generation = stop_run.run_generation;
    snapshot.stop_input_lifecycle_epoch = stop_run.lifecycle_epoch;
    s_brew_pump_measurements = snapshot.pump_measurements;
    s_brew_input = snapshot.input;
    s_status.shot_live = snapshot.shot_live;
    publish_test_observation(snapshot);
    s_test_brew_snapshot = &snapshot;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_bump_measurement_on_exit = true;
    coffee_brew_pump_decision_status_t decision = {};
    const bool stale_accepted =
        coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &decision);
    s_test_bump_measurement_on_exit = false;
    s_test_brew_snapshot = nullptr;
    if (stale_accepted || s_pump.state.shot_active ||
        !s_brew_pump_decision->candidate.shot_active ||
        strcmp(s_brew_pump_decision->candidate.shot_id, "fence-shot") != 0)
        return false;

    snapshot.pump_measurements = current_owner_pump_measurements();
    publish_test_observation(snapshot);
    // Both the next recipe selection and the shot start invalidate idle requests.
    // Copying the candidate wholesale would lose the edit and the worker receipt.
    const uint32_t previous_idle = s_pump.state.idle_generation;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_edit_recipe_on_exit = true;
    const bool current_accepted =
        coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &decision);
    if (!current_accepted || !s_pump.state.shot_active ||
        s_pump.state.idle_generation != previous_idle + 2U ||
        strcmp(s_pump.state.selected_recipe_id, "next") != 0 ||
        !s_pump.state.acknowledged_valid || s_pump.state.acknowledged_percent != 42U ||
        strcmp(s_pump.state.shot_id, "fence-shot") != 0) return false;

    const uint8_t drive_before_manual_stop = s_pump.state.desired_percent;
    s_test_brew_snapshot = &snapshot;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_publish_manual_stop_on_exit = true;
    const bool stale_drive_committed =
        coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &decision);
    s_test_publish_manual_stop_on_exit = false;
    s_test_brew_snapshot = nullptr;
    if (stale_drive_committed ||
        s_pump.state.desired_percent != drive_before_manual_stop ||
        !s_brew_input.brew_button ||
        s_brew_input.brew_rise_rx_us <= snapshot.shot_live.start_monotonic_us)
        return false;

    const coffee_brew_runtime_snapshot_t stopped = current_owner_observation();
    snapshot.input = stopped.input;
    snapshot.pump_measurements = stopped.pump_measurements;
    publish_test_observation(snapshot);
    if (!coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &decision) ||
        s_pump.state.desired_percent != drive_before_manual_stop) return false;

    // A stop suppresses flow, but a preinfusion update can still be outstanding.
    // If telemetry moves on, that update must also wait for a fresh observation.
    assert(coffee_preinfusion_begin(&s_pump.state.preinfusion, true, 30, 3000,
                                    1.0f, snapshot.shot_live.start_monotonic_us));
    assert(coffee_preinfusion_fail(&s_pump.state.preinfusion,
                                   COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT));
    s_test_brew_snapshot = &snapshot;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_bump_measurement_on_exit = true;
    const bool stale_phase = coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &decision);
    s_test_bump_measurement_on_exit = false;
    s_test_brew_snapshot = nullptr;
    return !stale_phase && s_brew_pump_decision->result.preinfusion_changed &&
        !s_brew_pump_decision->result.flow_candidate_valid;
}

static bool configure_capture(bool enabled) {
    int32_t error = 0;
    return coffee_flow_set(enabled, &error) && !error;
}

static bool pressure_limiting_preserves_observations_and_output_priority(bool capture) {
    assert(configure_capture(capture));
    reset_brew_decision_scratch();
    s_pump.state = {};
    s_pump.model = {};
    s_pump.prior = {};
    s_brew_input = {};
    s_status = {};
    s_brew_observations = BrewObservationOwner{};
    s_pump.generation = 1U;
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    coffee_pump_flow_settings_t settings = {};
    coffee_pump_flow_settings_default(&settings);
    settings.enabled = 1U;
    settings.max_pressure_mbar = 9000U;
    settings.handoff_pressure_mbar = 4000U;
    settings.delay_ms = 1000U;
    coffee_pump_flow_learning_state_default(&settings, &s_pump.prior);
    if (!coffee_pump_strength_flow_configure_settings(
            &s_pump.state, &settings, s_pump.state.flow_revision))
        return false;
    s_pump.model.flow_valid = 1U;
    s_pump.model.pressure_valid = 1U;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        s_pump.model.flow_cg_s[index] =
            static_cast<uint16_t>((index + 1U) * 100U);
        s_pump.model.pressure_mbar[index] =
            static_cast<uint16_t>((index + 1U) * 1000U);
    }
    s_pump.model_revision = 1U;

    coffee_brew_runtime_snapshot_t snapshot = {};
    snapshot.input.now_us = 2000000U;
    snapshot.input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    snapshot.input.timer_known = 1U;
    snapshot.input.steam_mode_known = 1U;
    snapshot.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snapshot.shot_live.start_monotonic_us = 1000000U;
    snapshot.shot_live.shot_scale_epoch = 1U;
    snapshot.shot_live.scale_flow_epoch = 1U;
    snprintf(snapshot.shot_live.shot_id,
             sizeof(snapshot.shot_live.shot_id), "pressure-ramp-shot");
    snapshot.pump_recipe.valid = 1U;
    snapshot.pump_recipe.pump_strength_percent = 75U;
    snapshot.pump_recipe.recipe_revision = 1U;
    snapshot.pump_recipe.target_output_g = 36.0f;
    snapshot.pump_recipe.target_time_s = 30.0f;
    snprintf(snapshot.pump_recipe.shot_id,
             sizeof(snapshot.pump_recipe.shot_id), "pressure-ramp-shot");
    snprintf(snapshot.pump_recipe.recipe_id,
             sizeof(snapshot.pump_recipe.recipe_id), "pressure-ramp");
    snapshot.pump_measurements.captured_us = snapshot.input.now_us;
    snapshot.pump_measurements.pressure_received_us = 1900000U;
    snapshot.pump_measurements.pressure_sequence = 1U;
    snapshot.pump_measurements.filtered_pressure_mbar = 9200;
    snapshot.pump_measurements.pressure_valid = 1U;
    snapshot.pump_measurements.pressure_fresh = 1U;
    s_brew_observations.begin_stop_input_run_locked(7U,
        snapshot.input.now_us, 0U);
    const BrewObservationStopRun stop_run =
        s_brew_observations.stop_input_run_locked();
    snapshot.stop_input_run_generation = stop_run.run_generation;
    snapshot.stop_input_lifecycle_epoch = stop_run.lifecycle_epoch;
    s_brew_pump_measurements = snapshot.pump_measurements;
    s_brew_input = snapshot.input;
    s_status.shot_live = snapshot.shot_live;
    publish_test_observation(snapshot);

    coffee_brew_pump_decision_status_t status = {};
    const bool accepted =
        coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &status);
    if (!(accepted && s_pump.state.shot_active &&
        s_pump.state.flow.pressure_limited &&
        s_pump.state.flow.ramp_complete && status.flow_ramp_complete &&
        s_pump.state.flow.ramp_complete_us == 1900000U)) return false;

    snapshot.shot_live.has_cup_onset = 1U;
    snapshot.shot_live.cup_onset_us = snapshot.shot_live.start_monotonic_us;
    snapshot.shot_live.cup_onset_epoch = 1U;
    auto &measure = snapshot.pump_measurements;
    measure.scale_valid = measure.scale_flow_valid = 1U;
    measure.scale_generation = measure.scale_flow_epoch = 1U;
    measure.reported_flow_cg_s = 120;
    auto step = [&](int32_t pressure_mbar) {
        snapshot.input.now_us += 200000U;
        measure.captured_us = measure.pressure_received_us =
            measure.scale_received_us = snapshot.input.now_us;
        ++measure.pressure_sequence;
        ++measure.scale_sequence;
        measure.filtered_pressure_mbar = pressure_mbar;
        s_pump.state.acknowledged_valid = 1U;
        s_pump.state.acknowledged_percent = s_pump.state.desired_percent;
        s_brew_pump_measurements = measure;
        s_brew_input = snapshot.input;
        s_status.shot_live = snapshot.shot_live;
        publish_test_observation(snapshot);
        return coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision, &snapshot, &status);
    };
    // Establish sustained flow and all delay candidates before limiting again.
    for (unsigned i = 0; i < 60; ++i) assert(step(8300));
    auto &learner = s_brew_pump_decision->flow_learner;
    assert(learner.shot_fit.observations > 0 &&
        s_pump.state.flow.error.received_us != 0U);
    const auto frozen_settings = s_pump.state.flow.settings;
    const auto frozen_prior = s_pump.prior;
    const uint32_t observations_before_limit = learner.shot_fit.observations;
    const uint64_t error_before_limit = s_pump.state.flow.error.received_us;
    // A correction asking for more drive must still lose to the limiter.
    s_pump.state.flow.error.log_ratio = logf(0.5f);
    const uint8_t crossing_drive = s_pump.state.desired_percent;
    for (unsigned i = 0; i < 8; ++i) {
        const uint8_t previous_drive = s_pump.state.desired_percent;
        assert(step(9200)); // Above configured limit, below 9.5 bar OPV exclusion.
        assert(s_pump.state.flow.pressure_limited &&
            s_pump.state.desired_percent < previous_drive &&
            isnan(s_pump.state.flow.predicted_flow_g_s));
        assert(learner.last_pressure_event_us == measure.pressure_received_us &&
            learner.last_history_us == measure.pressure_received_us);
        const auto &last_flow_debug_decision = s_brew_pump_decision->result.debug;
        assert(s_brew_pump_decision->result.debug_valid &&
            last_flow_debug_decision.pressure_sequence == measure.pressure_sequence &&
            (last_flow_debug_decision.flags & COFFEE_PUMP_FLOW_DEBUG_PRESSURE_LIMITED) &&
            (last_flow_debug_decision.flags & COFFEE_PUMP_FLOW_DEBUG_LEARNING_CONTEXT_VALID) &&
            last_flow_debug_decision.flow_error_percent == 0);
    }
    assert(learner.shot_fit.observations > observations_before_limit &&
        s_pump.state.flow.error.received_us > error_before_limit);
    assert(memcmp(&s_pump.state.flow.settings, &frozen_settings,
        sizeof(frozen_settings)) == 0 &&
        memcmp(&s_pump.prior, &frozen_prior, sizeof(frozen_prior)) == 0);
    // OPV samples remain visible in debug/pressure history, but cannot train.
    const uint32_t observations_before_opv = learner.shot_fit.observations;
    const uint64_t error_before_opv = s_pump.state.flow.error.received_us;
    const uint64_t history_before_opv = learner.last_history_us;
    for (unsigned i = 0; i < 3; ++i) {
        assert(step(9600));
        const auto &last_flow_debug_decision = s_brew_pump_decision->result.debug;
        assert(s_brew_pump_decision->result.debug_valid &&
            last_flow_debug_decision.pressure_sequence == measure.pressure_sequence &&
            (last_flow_debug_decision.flags & COFFEE_PUMP_FLOW_DEBUG_PRESSURE_LIMITED) &&
            !(last_flow_debug_decision.flags & COFFEE_PUMP_FLOW_DEBUG_LEARNING_CONTEXT_VALID));
    }
    assert(learner.shot_fit.observations == observations_before_opv &&
        s_pump.state.flow.error.received_us == error_before_opv &&
        learner.last_history_us == history_before_opv &&
        learner.last_pressure_event_us == measure.pressure_received_us);
    snprintf(s_test_override_shot_id, sizeof(s_test_override_shot_id), "%s",
             snapshot.shot_live.shot_id);
    s_test_override_accepted = false;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_issue_override_on_exit = true;
    s_test_brew_snapshot = &snapshot;
    const bool stale_drive_committed = step(9200);
    s_test_issue_override_on_exit = false;
    s_test_brew_snapshot = nullptr;
    assert(!stale_drive_committed && s_test_override_accepted &&
        s_pump.state.active_override &&
        s_pump.state.active_override_percent == 100U &&
        s_pump.state.desired_percent == 100U &&
        s_brew_pump_decision->candidate.desired_percent < crossing_drive);
    assert(step(9200) && s_pump.state.desired_percent < crossing_drive);
    assert(step(8300) && s_pump.state.desired_percent == crossing_drive &&
        s_pump.state.active_override_percent == 100);

    assert(step(9200) && s_pump.state.desired_percent < crossing_drive);
    const uint8_t drive_before_manual_stop = s_pump.state.desired_percent;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_publish_manual_stop_on_exit = true;
    s_test_brew_snapshot = &snapshot;
    const bool stop_raced_drive_committed = step(8300);
    s_test_publish_manual_stop_on_exit = false;
    s_test_brew_snapshot = nullptr;
    assert(!stop_raced_drive_committed &&
        s_pump.state.desired_percent == drive_before_manual_stop &&
        s_brew_pump_decision->candidate.desired_percent == crossing_drive &&
        s_brew_input.brew_button &&
        s_brew_input.brew_rise_rx_us > snapshot.shot_live.start_monotonic_us);
    return true;
}

static void inject_secondary_loss() {
    coffee_shot_event_t secondary = {};
    secondary.type = COFFEE_SHOT_EVENT_SAMPLE;
    secondary.sequence = 2;
    secondary.event_at_us = 8000000;
    snprintf(secondary.start.id, sizeof(secondary.start.id), "interleave-two");
    snprintf(secondary.start.recipe_id,
             sizeof(secondary.start.recipe_id), "unspecified");
    snprintf(secondary.start.runtime_id,
             sizeof(secondary.start.runtime_id), "runtime-queue");
    snprintf(secondary.start.firmware_revision,
             sizeof(secondary.start.firmware_revision), "firmware-q");
    snprintf(secondary.start.profile_revision,
             sizeof(secondary.start.profile_revision), "profile-q");
    secondary.start.recipe_revision = 1;
    secondary.start.metric_definition_revision = 1;
    secondary.start.start_monotonic_us = 3000000;
    secondary.cycle_count = 5;
    secondary.interval_start_us = secondary.start.start_monotonic_us;
    secondary.interval_end_us = secondary.event_at_us;
    coffee_event_lost(&secondary);
}

struct StartContext {
    uint32_t next_id;
    char recipe_id[COFFEE_SHOT_ID_BYTES];
    uint32_t recipe_revision;
};
static bool make_start(void *context, uint64_t at_us,
                       coffee_shot_start_t *start) {
    StartContext *state = static_cast<StartContext *>(context);
    snprintf(start->id, sizeof(start->id), "queue-shot-%u", ++state->next_id);
    snprintf(start->recipe_id, sizeof(start->recipe_id), "%s",
        state->recipe_id[0] == '\0' ? "unspecified" : state->recipe_id);
    start->recipe_revision = state->recipe_revision == 0 ? 1 :
                             state->recipe_revision;
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-queue");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "firmware-q");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile-q");
    start->start_monotonic_us = at_us;
    start->metric_definition_revision = 1;
    return true;
}

static bool persist_queue(FakeQueue *queue) {
    while (queue->count != 0) {
        coffee_shot_event_t event = {};
        if (!xQueueReceive(queue, &event, 0) ||
            !deliver_shot(storage, &event))
            return false;
    }
    return true;
}

static void live_scale_sample(CoffeeShotRecorder *recorder,
                              const uint8_t address[6], uint32_t sequence,
                              uint64_t received_us, int32_t weight_cg,
                              int32_t reported_flow_cg_s = 150) {
    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_SAMPLE;
    event.address_type = 1;
    memcpy(event.address, address, 6);
    event.generation = 1;
    event.scale_sequence = sequence;
    event.received_us = received_us;
    event.weight_cg = weight_cg;
    event.filtered_weight_cg = weight_cg;
    event.reported_flow_cg_s = reported_flow_cg_s;
    event.battery_percent = 70;
    recorder->scale_event(event);
    recorder->advance_scale_watermark(received_us);
    recorder->advance_scale_watermark(received_us);
}

static bool parse_gicar_cycle(TelemetryState *state, bool pressed,
                              uint64_t at_us);
static bool parse_gicar_cycle_at(TelemetryState *state, bool pressed,
                                 uint64_t at_us);
static int pump_sample_percent(const FakeQueue &queue, const char *shot_id,
                               uint16_t sample_index);

enum class LearningCloseRace {
    PRESSURE_REPUBLISH,
    MACHINE_STOP,
    AUTO_STOP_WAIT,
    AUTO_STOP_REVISION_CHANGE,
    MANUAL_OVERRIDE,
};

static bool live_summary_publication_case(bool flow_enabled_first,
        LearningCloseRace close_race) {
    reset_brew_decision_scratch();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;
    s_status = {};
    s_pump.state = {};
    s_pump.model = {};
    s_brew_observations = BrewObservationOwner{};
    s_brew_input = {};
    s_brew_pump_measurements = {};
    s_pump.stop = {};
    s_recipes.seed_status().request = {};
    s_pump.generation = 1U;
    last_control_wake = 0;
    s_pump.model_revision = 0U;
    s_pump.completed[0] = '\0';
    s_pump.revision = UINT32_MAX;
    s_pump.fit = {};
    s_pump.model.flow_valid = 1;
    s_pump.model.pressure_valid = 1;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        s_pump.model.flow_cg_s[index] =
            static_cast<uint16_t>((index + 1U) * 100U);
        s_pump.model.pressure_mbar[index] =
            static_cast<uint16_t>((index + 1U) * 1000U);
    }
    s_pressure_status = {};
    s_pressure_status.bus_available = 1;
    s_pressure_status.connected = 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.filtered_pressure_millibar = 1000;
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    coffee_pump_flow_learning_state_default(&s_pump.state.flow_settings,
        &s_pump.prior);
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    snprintf(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id), "espresso");
    snprintf(s_recipes.seed_selected().recipe.name, sizeof(s_recipes.seed_selected().recipe.name), "Espresso");
    s_recipes.seed_selected().recipe.revision = 2;
    s_recipes.seed_selected().recipe.pump_strength_percent = 72;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.target_time_s = 30.0f;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    if (flow_enabled_first && !coffee_data_plane_pump_flow_configure(
            true, 0, s_pump.state.flow_revision)) return false;
    s_pump.model_revision = s_pump.state.flow_revision;
    if (!coffee_data_plane_pump_strength_override(40, nullptr,
            s_pump.state.idle_generation) ||
        (!flow_enabled_first && !coffee_data_plane_pump_flow_configure(true,
            0, s_pump.state.flow_revision)) ||
        !s_pump.state.idle_request_valid ||
        s_pump.state.desired_percent != 40 ||
        !s_pump.state.flow_enabled) return false;
    TelemetryState state = {};
    if (!parse_gicar_cycle(&state, false, 50000)) return false;
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, address, sizeof(address));
    selected.received_us = 60000;
    state.shot_recorder.scale_event(selected);
    coffee_shot_scale_event_t ready = selected;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.quality_flags = 0;
    ready.received_us = 70000;
    state.shot_recorder.scale_event(ready);
    state.shot_recorder.advance_scale_watermark(ready.received_us);
    uint32_t sequence = 0;
    for (uint64_t at_us = 100000; at_us <= 600000; at_us += 100000)
        live_scale_sample(&state.shot_recorder, address, ++sequence,
                          at_us, 0, 30);
    if (!parse_gicar_cycle(&state, true, 800000)) return false;
    const uint8_t before_brew_owner = s_pump.state.desired_percent;
    publish_shot_live_status(&state);
    if (s_pump.state.shot_active ||
        s_pump.state.desired_percent != before_brew_owner) return false;
    g_now_us = 800100;
    publish_and_brew_step(&state);
    if (!s_pump.state.shot_active || s_pump.state.active_override ||
        s_pump.state.idle_request_valid ||
        s_pump.state.desired_percent != 40 ||
        s_pump.state.flow.base_percent != 40.0f ||
        s_pump.state.flow.manual_suspended) return false;
    live_scale_sample(&state.shot_recorder, address, ++sequence, 900000, 30, 30);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1000000, 30, 30);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1100000, 30, 30);
    coffee_shot_live_summary_t onset_summary = {};
    coffee_shot_stop_scale_sample_t onset_sample = {};
    state.shot_recorder.live_summary(&onset_summary);
    state.shot_recorder.stop_input_scale_sample(&onset_sample);
    if (!onset_summary.has_cup_onset ||
        onset_summary.cup_onset_us != 900000 ||
        onset_summary.scale_flow_epoch == 0 ||
        onset_summary.shot_scale_epoch != onset_summary.scale_flow_epoch ||
        onset_summary.cup_onset_epoch != onset_summary.scale_flow_epoch ||
        !onset_sample.valid || !onset_sample.flow_valid ||
        onset_sample.flow_epoch != onset_summary.scale_flow_epoch ||
        onset_sample.reported_flow_cg_s != 30) return false;
    coffee_shot_live_summary_t started = {};
    state.shot_recorder.live_summary(&started);
    if (started.phase != COFFEE_SHOT_LIVE_MACHINE ||
        started.start_monotonic_us != 800100) return false;
    g_now_us = 1100000;
    s_pressure_status.sample_sequence = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    if (s_status.shot_live.phase != COFFEE_SHOT_LIVE_MACHINE ||
        s_status.shot_live.start_monotonic_us != 800100 ||
        strcmp(s_status.shot_live.shot_id, started.shot_id) != 0) return false;
    if (s_pump.state.desired_percent != 40) return false;
    /* Fresh cup flow below target does not end the pressure ramp. */
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1200000,
                      40, 30);
    g_now_us = 1200000;
    s_pressure_status.sample_sequence = 2;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1300000,
                      50, 30);
    g_now_us = 1300000;
    s_pressure_status.sample_sequence = 3;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    const uint8_t before_epoch_change = s_pump.state.desired_percent;
    if (!s_pump.state.shot_active || s_pump.state.active_override ||
        before_epoch_change != 40 ||
        s_pump.state.flow.base_percent != 40.0f ||
        !s_pump.state.flow.observed_valid ||
        fabsf(s_pump.state.flow.target_g_s - 1.2f) > 0.001f)
        return false;
    for (uint64_t at_us = 1310000; at_us <= 1340000; at_us += 10000) {
        if (!parse_gicar_cycle(&state, false, at_us)) return false;
    }
    if (pump_sample_percent(queue, started.shot_id, 0) !=
        before_epoch_change) return false;
    coffee_shot_scale_event_t tare_request = {};
    tare_request.kind = COFFEE_SHOT_SCALE_QUALITY;
    tare_request.reason = COFFEE_SHOT_SCALE_REASON_TARE_REQUEST;
    tare_request.count = 1;
    tare_request.address_type = 1;
    memcpy(tare_request.address, address, sizeof(address));
    tare_request.received_us = 1350000;
    state.shot_recorder.scale_event(tare_request);
    state.shot_recorder.advance_scale_watermark(tare_request.received_us);
    g_now_us = 1350000;
    s_pressure_status.sample_sequence = 4;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    coffee_shot_live_summary_t tare_summary = {};
    coffee_shot_stop_scale_sample_t tare_sample = {};
    state.shot_recorder.live_summary(&tare_summary);
    state.shot_recorder.stop_input_scale_sample(&tare_sample);
    if (tare_summary.scale_flow_epoch == tare_summary.shot_scale_epoch ||
        tare_sample.flow_valid || !s_pump.state.flow.epoch_invalidated ||
        s_pump.state.desired_percent != before_epoch_change) return false;
    coffee_shot_scale_event_t generation_change = {};
    generation_change.kind = COFFEE_SHOT_SCALE_QUALITY;
    generation_change.reason = COFFEE_SHOT_SCALE_REASON_GENERATION_CHANGE;
    generation_change.quality_flags = COFFEE_SHOT_SCALE_QUALITY_GENERATION_GAP;
    generation_change.count = 1;
    generation_change.address_type = 1;
    memcpy(generation_change.address, address, sizeof(address));
    generation_change.generation = 2;
    generation_change.received_us = 1400000;
    state.shot_recorder.scale_event(generation_change);
    state.shot_recorder.advance_scale_watermark(generation_change.received_us);
    g_now_us = 1400000;
    s_pressure_status.sample_sequence = 5;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    coffee_shot_live_summary_t invalidated_summary = {};
    coffee_shot_stop_scale_sample_t invalidated_sample = {};
    state.shot_recorder.live_summary(&invalidated_summary);
    state.shot_recorder.stop_input_scale_sample(&invalidated_sample);
    if (invalidated_summary.scale_flow_epoch ==
            invalidated_summary.cup_onset_epoch ||
        invalidated_summary.scale_flow_epoch ==
            invalidated_summary.shot_scale_epoch ||
        invalidated_sample.flow_valid ||
        invalidated_sample.flow_epoch == invalidated_summary.scale_flow_epoch ||
        !s_pump.state.flow.epoch_invalidated ||
        s_pump.state.desired_percent != before_epoch_change)
        return false;
    if (!parse_gicar_cycle(&state, false, 1450000) ||
        !parse_gicar_cycle(&state, true, 1500000)) return false;
    g_now_us = 1501000;
    publish_shot_live_status(&state);
    const uint32_t wake_before_learning_completion =
        s_control_owner_wake_calls;
    coffee_brew_runtime_snapshot_t completion_snapshot = {};
    if (!coffee_data_plane_brew_runtime_snapshot(&completion_snapshot)) {
        fprintf(stderr, "learning completion snapshot unavailable\n");
        return false;
    }
    completion_snapshot.input.now_us = g_now_us;
    auto &decision_owner = *s_brew_pump_decision;
    const uint32_t completion_revision =
        decision_owner.flow_learning_revision;
    const auto original_live_settings = s_pump.state.flow_settings;
    auto synthetic_prior = s_pump.prior;
    synthetic_prior.mean_drive_exponent =
        original_live_settings.drive_exponent + 0.2f;
    synthetic_prior.mean_pressure_coefficient_per_bar =
        original_live_settings.pressure_coefficient_per_bar + 0.04f;
    synthetic_prior.delay_ms = original_live_settings.delay_ms + 500U;
    if (!coffee_pump_flow_learning_state_valid(&synthetic_prior) ||
        fabsf(synthetic_prior.mean_drive_exponent -
            original_live_settings.drive_exponent) <= 0.0001f ||
        fabsf(synthetic_prior.mean_pressure_coefficient_per_bar -
            original_live_settings.pressure_coefficient_per_bar) <= 0.0001f ||
        synthetic_prior.delay_ms == original_live_settings.delay_ms)
        return false;
    s_pump.prior = synthetic_prior;
    decision_owner.learning_prior = synthetic_prior;
    const auto learning_prior_before_completion = s_pump.prior;
    const auto &completion_settings = s_pump.state.flow_settings;
    auto &completion_learner = decision_owner.flow_learner;
    coffee_pump_flow_learner_reset(&completion_learner,
        completion_revision, 1U, 1U, &decision_owner.learning_prior,
        &completion_settings);
    uint32_t accepted_samples = 0U;
    for (uint32_t i = 1U; i <= 400U; ++i) {
        const uint64_t at_us = 1000000ULL + 66667ULL * i;
        const int pressure = 2200 + (int)(750.0f * sinf(i * 0.031f));
        const float free_flow = 5.0f + cosf(i * 0.07f);
        (void)coffee_pump_flow_learner_record_prediction(
            &completion_learner, free_flow, pressure, at_us, i,
            completion_revision, 1U, 1U, true, true, false);
        if (i % 2U == 0U && coffee_pump_flow_learner_update(
                &completion_learner, &completion_settings,
                2.4f + 0.4f * sinf(i * 0.051f), at_us, 6000000ULL,
                9500, 10.0f, completion_revision, 1U, 1U, i / 2U,
                true, false)) ++accepted_samples;
    }
    if (accepted_samples == 0U ||
        completion_learner.shot_fit.observations != accepted_samples) {
        fprintf(stderr, "live-summary learner samples=%u fit=%u revision=%u\n",
            accepted_samples, completion_learner.shot_fit.observations,
            completion_revision);
        return false;
    }

    const bool auto_stop_wait_case =
        close_race == LearningCloseRace::AUTO_STOP_WAIT ||
        close_race == LearningCloseRace::AUTO_STOP_REVISION_CHANGE;
    if (auto_stop_wait_case) {
        auto &measurements = completion_snapshot.pump_measurements;
        measurements.auto_stop_pending = 1U;
        measurements.auto_stop_complete = 1U;
        measurements.auto_stop_owner_id = 1234U;
        measurements.auto_stop_run_generation = 3U;
        measurements.auto_stop_lifecycle_epoch = 2U;
        measurements.auto_stop_admitted_us = g_now_us - 15000U;
        s_pump.stop.pending = 1U;
        s_pump.stop.owner_id = 1234U;
        s_pump.stop.run_generation = 3U;
        s_pump.stop.lifecycle_epoch = 2U;
        s_pump.stop.admitted_us = g_now_us - 15000U;
        s_brew_pump_measurements = measurements;
        publish_test_observation(completion_snapshot);
    }
    if (close_race == LearningCloseRace::MANUAL_OVERRIDE)
        snprintf(s_test_override_shot_id, sizeof(s_test_override_shot_id),
                 "%s", started.shot_id);

    const uint32_t pressure_sequence_before =
        completion_snapshot.pump_measurements.pressure_sequence;
    const int32_t pressure_before =
        completion_snapshot.pump_measurements.filtered_pressure_mbar;
    s_brew_pump_measurements = completion_snapshot.pump_measurements;
    s_test_brew_snapshot = &completion_snapshot;
    s_test_stale_measurement_exit = s_test_critical_exits + 1U;
    s_test_bump_measurement_on_exit =
        close_race == LearningCloseRace::PRESSURE_REPUBLISH;
    s_test_publish_machine_stop_on_exit =
        close_race == LearningCloseRace::MACHINE_STOP;
    s_test_clear_auto_stop_complete_on_exit = auto_stop_wait_case;
    s_test_override_accepted = false;
    s_test_issue_override_on_exit =
        close_race == LearningCloseRace::MANUAL_OVERRIDE;
    coffee_brew_pump_decision_status_t completion_status = {};
    const bool first_completion_accepted =
        coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision,
        &completion_snapshot, &completion_status);
    s_test_bump_measurement_on_exit = false;
    s_test_publish_machine_stop_on_exit = false;
    s_test_clear_auto_stop_complete_on_exit = false;
    s_test_issue_override_on_exit = false;
    s_test_brew_snapshot = nullptr;
    bool completion_accepted = first_completion_accepted;
    uint32_t published_revision = completion_revision;
    uint32_t expected_fit_observations = accepted_samples;
    if (close_race == LearningCloseRace::PRESSURE_REPUBLISH) {
        const auto republished = current_owner_pump_measurements();
        if (republished.pressure_sequence != pressure_sequence_before + 1U ||
            republished.filtered_pressure_mbar != pressure_before ||
            !first_completion_accepted) {
            fprintf(stderr, "live-summary republish first=%u seq=%u->%u mbar=%d->%d\n",
                first_completion_accepted, pressure_sequence_before,
                republished.pressure_sequence, pressure_before,
                republished.filtered_pressure_mbar);
            return false;
        }
    } else if (close_race == LearningCloseRace::MACHINE_STOP) {
        if (first_completion_accepted ||
            !s_pump.state.shot_active ||
            s_pump.state.desired_percent ==
                COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT) return false;
        completion_snapshot = {};
        if (!coffee_data_plane_brew_runtime_snapshot(&completion_snapshot) ||
            !completion_snapshot.pump_measurements.machine_stop_observed)
            return false;
        completion_snapshot.input.now_us = g_now_us;
        completion_accepted = coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision,
            &completion_snapshot, &completion_status);
    } else if (auto_stop_wait_case) {
        if (first_completion_accepted ||
            !s_pump.state.shot_active) return false;
        const uint32_t waiting_wakes = s_control_owner_wake_calls;
        const uint32_t wait_count =
            close_race == LearningCloseRace::AUTO_STOP_WAIT ? 3U : 1U;
        for (uint32_t wait_index = 0U; wait_index < wait_count; ++wait_index) {
            completion_snapshot = {};
            if (!coffee_data_plane_brew_runtime_snapshot(&completion_snapshot) ||
                !completion_snapshot.pump_measurements.auto_stop_pending ||
                completion_snapshot.pump_measurements.auto_stop_complete)
                return false;
            completion_snapshot.input.now_us = g_now_us;
            const bool wait_step = coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision,
                &completion_snapshot, &completion_status);
            coffee_pump_flow_shot_fit_t waiting_fit = {};
            const bool found_while_waiting = coffee_data_plane_pump_flow_shot_fit(
                started.shot_id, completion_revision, &waiting_fit);
            coffee_pump_strength_status_t waiting_status = {};
            if (!wait_step || !s_pump.state.shot_active ||
                s_control_owner_wake_calls != waiting_wakes ||
                found_while_waiting ||
                !coffee_data_plane_pump_strength_status(&waiting_status) ||
                !waiting_status.shot_active ||
                memcmp(&waiting_status.flow_learning_state,
                       &learning_prior_before_completion,
                       sizeof(learning_prior_before_completion)) != 0)
                return false;
        }

        if (close_race == LearningCloseRace::AUTO_STOP_REVISION_CHANGE) {
            const uint32_t old_model_revision = s_pump.model_revision;
            // Publish a newer model between wait ticks; the next production
            // decision must drop the pending result from the prior model.
            portENTER_CRITICAL(&s_lock);
            s_pump.model.pressure_mbar[0] = 1100U;
            ++s_pump.model_revision;
            if (++s_pump.generation == 0U)
                s_pump.generation = 1U;
            portEXIT_CRITICAL(&s_lock);
            if (s_pump.model_revision == old_model_revision) return false;
            expected_fit_observations = 0U;
            completion_snapshot = {};
            if (!coffee_data_plane_brew_runtime_snapshot(&completion_snapshot))
                return false;
            completion_snapshot.input.now_us = g_now_us;
            const bool revision_wait = coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision,
                &completion_snapshot, &completion_status);
            coffee_pump_flow_shot_fit_t stale_fit = {};
            coffee_pump_strength_status_t revision_status = {};
            if (!revision_wait || !s_pump.state.shot_active ||
                coffee_data_plane_pump_flow_shot_fit(
                    started.shot_id, completion_revision, &stale_fit) ||
                !coffee_data_plane_pump_strength_status(&revision_status) ||
                !revision_status.shot_active ||
                revision_status.flow_model_revision == old_model_revision ||
                memcmp(&revision_status.flow_learning_state,
                       &learning_prior_before_completion,
                       sizeof(learning_prior_before_completion)) != 0 ||
                s_control_owner_wake_calls != waiting_wakes) return false;
        }

        completion_snapshot.pump_measurements.auto_stop_complete = 1U;
        s_brew_pump_measurements = completion_snapshot.pump_measurements;
        publish_test_observation(completion_snapshot);
        completion_accepted = coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision,
            &completion_snapshot, &completion_status);
    } else {
        if (close_race != LearningCloseRace::MANUAL_OVERRIDE ||
            first_completion_accepted || !s_test_override_accepted ||
            !s_pump.state.active_override ||
            !s_pump.state.shot_active) return false;
        coffee_pump_flow_shot_fit_t unpublished_fit = {};
        coffee_pump_strength_status_t override_status = {};
        if (coffee_data_plane_pump_flow_shot_fit(
                started.shot_id, completion_revision, &unpublished_fit) ||
            !coffee_data_plane_pump_strength_status(&override_status) ||
            !override_status.active_override ||
            memcmp(&override_status.flow_learning_state,
                   &learning_prior_before_completion,
                   sizeof(learning_prior_before_completion)) != 0)
            return false;
        expected_fit_observations = 0U;
        completion_snapshot = {};
        if (!coffee_data_plane_brew_runtime_snapshot(&completion_snapshot) ||
            !s_pump.state.shot_active ||
            !s_pump.state.active_override) return false;
        completion_snapshot.input.now_us = g_now_us;
        completion_accepted = coffee_data_plane_brew_pump_decision_step(s_brew_pump_decision,
            &completion_snapshot, &completion_status);
    }
    coffee_pump_flow_shot_fit_t completed_fit = {};
    const bool completed_fit_found = coffee_data_plane_pump_flow_shot_fit(
        started.shot_id, published_revision, &completed_fit);
    coffee_pump_strength_status_t final_pump_status = {};
    if (!coffee_data_plane_pump_strength_status(&final_pump_status))
        return false;
    const bool pump_settings_match_learning =
        fabsf(final_pump_status.flow_settings.drive_exponent -
            final_pump_status.flow_learning_state.mean_drive_exponent) <= 0.0001f &&
        fabsf(final_pump_status.flow_settings.pressure_coefficient_per_bar -
            final_pump_status.flow_learning_state.mean_pressure_coefficient_per_bar) <=
                0.0001f &&
        final_pump_status.flow_settings.delay_ms ==
            final_pump_status.flow_learning_state.delay_ms &&
        final_pump_status.flow_delay_ms ==
            final_pump_status.flow_learning_state.delay_ms;
    const bool pump_settings_match_original =
        fabsf(final_pump_status.flow_settings.drive_exponent -
            original_live_settings.drive_exponent) <= 0.0001f &&
        fabsf(final_pump_status.flow_settings.pressure_coefficient_per_bar -
            original_live_settings.pressure_coefficient_per_bar) <= 0.0001f &&
        final_pump_status.flow_settings.delay_ms ==
            original_live_settings.delay_ms &&
        final_pump_status.flow_delay_ms == original_live_settings.delay_ms;
    const bool prior_promotion_expected =
        close_race == LearningCloseRace::PRESSURE_REPUBLISH ||
        close_race == LearningCloseRace::MACHINE_STOP ||
        close_race == LearningCloseRace::AUTO_STOP_WAIT;
    if (!completion_accepted ||
        s_control_owner_wake_calls - wake_before_learning_completion != 1U ||
        last_control_wake != (COFFEE_CONTROL_OWNER_WAKE_CONTROL |
                              COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING) ||
        strcmp(final_pump_status.flow_learning_completed_shot_id,
               started.shot_id) != 0 ||
        final_pump_status.flow_learning_completed_revision != published_revision ||
        !completed_fit_found ||
        completed_fit.observations != expected_fit_observations ||
        (prior_promotion_expected &&
         (!pump_settings_match_learning ||
          final_pump_status.flow_learning_state.completed_shots <=
            learning_prior_before_completion.completed_shots ||
          fabsf(final_pump_status.flow_learning_state.mean_drive_exponent -
              learning_prior_before_completion.mean_drive_exponent) >
                  0.0001f ||
          fabsf(final_pump_status.flow_learning_state.mean_pressure_coefficient_per_bar -
              learning_prior_before_completion.mean_pressure_coefficient_per_bar) >
                  0.0001f ||
          final_pump_status.flow_learning_state.delay_ms !=
              learning_prior_before_completion.delay_ms)) ||
        (!prior_promotion_expected && !pump_settings_match_original) ||
        (close_race == LearningCloseRace::MANUAL_OVERRIDE &&
         memcmp(&final_pump_status.flow_learning_state,
                &learning_prior_before_completion,
                sizeof(learning_prior_before_completion)) != 0) ||
        (close_race == LearningCloseRace::AUTO_STOP_REVISION_CHANGE &&
         memcmp(&final_pump_status.flow_learning_state,
                &learning_prior_before_completion,
                sizeof(learning_prior_before_completion)) != 0)) {
        fprintf(stderr, "flow completion case=%u accepted=%u fit=%u/%u\n",
            static_cast<unsigned>(close_race), completion_accepted,
            completed_fit_found ? completed_fit.observations : 0U,
            expected_fit_observations);
        return false;
    }
    publish_shot_live_status(&state);
    const uint8_t expected_end_percent = auto_stop_wait_case ?
        s_recipes.seed_selected().recipe.pump_strength_percent :
        COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    if (final_pump_status.shot_active || final_pump_status.active_override ||
        final_pump_status.reset_once ||
        final_pump_status.desired_percent != expected_end_percent ||
        s_status.shot_live.phase != COFFEE_SHOT_LIVE_TAIL ||
        !s_status.shot_live.scale_eligible ||
        strcmp(s_status.shot_live.shot_id, started.shot_id) != 0 ||
        !s_status.shot_live.has_machine_end ||
        s_status.shot_live.machine_end_us != 1500100 ||
        !s_status.shot_live.has_cup_onset ||
        s_status.shot_live.cup_onset_us != 900000 ||
        s_status.shot_live.scale_flow_epoch ==
            s_status.shot_live.cup_onset_epoch ||
        !s_status.shot_live.has_last_weight_delta ||
            s_status.shot_live.last_weight_delta_cg != 50) {
        fprintf(stderr, "completed flow state active=%u override=%u reset=%u desired=%u phase=%u eligible=%u id=%s/%s\n",
            final_pump_status.shot_active, final_pump_status.active_override,
            final_pump_status.reset_once, final_pump_status.desired_percent,
            s_status.shot_live.phase, s_status.shot_live.scale_eligible,
            s_status.shot_live.shot_id, started.shot_id);
        return false;
    }
    const uint32_t wake_before_completed_metadata = s_control_owner_wake_calls;
    g_now_us = 12000000;
    state.shot_recorder.advance_scale_watermark(g_now_us);
    publish_shot_live_status(&state);
    const bool metadata_woken = s_status.shot_live.completed.available &&
        s_status.shot_live.completed.sequence != 0 &&
        s_control_owner_wake_calls > wake_before_completed_metadata;
    if (!metadata_woken)
        fprintf(stderr, "post-shot metadata available=%u seq=%u wakes=%u/%u phase=%u\n",
            s_status.shot_live.completed.available,
            s_status.shot_live.completed.sequence, s_control_owner_wake_calls,
            wake_before_completed_metadata, s_status.shot_live.phase);
    return metadata_woken;
}

static bool process_lcc_control_record(TelemetryState *state,
        bool original_pump, bool original_valve,
        bool output_pump, bool output_valve, uint64_t at_us);

static bool auto_stop_handoff_publication_case(bool lifecycle_mismatch) {
    reset_brew_decision_scratch();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;
    s_status = {};
    s_pump.state = {};
    s_pump.model = {};
    s_pump.model.flow_valid = 1;
    s_pump.model.pressure_valid = 1;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        s_pump.model.flow_cg_s[index] =
            static_cast<uint16_t>((index + 1U) * 100U);
        s_pump.model.pressure_mbar[index] =
            static_cast<uint16_t>((index + 1U) * 1000U);
    }
    s_pump.model_revision = 0;
    s_pressure_status = {};
    s_pressure_status.bus_available = 1;
    s_pressure_status.connected = 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.filtered_pressure_millibar = 1000;
    s_pump.stop = {};
    s_brew_observations = BrewObservationOwner{};
    s_brew_input = {};
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    snprintf(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id), "espresso");
    snprintf(s_recipes.seed_selected().recipe.name, sizeof(s_recipes.seed_selected().recipe.name), "Espresso");
    s_recipes.seed_selected().recipe.revision = 2;
    s_recipes.seed_selected().recipe.pump_strength_percent = 72;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.target_time_s = 30.0f;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    if (!coffee_data_plane_pump_flow_configure(
            true, 0, s_pump.state.flow_revision) ||
        !coffee_data_plane_pump_strength_override(40, nullptr,
            s_pump.state.idle_generation)) return false;

    TelemetryState state = {};
    s_brew_observations.begin_stop_input_run_locked(17, 50000, 0);
    const BrewObservationStopRun stop_run =
        s_brew_observations.stop_input_run_locked();
    state.cycle.seed().run = stop_run;
    if (!parse_gicar_cycle(&state, false, 50000)) return false;
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, address, sizeof(address));
    selected.received_us = 60000;
    state.shot_recorder.scale_event(selected);
    coffee_shot_scale_event_t ready = selected;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.quality_flags = 0;
    ready.received_us = 70000;
    state.shot_recorder.scale_event(ready);
    state.shot_recorder.advance_scale_watermark(ready.received_us);
    uint32_t sequence = 0;
    for (uint64_t at_us = 100000; at_us <= 600000; at_us += 100000)
        live_scale_sample(&state.shot_recorder, address, ++sequence,
                          at_us, 0, 30);
    if (!parse_gicar_cycle(&state, true, 800000)) return false;
    g_now_us = 800100;
    publish_and_brew_step(&state);
    fprintf(stderr, "auto-step 1 active=%u desired=%u live=%u recipe=%u id=%s\n",
        s_pump.state.shot_active, s_pump.state.desired_percent,
        s_status.shot_live.phase, s_recipes.seed_status().live_valid,
        s_status.shot_live.shot_id);
    if (!s_pump.state.shot_active || s_pump.state.active_override ||
        s_pump.state.desired_percent != 40) return false;
    live_scale_sample(&state.shot_recorder, address, ++sequence, 900000, 30, 30);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1000000, 30, 30);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1100000, 30, 30);
    g_now_us = 1100000;
    s_pressure_status.sample_sequence = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    coffee_shot_live_summary_t started = {};
    state.shot_recorder.live_summary(&started);
    if (started.phase != COFFEE_SHOT_LIVE_MACHINE ||
        !s_pump.state.flow.observed_valid ||
        s_pump.state.desired_percent != 40) return false;

    if (!process_lcc_control_record(&state, false, false, false, false,
                                    1050000)) return false;
    /* Fresh scale flow remains below recipe target, so drive stays at base. */
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1200000,
                      40, 30);
    g_now_us = 1200000;
    s_pressure_status.sample_sequence = 2;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1300000,
                      50, 30);
    g_now_us = 1300000;
    s_pressure_status.sample_sequence = 3;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    const uint8_t held_percent = s_pump.state.desired_percent;
    g_now_us = 1310000;
    if (!coffee_data_plane_pump_strength_auto_stop_admit(
            started.shot_id, 55, 17, state.cycle->run.lifecycle_epoch,
            1305000) ||
        !s_pump.stop.pending || held_percent != 40) return false;
    fprintf(stderr, "auto-step 2 owner=%u run=%u life=%u desired=%u flowseq=%u\n",
        s_pump.stop.owner_id,
        s_pump.stop.run_generation,
        s_pump.stop.lifecycle_epoch,
        s_pump.state.desired_percent,
        s_pump.state.flow.last_sample_sequence);
    const uint32_t held_flow_sequence =
        s_pump.state.flow.last_sample_sequence;
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1350000,
                      60, 900);
    g_now_us = 1350000;
    publish_and_brew_step(&state);
    if (s_pump.state.desired_percent != held_percent ||
        s_pump.state.flow.last_sample_sequence != held_flow_sequence ||
        !s_pump.state.shot_active) {
        fprintf(stderr, "auto-stop flow changed target %u->%u, sample %lu->%lu\n",
            held_percent, s_pump.state.desired_percent,
            static_cast<unsigned long>(held_flow_sequence),
            static_cast<unsigned long>(s_pump.state.flow.last_sample_sequence));
        return false;
    }
    coffee_pump_strength_failure(&s_pump.state, "set_no_ack");
    if (coffee_data_plane_pump_strength_override(55, started.shot_id, 0) ||
        coffee_data_plane_pump_strength_reset(started.shot_id, 0) ||
        coffee_data_plane_pump_flow_configure(false, 1000,
            s_pump.state.flow_revision)) return false;

    if (!parse_gicar_cycle(&state, false, 1400000) ||
        !parse_gicar_cycle(&state, true, 1500000)) return false;
    g_now_us = 1501000;
    publish_and_brew_step(&state);
    fprintf(stderr, "auto-step 3 phase=%u active=%u desired=%u pending=%u complete=%u original=%u/%u rx=%llu\n",
        s_status.shot_live.phase, s_pump.state.shot_active,
        s_pump.state.desired_percent, s_pump.stop.pending,
        current_owner_pump_measurements().auto_stop_complete,
        state.brew_input.original_pump, state.brew_input.original_valve,
        (unsigned long long)state.brew_input.original_lcc_rx_us);
    if (s_status.shot_live.phase != COFFEE_SHOT_LIVE_TAIL ||
        !s_pump.state.shot_active ||
        s_pump.state.desired_percent != held_percent ||
        !s_pump.stop.pending) return false;

    // The LCC output is patched OFF here, but the original machine frame is ON.
    if (!process_lcc_control_record(&state, true, true, false, false,
                                    1510000)) return false;
    if (!lifecycle_mismatch) {
        g_now_us = 1511000;
        publish_and_brew_step(&state);
        fprintf(stderr, "auto-step 4 active=%u desired=%u pending=%u complete=%u rx=%llu orig=%u/%u\n",
            s_pump.state.shot_active, s_pump.state.desired_percent,
            s_pump.stop.pending,
            current_owner_pump_measurements().auto_stop_complete,
            (unsigned long long)state.brew_input.original_lcc_rx_us,
            state.brew_input.original_pump, state.brew_input.original_valve);
        if (!s_pump.state.shot_active ||
            s_pump.state.desired_percent != held_percent ||
            !s_pump.stop.pending) return false;
        if (!process_lcc_control_record(&state, false, true, false, false,
                                        1515000)) return false;
        g_now_us = 1516000;
        publish_and_brew_step(&state);
        fprintf(stderr, "auto-step 5 active=%u desired=%u pending=%u complete=%u rx=%llu orig=%u/%u\n",
            s_pump.state.shot_active, s_pump.state.desired_percent,
            s_pump.stop.pending,
            current_owner_pump_measurements().auto_stop_complete,
            (unsigned long long)state.brew_input.original_lcc_rx_us,
            state.brew_input.original_pump, state.brew_input.original_valve);
        if (!s_pump.state.shot_active ||
            s_pump.state.desired_percent != held_percent) return false;
        if (!process_lcc_control_record(&state, true, false, false, false,
                                        1520000)) return false;
        g_now_us = 1521000;
        publish_and_brew_step(&state);
        fprintf(stderr, "auto-step 6 active=%u desired=%u pending=%u complete=%u rx=%llu orig=%u/%u\n",
            s_pump.state.shot_active, s_pump.state.desired_percent,
            s_pump.stop.pending,
            current_owner_pump_measurements().auto_stop_complete,
            (unsigned long long)state.brew_input.original_lcc_rx_us,
            state.brew_input.original_pump, state.brew_input.original_valve);
        if (!s_pump.state.shot_active ||
            s_pump.state.desired_percent != held_percent) return false;
        // The original frame is OFF, while the captured output is patched ON.
        if (!process_lcc_control_record(&state, false, false, true, true,
                                        1525000)) return false;
        g_now_us = 1526000;
        publish_and_brew_step(&state);
        fprintf(stderr, "auto-step 7 active=%u desired=%u pending=%u complete=%u rx=%llu orig=%u/%u ack=%u\n",
            s_pump.state.shot_active, s_pump.state.desired_percent,
            s_pump.stop.pending,
            current_owner_pump_measurements().auto_stop_complete,
            (unsigned long long)state.brew_input.original_lcc_rx_us,
            state.brew_input.original_pump, state.brew_input.original_valve,
            s_pump.state.set_ack_uncertain);
        return !s_pump.state.shot_active &&
            !s_pump.stop.pending &&
            s_pump.state.desired_percent == 72 &&
            s_pump.state.set_ack_uncertain &&
            s_pump.state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
            strcmp(s_pump.state.error, "set_no_ack") == 0;
    }

    s_brew_observations.begin_stop_input_run_locked(17, 50000, 0);
    state.cycle.seed().run.lifecycle_epoch =
        s_brew_observations.stop_input_run_locked().lifecycle_epoch;
    if (!process_lcc_control_record(&state, false, false, false, false,
                                    1520000)) return false;
    g_now_us = 1521000;
    publish_and_brew_step(&state);
    fprintf(stderr, "auto-mismatch 1 active=%u desired=%u pending=%u complete=%u epoch=%u\n",
        s_pump.state.shot_active, s_pump.state.desired_percent,
        s_pump.stop.pending,
        current_owner_pump_measurements().auto_stop_complete,
        current_owner_pump_measurements().auto_stop_lifecycle_epoch);
    if (!s_pump.state.shot_active ||
        s_pump.state.desired_percent != held_percent ||
        !s_pump.stop.pending) return false;
    coffee_shot_start_t next_start = {};
    if (!coffee_record_start(1600000, &next_start) ||
        next_start.id[0] == '\0') return false;
    /* A factory-created identity fences the handoff; the brew owner starts
     * the next pump shot after that identity reaches its live snapshot. */
    return !s_pump.stop.pending &&
        s_pump.state.shot_active &&
        strcmp(s_pump.state.shot_id, started.shot_id) == 0 &&
        s_pump.state.desired_percent == held_percent;
}

static bool cleaning_auto_stop_cancellation_case() {
    reset_brew_decision_scratch();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;
    s_status = {};
    coffee_event_reset();
    s_pump.state = {};
    s_pump.stop = {};
    s_brew_observations = BrewObservationOwner{};
    s_recipes.seed_status().live_valid = false;
    s_cancelled_auto_stop_owner = 0;
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    snprintf(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id), "clean-recipe");
    snprintf(s_recipes.seed_selected().recipe.name, sizeof(s_recipes.seed_selected().recipe.name), "Cleaning test");
    s_recipes.seed_selected().recipe.revision = 1;
    s_recipes.seed_selected().recipe.pump_strength_percent = 73;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.target_time_s = 30.0f;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);

    TelemetryState state = {};
    s_brew_observations.begin_stop_input_run_locked(17, 50000, 0U);
    state.cycle.seed().run = s_brew_observations.stop_input_run_locked();
    state.shot_recorder.qualified_cycle(50000, 90.0f, 10.0f, false);
    state.shot_recorder.qualified_cycle(100000, 90.0f, 10.0f, true);
    g_now_us = 110000;
    publish_and_brew_step(&state);
    coffee_shot_live_summary_t live = {};
    state.shot_recorder.live_summary(&live);
    if (live.phase != COFFEE_SHOT_LIVE_MACHINE ||
        !s_pump.state.shot_active ||
        s_pump.state.shot_recipe_percent != 73) return false;
    g_now_us = 120000;
    s_brew_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    s_brew_observations.publish_telemetry_input_locked(s_brew_input, 0);
    if (coffee_data_plane_pump_strength_auto_stop_admit(
        live.shot_id, 55, 17, state.cycle->run.lifecycle_epoch, 115000) ||
        s_pump.stop.pending) return false;
    s_brew_input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    s_brew_observations.publish_telemetry_input_locked(s_brew_input, 0);
    if (coffee_data_plane_pump_strength_auto_stop_admit(
            "wrong-shot", 55, 17, state.cycle->run.lifecycle_epoch, 115000) ||
        coffee_data_plane_pump_strength_auto_stop_admit(
            live.shot_id, 55, 18, state.cycle->run.lifecycle_epoch, 115000) ||
        coffee_data_plane_pump_strength_auto_stop_admit(
            live.shot_id, 55, 17,
            state.cycle->run.lifecycle_epoch + 1U, 115000) ||
        s_pump.stop.pending) return false;
    if (!coffee_data_plane_pump_strength_auto_stop_admit(
            live.shot_id, 55, 17,
            state.cycle->run.lifecycle_epoch, 115000) ||
        !s_pump.stop.pending ||
        s_pump.stop.owner_id != 55) return false;

    state.cycle.seed().cleaning.active = 1;
    state.brew_input.timer_state = COFFEE_MACHINE_TIMER_CLEANING;
    const bool discarded = state.shot_recorder.discard_current(
        130000, 100000, state.brew_input.cleaning_shot_id,
        sizeof(state.brew_input.cleaning_shot_id));
    if (!discarded || strcmp(state.brew_input.cleaning_shot_id,
                              live.shot_id) != 0) return false;
    g_now_us = 130000;
    publish_and_brew_step(&state);
    return !state.shot_recorder.active() &&
        s_status.shot_live.phase == COFFEE_SHOT_LIVE_IDLE &&
        !s_pump.state.shot_active && !s_pump.state.active_override &&
        s_pump.state.desired_percent ==
            COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT &&
        !s_pump.stop.pending && !s_recipes.seed_status().live_valid &&
        s_cancelled_auto_stop_owner == 55 && queue.count == 2 &&
        queue.events[1].type == COFFEE_SHOT_EVENT_DISCARD;
}

static bool flow_handback_publication_case() {
    reset_brew_decision_scratch();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;
    s_status = {};
    TelemetryState state = {};
    StartContext start = {};
    snprintf(start.recipe_id, sizeof(start.recipe_id), "espresso");
    start.recipe_revision = 3;
    state.shot_recorder.configure(nullptr, nullptr,
                                  make_start, &start);
    state.shot_recorder.qualified_cycle(50000, 90.0f, 0.0f, false);
    memset(&s_recipes.seed_live().recipe, 0, sizeof(s_recipes.seed_live().recipe));
    snprintf(s_recipes.seed_live().recipe.id, sizeof(s_recipes.seed_live().recipe.id), "espresso");
    s_recipes.seed_live().recipe.revision = 3;
    s_recipes.seed_live().recipe.pump_strength_percent = 80;
    s_recipes.seed_live().recipe.target_output_g = 36.0f;
    s_recipes.seed_live().recipe.target_time_s = 30.0f;
    s_recipes.seed_status().live_valid = true;
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.quality_flags = COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, address, sizeof(address));
    selected.received_us = 60000;
    state.shot_recorder.scale_event(selected);
    coffee_shot_scale_event_t ready = selected;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.quality_flags = 0;
    ready.received_us = 70000;
    state.shot_recorder.scale_event(ready);
    state.shot_recorder.advance_scale_watermark(ready.received_us);
    uint32_t sequence = 0;
    for (uint64_t at_us = 100000; at_us <= 600000; at_us += 100000)
        live_scale_sample(&state.shot_recorder, address, ++sequence,
                          at_us, 0, 30);
    state.shot_recorder.qualified_cycle(800000, 91.0f, 10.0f, true);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 900000, 30, 30);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1000000, 30, 30);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1100000, 30, 30);

    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    if (!coffee_pump_strength_select_recipe(&s_pump.state,
            "espresso", 3, 80)) return false;
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    s_pump.model = {};
    s_pump.model.flow_valid = 1;
    s_pump.model.pressure_valid = 1;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        s_pump.model.flow_cg_s[index] =
            static_cast<uint16_t>((index + 1U) * 100U);
        s_pump.model.pressure_mbar[index] =
            static_cast<uint16_t>((index + 1U) * 1000U);
    }
    s_pressure_status = {};
    s_pressure_status.bus_available = 1;
    s_pressure_status.connected = 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.filtered_pressure_millibar = 1000;
    if (!coffee_data_plane_pump_flow_configure(true, 0,
            s_pump.state.flow_revision) ||
        !coffee_data_plane_pump_strength_override(40, nullptr,
            s_pump.state.idle_generation) ||
        s_pump.state.desired_percent != 40) return false;
    s_pump.model_revision = s_pump.state.flow_revision;
    g_now_us = 1100000;
    s_pressure_status.sample_sequence = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    if (s_pump.state.desired_percent != 40 ||
        !s_pump.state.flow.observed_valid) {
        fprintf(stderr, "flow initial desired=%u observed=%u state=%u target=%g flow=%g\n",
            s_pump.state.desired_percent,
            s_pump.state.flow.observed_valid,
            s_pump.state.flow.state, s_pump.state.flow.target_g_s,
            s_pump.state.flow.observed_flow_g_s);
        return false;
    }

    live_scale_sample(&state.shot_recorder, address, ++sequence, 1200000,
                      40, 30);
    g_now_us = 1200000;
    s_pressure_status.sample_sequence = 2;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1300000,
                      50, 30);
    g_now_us = 1300000;
    s_pressure_status.sample_sequence = 3;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    if (s_pump.state.desired_percent != 40) return false;

    if (!coffee_data_plane_pump_strength_override(20,
            "queue-shot-1", 0) || s_pump.state.desired_percent != 20)
        return false;
    g_now_us = 1350000;
    s_pressure_status.sample_sequence = 4;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    if (!s_pump.state.active_override ||
        s_pump.state.desired_percent != 20) return false;

    if (!coffee_data_plane_pump_strength_reset(
            "queue-shot-1", 0) ||
        s_pump.state.active_override ||
        s_pump.state.desired_percent != 20 ||
        s_pump.state.flow.output_percent != 20.0f) return false;
    live_scale_sample(&state.shot_recorder, address, ++sequence, 1450000,
                      60, 0);
    g_now_us = 1450000;
    s_pressure_status.sample_sequence = 5;
    s_pressure_status.received_us = g_now_us;
    publish_shot_live_status(&state);
    if (s_pump.state.desired_percent != 20 ||
        s_pump.state.flow.last_control_us != 1350000U) {
        fprintf(stderr, "flow handback adjusted before 200ms: desired=%u last=%llu\n",
            s_pump.state.desired_percent,
            static_cast<unsigned long long>(s_pump.state.flow.last_control_us));
        return false;
    }
    g_now_us = 1650000;
    s_pressure_status.sample_sequence = 6;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    if (s_pump.state.desired_percent != 20 ||
        s_pump.state.flow.ramp_complete ||
        s_pump.state.flow.output_percent != 20.0f ||
        s_pump.state.flow.last_control_us < 1650000U) {
        fprintf(stderr, "flow handback desired=%u active=%u state=%u ramp=%u out=%g last=%llu\n",
            s_pump.state.desired_percent, s_pump.state.active_override,
            s_pump.state.flow.state, s_pump.state.flow.ramp_complete,
            s_pump.state.flow.output_percent,
            static_cast<unsigned long long>(s_pump.state.flow.last_control_us));
        return false;
    }
    return true;
}

static void make_lcc_frame(bool on, uint8_t frame[5]) {
    frame[0] = 0x80; frame[1] = 0; frame[2] = on ? 0x08 : 0;
    frame[3] = 0;
    frame[4] = static_cast<uint8_t>((frame[0] + frame[1] + frame[2] +
                                     frame[3]) & 0x7fU);
}

static void make_active_brew_frame(uint8_t frame[5]) {
    make_lcc_frame(true, frame);
    frame[2] |= 0x30U;
    frame[4] = static_cast<uint8_t>((frame[0] + frame[1] + frame[2] +
                                     frame[3]) & 0x7fU);
}

static bool forward_preinfusion_frame(coffee_direction_t direction,
        const uint8_t *bytes, uint8_t length, uint64_t at_us,
        coffee_control_event_t *authorized) {
    coffee_control_event_t event = {};
    for (uint8_t index = 0; index < length; ++index) {
        bool consumed = false;
        const bool ready = coffee_control_feed_byte(&s_control_core, direction,
            bytes[index], at_us + static_cast<uint64_t>(index) * 100U,
            &event, &consumed);
        if (!ready && !consumed) return false;
        if (ready) {
            s_control_now_us = at_us + static_cast<uint64_t>(length) * 100U;
            if (!coffee_control_authorize_event(&s_control_core, &event,
                    s_control_now_us)) return false;
            *authorized = event;
            return true;
        }
    }
    return false;
}

static uint32_t g_capture_sequence;
static bool parse_gicar_cycle(TelemetryState *state, bool pressed, uint64_t at_us) {
    uint8_t frame[18] = {};
    frame[0] = 0x81;
    frame[8] = 2;
    frame[9] = 63;
    frame[10] = 127;
    frame[1] = pressed ? 0x08 : 0;
    unsigned sum = 0;
    for (size_t i = 0; i < 17; ++i) sum += frame[i];
    frame[17] = static_cast<uint8_t>(sum & 0x7fU);
    coffee_capture_record_t record = {};
    record.sequence = ++g_capture_sequence;
    record.direction = COFFEE_DIR_GICAR_TO_LCC;
    record.origin = COFFEE_ORIGIN_MIRRORED;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = sizeof(frame);
    record.tx_fifo_enqueued = sizeof(frame);
    record.rx_read_us = at_us;
    record.tx_fifo_enqueued_us = at_us + 100;
    record.timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE;
    memcpy(record.bytes, frame, sizeof(frame));
    const uint32_t sequence_before = state->cycle->sequence;
    process_telemetry_record(state, record);
    return state->cycle->sequence == sequence_before + 1;
}

static void make_brew_path_lcc_frame(bool pump, bool valve, uint8_t frame[5]) {
    frame[0] = 0x80;
    frame[1] = 0;
    frame[2] = static_cast<uint8_t>((pump ? 0x10U : 0U) |
                                    (valve ? 0x20U : 0U));
    frame[3] = 0;
    frame[4] = static_cast<uint8_t>((frame[0] + frame[1] + frame[2] +
                                     frame[3]) & 0x7fU);
}

static bool process_lcc_control_record(TelemetryState *state,
        bool original_pump, bool original_valve,
        bool output_pump, bool output_valve, uint64_t at_us) {
    uint8_t original[5] = {};
    uint8_t output[5] = {};
    make_brew_path_lcc_frame(original_pump, original_valve, original);
    make_brew_path_lcc_frame(output_pump, output_valve, output);
    coffee_capture_record_t record = {};
    record.sequence = ++g_capture_sequence;
    record.direction = COFFEE_DIR_LCC_TO_GICAR;
    record.origin = COFFEE_ORIGIN_CONTROL;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.record_type = 1;
    record.length = sizeof(original);
    record.output_length = sizeof(output);
    record.rx_read_us = at_us;
    record.tx_fifo_enqueued = sizeof(output);
    record.tx_fifo_enqueued_us = at_us + 10;
    record.timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE;
    memcpy(record.bytes, original, sizeof(original));
    memcpy(record.output_bytes, output, sizeof(output));
    process_telemetry_record(state, record);
    return state->brew_input.original_lcc_known &&
        state->brew_input.original_pump == (original_pump ? 1U : 0U) &&
        state->brew_input.original_valve == (original_valve ? 1U : 0U) &&
        state->brew_input.original_lcc_rx_us == at_us;
}

enum BloomBoundaryCase {
    ORIGINAL_PUMP_ON, ORIGINAL_VALVE_ONLY, STALE_LCC, STALE_GICAR,
    ORIGINAL_STOP, MACHINE_END, STOP_PENDING
};
static bool native_preinfusion_flow_case() {
    coffee_bookoo_timer_event_queue_init(&g_timer_events);
    g_capture_timer_events = true;
    reset_brew_decision_scratch();
    FakeQueue queue = {};
    queue.capacity = 64;
    s_shot_event_queue = &queue;
    s_status = {};
    s_pump.state = {};
    s_pump.stop = {};
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    s_pump.model = {};
    s_pump.model.flow_valid = s_pump.model.pressure_valid = 1;
    for (uint8_t i = 0; i < COFFEE_PUMP_FLOW_CALIBRATION_POINTS; ++i) {
        s_pump.model.flow_cg_s[i] = (i + 1U) * 100U;
        s_pump.model.pressure_mbar[i] = (i + 1U) * 1000U;
    }
    ++s_pump.model_revision;
    s_recipes.seed_selected().recipe = {};
    strcpy(s_recipes.seed_selected().recipe.id, "native-pipeline");
    s_recipes.seed_selected().recipe.revision = 1;
    s_recipes.seed_selected().recipe.pump_strength_percent = 75;
    s_recipes.seed_selected().recipe.target_output_g = 40;
    s_recipes.seed_selected().recipe.target_time_s = 30;
    s_recipes.seed_selected().recipe.preinfusion_enabled = 1;
    s_recipes.seed_selected().recipe.preinfusion_start_percent = 60;
    s_recipes.seed_selected().recipe.preinfusion_target_pressure_mbar = 4000;
    s_recipes.seed_selected().recipe.bloom_duration_s = 6;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }
    assert(coffee_data_plane_pump_flow_configure(true, 0,
        s_pump.state.flow_revision));
    s_control_core = {};
    coffee_control_core_init(&s_control_core);
    assert(coffee_control_open_with_role(&s_control_core, "native-session",
        "runtime-carry", "profile-carry", 1, 1, 30000, true) == COFFEE_CONTROL_OK);
    bool enabled[COFFEE_TRANSPORT_PORTS] = {true, false};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {};
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    descriptors[0].length = builtin->length;
    descriptors[0].header = builtin->header;
    descriptors[0].checksum_start = builtin->checksum_start;
    descriptors[0].checksum_end = builtin->checksum_end;
    descriptors[0].checksum_offset = builtin->checksum_offset;
    descriptors[0].checksum_mask = builtin->checksum_mask;
    descriptors[0].hold_us = builtin->hold_us;
    memcpy(descriptors[0].editable_mask, builtin->editable_mask, builtin->length);
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES] = {};
    masks[0][2] = 0x30;
    assert(coffee_control_service_claim(&s_control_core, "native-session",
        COFFEE_BREW_OUTPUT_OWNER_ID, enabled, descriptors, masks,
        1, 30000) == COFFEE_CONTROL_OK);
    coffee_control_program_step_t step = {};
    step.duration_frames = 1;
    step.values[2] = 0x30;
    assert(coffee_control_service_program(&s_control_core, "native-session",
        COFFEE_BREW_OUTPUT_OWNER_ID, COFFEE_DIR_LCC_TO_GICAR,
        0, false, true, 1, &step, 1) == COFFEE_CONTROL_OK);
    s_control_core_enabled = true;
    s_control_path_owner_id = COFFEE_BREW_OUTPUT_OWNER_ID;
    TelemetryState state = {};
    const uint8_t address[6] = {1,2,3,4,5,6};
    g_ble_scale_snapshot = {};
    g_ble_scale_snapshot.selected = 1;
    g_ble_scale_snapshot.connected = 1;
    g_ble_scale_snapshot.ready = 1;
    g_ble_scale_snapshot.address_type = 1;
    g_ble_scale_snapshot.sample_generation = 1;
    memcpy(g_ble_scale_snapshot.address, address, sizeof(address));
    telemetry_sync_scale_readiness(&state, 110000);
    uint32_t sequence = 0;
    for (uint64_t at = 200000; at < 1000000; at += 100000)
        live_scale_sample(&state.shot_recorder, address, ++sequence, at, 0);
    s_recipes.seed_requested().recipe = s_recipes.seed_selected().recipe;
    s_recipes.seed_status().recording_pending = true;
    strcpy(s_recipes.seed_status().request.shot_id, "native-pipeline-shot");
    s_recipes.seed_status().request.requested_us = 800000;
    state.shot_recorder.native_request(800000, s_recipes.seed_status().request.shot_id);
    state.shot_recorder.native_admission(900000);
    s_pressure_status = {};
    s_pressure_status.sample_valid = s_pressure_status.sample_fresh =
        s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.received_us = 1000000;
    s_pressure_status.filtered_pressure_millibar = 2000;
    s_control_now_us = 1000000;
    g_now_us = 1000000;
    state.shot_recorder.native_start(1000000);
    state.cycle.seed().native_shot_start_us = state.cycle.seed().shot_started_us = 1000000;
    state.cycle.seed().native_shot_timer_owned = true;
    const uint8_t before_brew_owner = s_pump.state.desired_percent;
    publish_shot_live_status(&state);
    assert(state.shot_recorder.active() && !s_pump.state.shot_active &&
        s_pump.state.desired_percent == before_brew_owner);
    // START precedes the pump owner's recipe/phase publication. It must not
    // mistake that uninitialized owner for a recipe without preinfusion.
    assert(g_timer_events.count == 0);
    publish_and_brew_step(&state);
    assert(s_pump.state.shot_active &&
        s_pump.state.desired_percent == 60);
    coffee_bookoo_timer_event_t timer_event = {};
    assert(coffee_bookoo_timer_event_queue_pop(&g_timer_events, &timer_event));
    assert(timer_event.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
        (timer_event.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) == 0 &&
        timer_event.shot_start_us == 1000000);
    for (uint64_t at = 1100000; at <= 11000000; at += 100000) {
        g_now_us = s_control_now_us = at;
        const bool bloom = at >= 1500000 && at < 7500000;
        s_pressure_status.received_us = at;
        ++s_pressure_status.sample_sequence;
        s_pressure_status.filtered_pressure_millibar = at < 1500000 ? 2000 :
            at < 7600000 ? 4000 : at < 7900000 ? 6000 : 7000;
        live_scale_sample(&state.shot_recorder, address, ++sequence, at,
            at < 7500000 ? 0 : static_cast<int32_t>((at - 7500000) / 10000));
        publish_and_brew_step(&state);
        if (at < 7500000) assert(g_timer_events.count == 0);
        uint8_t original[5];
        make_brew_path_lcc_frame(false, false, original);
        coffee_control_event_t output = {};
        assert(forward_preinfusion_frame(COFFEE_DIR_LCC_TO_GICAR,
            original, sizeof(original), at + 1000, &output));
        assert((output.output[2] & 0x30U) == (bloom ? 0x20U : 0x30U));
        assert(process_lcc_control_record(&state, false, false,
            (output.output[2] & 0x10U) != 0,
            (output.output[2] & 0x20U) != 0, at + 2000));
        if (bloom) assert(s_pump.state.preinfusion.phase == COFFEE_PREINFUSION_BLOOM);
    }
    coffee_shot_live_summary_t live = {};
    state.shot_recorder.live_summary(&live);
    assert(coffee_bookoo_timer_event_queue_pop(&g_timer_events, &timer_event));
    assert(timer_event.phase == COFFEE_BOOKOO_TIMER_PHASE_START &&
        timer_event.phase_boundary_us == 7500000 &&
        timer_event.phase_at_us == 7500000);
    assert(g_timer_events.count == 0);
    assert(live.preinfusion.bloom_start_us == 1500000 &&
        live.preinfusion.normal_brew_start_us == 7500000 && live.has_cup_onset &&
        live.scale_eligible && live.has_last_weight_delta);
    coffee_brew_runtime_snapshot_t consumer = {};
    assert(coffee_data_plane_brew_runtime_snapshot(&consumer) &&
        consumer.shot_live.scale_eligible &&
        consumer.shot_live.has_last_weight_delta &&
        consumer.shot_live.last_weight_delta_cg == live.last_weight_delta_cg);
    assert(s_pump.state.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
        s_pump.state.flow.ramp_complete &&
        s_pump.state.flow.state == COFFEE_PUMP_FLOW_TRACKING &&
        s_pump.state.flow.last_control_us >= 10000000);
    assert(!state.brew_input.original_pump && !state.brew_input.original_valve);
    assert(coffee_control_preinfusion_stop_request(&s_control_core,
        live.shot_id, s_pump.state.preinfusion.generation,
        11000001) == COFFEE_CONTROL_OK && !coffee_control_inspect(&s_control_core).stop_pending);
    g_now_us = 11100000;
    state.shot_recorder.native_stop(g_now_us, COFFEE_SHOT_COMPLETE,
        COFFEE_SHOT_THERMAL_CLOSE_NONE);
    state.cycle.seed().native_shot_timer_owned = false;
    publish_shot_live_status(&state);
    assert(coffee_bookoo_timer_event_queue_pop(&g_timer_events, &timer_event));
    assert(timer_event.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
        timer_event.phase_at_us == g_now_us);
    assert(g_timer_events.count == 0);
    g_capture_timer_events = false;
    s_control_core_enabled = false;
    s_control_path_owner_id = 0;
    s_recipes.seed_status().recording_pending = false;
    return true;
}
static bool preinfusion_dataplane_control_composition_case(
        BloomBoundaryCase boundary, bool guard_only = false, bool late_failure = false) {
    reset_brew_decision_scratch();
    FakeQueue queue = {};
    queue.capacity = 64;
    s_shot_event_queue = &queue;
    s_status = {};
    s_pump.state = {};
    s_pump.model = {};
    s_pump.model_revision = 0;
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    s_control_core = {};
    coffee_control_core_init(&s_control_core);
    s_control_core_enabled = true;
    s_control_path_owner_id = 0;
    s_pump_worker_wakes = 0;
    s_pressure_status = {};
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.filtered_pressure_millibar = 2500;
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    snprintf(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id), "bloom-e2e");
    snprintf(s_recipes.seed_selected().recipe.name, sizeof(s_recipes.seed_selected().recipe.name), "Bloom E2E");
    s_recipes.seed_selected().recipe.revision = 1;
    s_recipes.seed_selected().recipe.pump_strength_percent = 75;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.target_time_s = 28.0f;
    s_recipes.seed_selected().recipe.preinfusion_enabled = 1;
    s_recipes.seed_selected().recipe.preinfusion_start_percent = 26;
    s_recipes.seed_selected().recipe.preinfusion_target_pressure_mbar = 3000;
    s_recipes.seed_selected().recipe.bloom_duration_s = 0.5f;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }
    if (guard_only) s_pump.state.flow_settings.max_pressure_mbar = 2000;
    if (!coffee_data_plane_pump_flow_configure(true, 1000,
            s_pump.state.flow_revision)) return false;
    TelemetryState state = {};
    coffee_shot_live_summary_t live = {};
    if (!parse_gicar_cycle_at(&state, false, 700000U)) return false;
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    coffee_shot_scale_event_t selected = {};
    selected.kind = COFFEE_SHOT_SCALE_QUALITY;
    selected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    selected.count = 1;
    selected.address_type = 1;
    memcpy(selected.address, address, sizeof(address));
    selected.received_us = 710000U;
    state.shot_recorder.scale_event(selected);
    coffee_shot_scale_event_t ready = selected;
    ready.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    ready.received_us = 715000U;
    state.shot_recorder.scale_event(ready);
    state.shot_recorder.advance_scale_watermark(ready.received_us);
    uint32_t scale_sequence = 0;
    for (uint64_t at = 720000U; at <= 1220000U; at += 125000U)
        live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                          at, 0);
    s_pressure_status.received_us = 1300000U;
    s_control_now_us = 1400000U;
    if (!parse_gicar_cycle_at(&state, true, 1400000U)) return false;
    g_now_us = 1400000U;
    publish_and_brew_step(&state);
    fprintf(stderr, "preinf-step 1 boundary=%u phase=%u desired=%u active=%u ctrl=%u/%u pressure=%d/%u\n",
        static_cast<unsigned>(boundary), s_pump.state.preinfusion.phase,
        s_pump.state.desired_percent, s_pump.state.shot_active,
        coffee_control_inspect(&s_control_core).preinfusion_active, coffee_control_inspect(&s_control_core).pump_enabled,
        s_pressure_status.filtered_pressure_millibar,
        s_pressure_status.sample_fresh);
    if (!s_pump.state.shot_active ||
        s_pump.state.preinfusion.phase !=
            COFFEE_PREINFUSION_ACQUIRING_PRESSURE ||
        (!guard_only && s_pump.state.desired_percent > 26) ||
        (s_pump.state.desired_percent < 26 &&
            !s_pump.state.flow.pressure_limited) ||
        (guard_only && (s_pump.state.desired_percent >= 26 ||
            !s_pump.state.flow.pressure_limited)) ||
        !coffee_control_inspect(&s_control_core).preinfusion_active) return false;

    state.brew_input.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    state.brew_input.timer_known = 1;
    // The physical start arrives on Gicar before LCC has switched its path.
    // Its last idle command must not cancel the newly admitted shot owner.
    uint8_t initial_idle_lcc[5];
    make_brew_path_lcc_frame(false, false, initial_idle_lcc);
    coffee_control_event_t initial_idle = {};
    if (!forward_preinfusion_frame(COFFEE_DIR_LCC_TO_GICAR, initial_idle_lcc,
            sizeof(initial_idle_lcc), 1405000U, &initial_idle) ||
        (initial_idle.output[2] & 0x30U) != 0 ||
        !coffee_control_inspect(&s_control_core).preinfusion_active) {
        fprintf(stderr, "initial idle output=%u active=%u seen=%u\n",
                initial_idle.output[2], coffee_control_inspect(&s_control_core).preinfusion_active,
                coffee_control_inspect(&s_control_core).path_seen);
        return false;
    }
    if (!process_lcc_control_record(&state, true, true, true, true,
                                    1410000U)) return false;
    g_now_us = 1500000U;
    s_control_now_us = g_now_us;
    publish_and_brew_step(&state);
    fprintf(stderr, "preinf-step 2 phase=%u desired=%u active=%u ctrl=%u/%u pressure=%d/%u\n",
        s_pump.state.preinfusion.phase, s_pump.state.desired_percent,
        s_pump.state.shot_active, coffee_control_inspect(&s_control_core).preinfusion_active,
        coffee_control_inspect(&s_control_core).pump_enabled,
        s_pressure_status.filtered_pressure_millibar,
        s_pressure_status.sample_fresh);
    if (s_pump.state.preinfusion.phase !=
            COFFEE_PREINFUSION_ACQUIRING_PRESSURE) return false;
    if (guard_only) {
        state.shot_recorder.live_summary(&live);
        return !live.has_cup_onset &&
            s_pump.state.desired_percent < 26 &&
            s_pump.state.flow.pressure_limited;
    }

    s_pressure_status.filtered_pressure_millibar = 3000;
    g_now_us = 1600000U;
    s_control_now_us = g_now_us;
    state.shot_recorder.live_summary(&live);
    const uint32_t wakes_before_bloom = s_pump_worker_wakes;
    publish_and_brew_step(&state);
    fprintf(stderr, "preinf-step 3 phase=%u desired=%u wakes=%u/%u ctrl=%u/%u pressure=%d/%u rx=%llu\n",
        s_pump.state.preinfusion.phase, s_pump.state.desired_percent,
        s_pump_worker_wakes, wakes_before_bloom,
        coffee_control_inspect(&s_control_core).preinfusion_active, coffee_control_inspect(&s_control_core).pump_enabled,
        s_pressure_status.filtered_pressure_millibar,
        s_pressure_status.sample_fresh,
        (unsigned long long)s_pressure_status.received_us);
    if (!state.shot_recorder.active() ||
        s_pump.state.preinfusion.phase != COFFEE_PREINFUSION_BLOOM ||
        s_pump.state.desired_percent != 0 ||
        coffee_control_inspect(&s_control_core).pump_enabled ||
        s_pump_worker_wakes != wakes_before_bloom + 1U) return false;
    uint8_t active_lcc[5];
    make_active_brew_frame(active_lcc);
    coffee_control_event_t framed = {};
    if (!forward_preinfusion_frame(COFFEE_DIR_LCC_TO_GICAR, active_lcc,
            sizeof(active_lcc), 1610000U, &framed) ||
        (framed.output[2] & 0x30U) != 0x20U) return false;
    const bool bloom_input_processed = process_lcc_control_record(
        &state, true, true, false, true, 1620000U);
    if (!bloom_input_processed) return false;
    state.shot_recorder.live_summary(&live);
    if (state.brew_input.pump || !state.brew_input.original_pump ||
        !state.brew_input.original_valve ||
        !coffee_brew_original_path_active(&state.brew_input,
            live.start_monotonic_us)) return false;
    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      1650000U, 35);
    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      1750000U, 40);
    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      1850000U, 45);
    state.shot_recorder.live_summary(&live);
    if (live.has_cup_onset) return false;

    s_pressure_status.sample_valid = 0;
    s_pressure_status.sample_fresh = 0;
    if (!parse_gicar_cycle_at(&state, false, 2090000U)) return false;
    const bool normal_input_processed = process_lcc_control_record(
        &state, boundary == ORIGINAL_PUMP_ON, boundary != ORIGINAL_STOP,
        false, boundary != ORIGINAL_STOP, 2100000U);
    if (!normal_input_processed) return false;
    if (boundary == ORIGINAL_STOP) {
        uint8_t stopped_lcc[5];
        make_brew_path_lcc_frame(false, false, stopped_lcc);
        if (!forward_preinfusion_frame(COFFEE_DIR_LCC_TO_GICAR, stopped_lcc,
                sizeof(stopped_lcc), 2100000U, &framed) ||
            (framed.output[2] & 0x30U) != 0 ||
            coffee_control_inspect(&s_control_core).preinfusion_active) return false;
    }
    // Regression: old UART observations used to silently pause an active
    // bloom at its deadline. Both cases must resume through the real owner.
    if (boundary == STALE_LCC)
        state.brew_input.original_lcc_rx_us = 1599999U;
    if (boundary == STALE_GICAR)
        state.brew_input.last_gicar_rx_us = 1599999U;
    if (boundary == MACHINE_END)
        state.shot_recorder.qualified_cycle(2100000U, 93.0f, 0.0f, false);
    if (boundary == STOP_PENDING) s_pump.stop.pending = 1;
    g_now_us = 2100000U;
    s_control_now_us = g_now_us;
    const uint32_t wakes_before_brewing = s_pump_worker_wakes;
    // The failed UART enable must not reset a command accepted after
    // publication, even though the same shot is still active.
    override_during_update = late_failure;
    publish_and_brew_step(&state);
    if (late_failure) {
        s_control_core_enabled = false;
        return !override_during_update && s_pump.state.active_override &&
            s_pump.state.desired_percent == 41 &&
            s_pump.state.desired_generation == override_generation &&
            s_pump.state.preinfusion.phase == COFFEE_PREINFUSION_BREWING;
    }
    fprintf(stderr, "preinf-step 4 boundary=%u phase=%u desired=%u wakes=%u/%u ctrl=%u/%u live=%u normal=%u onset=%u\n",
        static_cast<unsigned>(boundary), s_pump.state.preinfusion.phase,
        s_pump.state.desired_percent, s_pump_worker_wakes,
        wakes_before_brewing, coffee_control_inspect(&s_control_core).preinfusion_active,
        coffee_control_inspect(&s_control_core).pump_enabled, live.phase,
        live.preinfusion.normal_brew_start_us != 0U, live.has_cup_onset);
    state.shot_recorder.live_summary(&live);
    fprintf(stderr, "preinf-step 4a phase=%u normal=%llu onset=%u active=%u target=%u\n",
        live.phase,
        (unsigned long long)live.preinfusion.normal_brew_start_us,
        live.has_cup_onset, state.shot_recorder.active(),
        s_pump.state.desired_percent);
    if (boundary >= ORIGINAL_STOP) {
        if (coffee_control_inspect(&s_control_core).pump_enabled ||
            live.preinfusion.has_normal_brew_start_us ||
            s_pump_worker_wakes > wakes_before_brewing + 1U)
            return false;
        s_control_core_enabled = false;
        return true;
    }
    if (!state.shot_recorder.active() ||
        s_pump.state.preinfusion.phase != COFFEE_PREINFUSION_BREWING ||
        s_pump.state.desired_percent != 75 ||
        !coffee_control_inspect(&s_control_core).pump_enabled ||
        s_pump_worker_wakes != wakes_before_brewing + 1U ||
        live.has_cup_onset || live.preinfusion.normal_brew_start_us != 2100000U)
        return false;
    make_brew_path_lcc_frame(boundary == ORIGINAL_PUMP_ON, true, active_lcc);
    if (!forward_preinfusion_frame(COFFEE_DIR_LCC_TO_GICAR, active_lcc,
            sizeof(active_lcc), 2110000U, &framed) ||
        (framed.output[2] & 0x30U) != 0x30U) return false;
    fprintf(stderr, "preinf-step 5 main frame=%u\n", framed.output[2] & 0x30U);

    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      2200000U, 50);
    g_now_us = 2200000U; s_control_now_us = g_now_us;
    s_pressure_status.sample_sequence += 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      2300000U, 55);
    g_now_us = 2300000U; s_control_now_us = g_now_us;
    s_pressure_status.sample_sequence += 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    state.shot_recorder.live_summary(&live);
    fprintf(stderr, "preinf-step 6 onset=%u onsetus=%llu last=%llu\n",
        live.has_cup_onset, (unsigned long long)live.cup_onset_us,
        (unsigned long long)s_pump.state.flow.last_control_us);
    if (!live.has_cup_onset || live.cup_onset_us != 2100000U ||
        s_pump.state.flow.last_control_us != 0) return false;
    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      2800000U, 60);
    g_now_us = 2800000U; s_control_now_us = g_now_us;
    s_pressure_status.sample_sequence += 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    fprintf(stderr, "preinf-step 7 last=%llu\n",
        (unsigned long long)s_pump.state.flow.last_control_us);
    if (s_pump.state.flow.last_control_us != 0) return false;
    if (!parse_gicar_cycle_at(&state, false, 3090000U) ||
        !process_lcc_control_record(&state, boundary == ORIGINAL_PUMP_ON,
                                    true, true, true, 3090000U)) return false;
    live_scale_sample(&state.shot_recorder, address, ++scale_sequence,
                      3100000U, 65);
    g_now_us = 3100000U; s_control_now_us = g_now_us;
    s_pressure_status.sample_sequence += 1;
    s_pressure_status.sample_valid = 1;
    s_pressure_status.sample_fresh = 1;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.received_us = g_now_us;
    publish_and_brew_step(&state);
    fprintf(stderr, "preinf-step 8 last=%llu reason=%u target=%u\n",
        (unsigned long long)s_pump.state.flow.last_control_us,
        s_pump.state.flow.reason, s_pump.state.desired_percent);
    if (s_pump.state.flow.last_control_us != 0U ||
        s_pump.state.flow.reason !=
            COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING ||
        s_pump.state.desired_percent != 75) return false;

    FakeQueue failure_queue = {};
    failure_queue.capacity = 64;
    s_shot_event_queue = &failure_queue;
    s_status = {};
    s_pump.state = {};
    coffee_pump_strength_init(&s_pump.state);
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    s_control_core = {};
    coffee_control_core_init(&s_control_core);
    s_preinfusion_stop_calls = 0;
    s_pressure_status = {};
    s_pressure_status.sample_valid = 0;
    s_pressure_status.sample_fresh = 0;
    s_pressure_status.has_filtered_pressure = 1;
    s_pressure_status.filtered_pressure_millibar = 2500;
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    snprintf(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id), "bloom-failure");
    snprintf(s_recipes.seed_selected().recipe.name, sizeof(s_recipes.seed_selected().recipe.name),
             "Bloom failure");
    s_recipes.seed_selected().recipe.revision = 1;
    s_recipes.seed_selected().recipe.pump_strength_percent = 75;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.target_time_s = 28.0f;
    s_recipes.seed_selected().recipe.preinfusion_enabled = 1;
    s_recipes.seed_selected().recipe.preinfusion_start_percent = 26;
    s_recipes.seed_selected().recipe.preinfusion_target_pressure_mbar = 3000;
    s_recipes.seed_selected().recipe.bloom_duration_s = 0.5f;
    {
        const auto choice = s_recipes.selected();
        coffee_recipes_select(&choice.recipe, &choice.program);
    }
    TelemetryState failure_state = {};
    s_control_now_us = 4000000U;
    if (!parse_gicar_cycle_at(&failure_state, false, 4000000U)) return false;
    s_pressure_status.received_us = 4000000U;
    s_control_now_us = 4100000U;
    const bool failure_start_parsed =
        parse_gicar_cycle_at(&failure_state, true, 4100000U);
    if (!failure_start_parsed) return false;
    g_now_us = 4150000U; s_control_now_us = g_now_us;
    publish_and_brew_step(&failure_state);
    if (s_preinfusion_stop_calls != 0 ||
        !coffee_control_inspect(&s_control_core).preinfusion_active) return false;
    coffee_shot_live_summary_t admission_failure_live = {};
    failure_state.shot_recorder.live_summary(&admission_failure_live);
    if (admission_failure_live.preinfusion.failure_reason !=
            COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE ||
        s_preinfusion_stop_calls != 0) return false;

    const coffee_builtin_frame_descriptor_t *gicar_builtin =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    uint8_t gicar_frame[COFFEE_BUILTIN_MAX_FRAME_BYTES] = {};
    gicar_frame[0] = gicar_builtin->header;
    unsigned gicar_sum = 0;
    for (uint8_t index = 0; index < gicar_builtin->checksum_offset; ++index)
        gicar_sum += gicar_frame[index];
    gicar_frame[gicar_builtin->checksum_offset] = static_cast<uint8_t>(
        gicar_sum & gicar_builtin->checksum_mask);
    if (!forward_preinfusion_frame(COFFEE_DIR_GICAR_TO_LCC, gicar_frame,
            gicar_builtin->length, 4210000U, &framed) ||
        framed.preinfusion_stop || s_preinfusion_stop_calls != 0 ||
        coffee_builtin_signal_extract(COFFEE_BUILTIN_SIGNAL_BREW_BUTTON,
                                      framed.output)) return false;
    uint8_t stopped[5];
    make_brew_path_lcc_frame(false, false, stopped);
    if (!forward_preinfusion_frame(COFFEE_DIR_LCC_TO_GICAR, stopped,
            sizeof(stopped), 4300000U, &framed) ||
        (framed.output[2] & 0x30U) != 0 ||
        !process_lcc_control_record(&failure_state, false, false, false,
                                    false, 4300100U)) return false;
    failure_state.shot_recorder.native_stop(4300200U,
        COFFEE_SHOT_INTERRUPTED, COFFEE_SHOT_THERMAL_CLOSE_OWNER_REVOKED);
    bool failure_persisted = false;
    for (uint32_t index = 0; index < failure_queue.count; ++index) {
        const coffee_shot_event_t &event = failure_queue.events[index];
        if (event.type == COFFEE_SHOT_EVENT_TERMINAL &&
            event.preinfusion.failure_reason ==
                COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE)
            failure_persisted = true;
    }
    s_control_core_enabled = false;
    if (!failure_persisted) return false;
    return true;
}

static int pump_sample_percent(const FakeQueue &queue, const char *shot_id,
                               uint16_t sample_index) {
    for (uint32_t i = 0; i < queue.count; ++i) {
        const coffee_shot_event_t &event = queue.events[i];
        if (event.type != COFFEE_SHOT_EVENT_SAMPLE ||
            event.sample_index != sample_index ||
            strcmp(event.start.id, shot_id) != 0) continue;
        return event.pump_strength_percent_valid ?
            event.pump_strength_percent : -1;
    }
    return -2;
}

static bool parse_gicar_cycle_at(TelemetryState *state, bool pressed,
                                 uint64_t at_us) {
    g_now_us = at_us + 1000;
    return parse_gicar_cycle(state, pressed, at_us);
}

extern "C" void replay_client_begin(void);
extern "C" int replay_client_handoff(void);

static bool replay_client_during_shot(TelemetryState &telemetry, FakeQueue &queue,
        const char *id) {
    char dir[] = "/tmp/coffee-client-XXXXXX";
    assert(mkdtemp(dir));
    char path[128];
    snprintf(path, sizeof(path), "%s/shot.db", dir);
    auto &db = storage.db;
    assert(coffee_shot_store_open(&db, path) == SQLITE_OK);
    static char output[COFFEE_SHOT_JOB_RESULT_MAX];
    storage.json = output;
    coffee_shot_request_t request = {};
    auto issue = [&](uint8_t kind, const char *expected) {
        reset_job_slots();
        request.kind = kind;
        coffee_shot_request_t queued = {};
        s_shot_job_queue = &queued;
        s_query_ui_observed_job_id = coffee_data_plane_shot_submit(&request);
        assert(s_query_ui_observed_job_id != 0 && request.job_id == s_query_ui_observed_job_id);
        s_query_ui_observed_state = 0;
        assert(coffee_storage_test_query(&storage));
        const auto slot = job_status(request.job_id);
        assert(s_query_ui_observed_state == slot.state);
        if (!expected) {
            assert(slot.state == 3 && slot.length == 0 && slot.error[0]);
            return;
        }
        assert(slot.state == 2 && slot.length && slot.length == strlen(output));
        if (slot.length <= sizeof(slot.bytes))
            assert(memcmp(slot.bytes, output, slot.length) == 0);
        for (uint32_t offset = 0; offset < slot.length;) {
            uint8_t bytes[1024];
            uint16_t length, total;
            assert(coffee_data_plane_job_payload(request.job_id, offset, bytes,
                                                 sizeof(bytes), &length, &total));
            assert(total == slot.length && length && offset + length <= total);
            assert(memcmp(bytes, output + offset, length) == 0);
            offset += length;
        }
        assert(strstr(output, expected));
    };
    auto &edit = request.recipe;
    strcpy(edit.id, "espresso");
    strcpy(edit.name, "Espresso");
    strcpy(edit.coffee_kind, "espresso");
    strcpy(edit.coffee_beans, "House");
    edit.coffee_weight_g = 18;
    edit.grind_number = 9;
    edit.grind_letter = 'E';
    edit.pump_strength_percent = 75;
    edit.target_output_g = 40;
    edit.target_time_s = 30;
    coffee_shot_recipe_t saved = {};
    issue(COFFEE_SHOT_REQUEST_RECIPE_CREATE, "\"revision\":1");
    assert(coffee_shot_store_recipe_detail(&db, edit.id, 0, &saved) == SQLITE_OK);
    assert(queue.count && queue.events[0].start.recipe_revision == saved.revision);
    assert(persist_queue(&queue));
    edit.expected_revision = saved.revision;
    edit.pump_strength_percent = 65;
    issue(COFFEE_SHOT_REQUEST_RECIPE_REVISE, "\"revision\":2");
    strcpy(request.id, edit.id);
    request.revision = 2;
    issue(COFFEE_SHOT_REQUEST_RECIPE_SELECT, "\"pump_strength_percent\":65");
    assert(s_recipes.live().recipe.revision == 1 && s_recipes.selected().recipe.revision == 2);
    assert(coffee_data_plane_pump_strength_override(56, id, 0));
    const auto generation = s_pump.state.desired_generation;
    coffee_pump_turn_t late = {};
    late.receipt.percent = 43;
    assert(coffee_drive_receipt(&s_pump, COFFEE_DIMMER_ACK, &late));
    assert(s_pump.state.desired_percent == 56 && s_pump.state.acknowledged_percent == 43 &&
        s_pump.state.desired_generation == generation && s_pump.state.shot_recipe_percent == 75);

    // Revoke and replace the client between the second and third bytes.
    // The control core checks that the original frame emerges unmodified.
    assert(coffee_identity_matches_locked("a"));
    coffee_panel_power(true);
    assert(coffee_wake_request_locked("a", 30, 0, true));
    assert(replay_client_handoff() == 0);
    assert(boot_calls == 3 && published_workers == 1 && launches == 3);
    uint64_t deadline;
    assert(coffee_identity_matches_locked("b") && !coffee_wake_take_locked(&deadline));
    assert(!s_pump.state.active_override && !s_pump.state.shot_active &&
        telemetry.shot_recorder.active() && s_recipes.live().recipe.revision == 1);
    for (uint64_t at = 7000000; at < 12000000; at += 1000000)
        assert(parse_gicar_cycle_at(&telemetry, false, at));
    assert(parse_gicar_cycle_at(&telemetry, true, 12000000));
    assert(persist_queue(&queue));
    coffee_shot_record_t shot = {};
    assert(coffee_shot_store_shot_detail(&db, id, &shot) == SQLITE_OK);
    assert(shot.recipe.revision == 1 && shot.recipe.pump_strength_percent == 75);
    assert(!strcmp(shot.identity.runtime_id, "a") &&
           !strcmp(shot.identity.profile_revision, "profile") &&
           !strcmp(shot.identity.firmware_revision, "firmware"));

    strcpy(request.id, id);
    issue(COFFEE_SHOT_REQUEST_SHOT_DETAIL, "\"recipe_revision\":1");
    request.limit = 4;
    request.recording_columns = 1;
    issue(COFFEE_SHOT_REQUEST_RECORDING_SAMPLES, "\"items\":[");
    request.recording_columns = 2;
    issue(COFFEE_SHOT_REQUEST_RECORDING_SAMPLES, "\"items\":[");
    issue(COFFEE_SHOT_REQUEST_RECORDING_PRESSURE_EVENTS, "\"items\":[");
    issue(COFFEE_SHOT_REQUEST_RECORDING_SCALE_EVENTS, "\"items\":[");
    request.recording_columns = 0;
    issue(COFFEE_SHOT_REQUEST_SHOT_PAGE, "\"total_count\":");
    issue(COFFEE_SHOT_REQUEST_SHOT_SAMPLES, "\"items\":[");
    issue(COFFEE_SHOT_REQUEST_SHOT_SCALE_EVENTS, "\"items\":[");
    issue(COFFEE_SHOT_REQUEST_SHOT_PRESSURE_EVENTS, "\"items\":[");
    issue(COFFEE_SHOT_REQUEST_FLOW_DEBUG_PAGE, "\"records\":[");
    issue(COFFEE_SHOT_REQUEST_REVIEW_GET, "\"revision\":0");
    request.review = {};
    strcpy(request.review.notes, "balanced");
    issue(COFFEE_SHOT_REQUEST_REVIEW_SAVE, "\"notes\":\"balanced\"");
    issue(COFFEE_SHOT_REQUEST_REVIEW_SAVE, nullptr); // stale revision
    assert(db.ready);
    request.stop_learning = {};
    strcpy(request.stop_learning.shot_id, id);
    strcpy(request.stop_learning.profile_key, "espresso");
    request.stop_learning.target_cg = 4000;
    request.stop_learning.final_yield_cg = 4100;
    coffee_stop_learning_runtime_status_t correction = {};
    issue(COFFEE_SHOT_REQUEST_STOP_LEARNING_UPDATE, "\"correction_cg\":25");
    assert(coffee_data_plane_stop_learning_status(&correction) &&
           !correction.pending && correction.loaded && correction.correction_cg == 25);
    issue(COFFEE_SHOT_REQUEST_STOP_LEARNING_RESET, "\"state\":\"reset\"");
    assert(coffee_data_plane_stop_learning_status(&correction) &&
           !correction.pending && correction.loaded && !correction.correction_cg);
    request.payload = {};
    coffee_temperature_learning_runtime_status_t thermal = {};
    issue(COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET, "\"state\":\"reset\"");
    assert(read_thermal(&thermal) &&
           !thermal.reset_pending && !thermal.pending && thermal.loaded && !thermal.error[0]);
    request.id[0] = 0;
    request.payload.statistics_page = {};
    request.payload.statistics_page.to_utc_us = INT64_MAX;
    issue(COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE, "\"snapshot_rowid\":");

    // A failed subsequent transaction must preserve both the completed
    // shot and the previously selected revision across a real reopen.
    edit.expected_revision = 2;
    edit.pump_strength_percent = 77;
    coffee_sqlite_vfs_fail_next(COFFEE_SQLITE_VFS_FAIL_SYNC);
    issue(COFFEE_SHOT_REQUEST_RECIPE_REVISE, nullptr);
    assert(storage.retry_at_us == now_us() + 5000000ULL);
    storage.retry_at_us = 0;
    assert(!db.ready && coffee_sqlite_vfs_test_failures_consumed() == 1);
    assert(storage_status().shot_store_state == 2 && storage_status().shot_store_error[0]);
    issue(COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET, nullptr);
    assert(read_thermal(&thermal) &&
           thermal.reset_pending && !thermal.pending && thermal.loaded &&
           !strcmp(thermal.error, "shot database is unavailable"));
    // Clear just the projection. Restoration must read the persisted
    // revision, even if a different choice is visible before reopen.
    s_recipes.seed_selected() = {};
    kShotDatabasePath = path;
    kShotDataDirectory = dir;
    stage_count = 0;
    assert(initialize_shot_store(storage, false));
    assert(stage_count == 0 && db.ready && !storage.retry_at_us);
    assert(read_thermal(&thermal) && thermal.loaded && thermal.reset_pending &&
           !strcmp(thermal.error, "shot database is unavailable"));
    assert(s_recipes.selected().recipe.revision == 2 &&
           s_recipes.selected().recipe.pump_strength_percent == 65);
    issue(COFFEE_SHOT_REQUEST_TEMPERATURE_LEARNING_RESET, "revision");
    assert(read_thermal(&thermal) && thermal.loaded && !thermal.reset_pending && !thermal.error[0]);
    assert(coffee_shot_store_shot_detail(&db, id, &shot) == SQLITE_OK && shot.recipe.revision == 1);
    // The queued profile is a separate allocation. Check the source
    // document survives a multi-chunk round trip and the response NUL.
    static char source[9000];
    memset(source, ' ', sizeof(source));
    source[0] = '{';
    source[sizeof(source)-1] = '}';
    auto *draft = static_cast<coffee_profile_write_t *>(calloc(1,sizeof(coffee_profile_write_t)));
    assert(draft);
    draft->kind = COFFEE_RECIPE_DRAFT;
    draft->text = source;
    draft->text_length = sizeof(source);
    edit.profile = draft;
    edit.expected_revision = 0;
    strcpy(edit.id, "draft");
    issue(COFFEE_SHOT_REQUEST_RECIPE_CREATE, "\"profile_kind\":\"draft\"");
    edit.profile = nullptr;
    strcpy(request.id, "draft");
    request.revision = 1;
    issue(COFFEE_SHOT_REQUEST_RECIPE_DETAIL, "\"profile\":{");
    const char *profile = strstr(output, "\"profile\":") + strlen("\"profile\":");
    assert(!memcmp(profile, source, sizeof(source)) && !strcmp(profile + sizeof(source), "}"));
    issue(COFFEE_SHOT_REQUEST_RECIPE_SELECT, nullptr);
    assert(s_recipes.selected().recipe.revision == 2);
    issue(COFFEE_SHOT_REQUEST_RECIPE_ARCHIVE, "\"archived\":true");
    // Import both a ramp and a hold through the same job queue as
    // profile_save. The stored percentage follows the opening command.
    strcpy(edit.id, "drive");
    for (unsigned revision = 0; revision < 2; ++revision) {
        auto *stages = static_cast<coffee_profile_write_t *>(calloc(1,sizeof(coffee_profile_write_t)));
        assert(stages);
        stages->kind = COFFEE_RECIPE_STAGES;
        stages->text = "{}";
        stages->text_length = 2;
        stages->program.version = COFFEE_RECIPE_PROFILE_VERSION;
        stages->program.stage_count = 1;
        auto &opening = stages->program.stages[0];
        opening.pump = COFFEE_PROFILE_PUMP_DRIVE;
        opening.start = 47.5f;
        opening.end = 83.5f;
        opening.curve = revision ? COFFEE_PROFILE_CURVE_HOLD : COFFEE_PROFILE_CURVE_LINEAR;
        opening.axis = COFFEE_PROFILE_STAGE_TIME;
        opening.span = 3;
        edit.profile = stages;
        edit.expected_revision = revision;
        edit.pump_strength_percent = 0;
        issue(revision ? COFFEE_SHOT_REQUEST_RECIPE_REVISE : COFFEE_SHOT_REQUEST_RECIPE_CREATE,
              revision ? "\"pump_strength_percent\":83" : "\"pump_strength_percent\":47");
        edit.profile = nullptr;
    }
    // Losing the selected row must fail the whole restore, leaving
    // the machine's last published program intact until retry.
    auto *catalogue = static_cast<sqlite3 *>(coffee_shot_store_test_db(&db));
    assert(sqlite3_exec(catalogue, "DELETE FROM selected_recipe", nullptr, nullptr, nullptr) == SQLITE_OK);
    reset_job_slots();
    storage.json = nullptr;
    coffee_shot_store_close(&db);
    assert(!initialize_shot_store(storage, true));
    assert(!db.ready && storage.retry_at_us == now_us() + 5000000ULL &&
           storage_status().shot_store_state == 2 && strstr(storage_status().shot_store_error, "selected recipe read failed"));
    assert(stage_count == 5 && stages[4].failed &&
           !strcmp(stages[4].name, "sqlite_selected_recipe_returned"));
    assert(s_recipes.selected().recipe.revision == 2 && s_recipes.selected().recipe.pump_strength_percent == 65);
    unlink(path);
    rmdir(dir);
    return true;
}

static bool idle_manual_handoff_case(bool replay = false) {
    FakeQueue local = {};
    FakeQueue &queue = replay ? startup_events : local;
    if (replay) {
        replay_client_begin();
        assert(coffee_data_plane_started() && s_shot_event_queue == &queue);
        assert(boot_calls == 3 && published_workers == 1 && launches == 3);
        assert(s_status.touch_input_available);
        const auto initial_status = storage_status();
        assert(initial_status.storage_errors == 2 &&
               !strcmp(initial_status.storage_error, "storage task"));
        assert(isnan(s_snapshot.temperature_c) && isnan(s_snapshot.sensor_temperature_c));
        assert(s_snapshot.sample_age_ms == UINT32_MAX && s_snapshot.steam_mode_known &&
               !s_snapshot.steam_mode && s_snapshot.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW);
        assert(s_snapshot.effective_target_temperature_c == 96.0f &&
               s_snapshot.display_offset_c == 10.0f);
        assert(s_status.shot_queue_capacity == queue.capacity);
        const auto &initial = s_recipes.selected().recipe;
        assert(initial.is_unspecified && !strcmp(initial.id, "unspecified") &&
               !strcmp(s_pump.state.selected_recipe_id, initial.id) &&
               s_pump.state.selected_recipe_revision == initial.revision &&
               s_pump.state.selected_percent == COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT);
    } else {
        reset_brew_decision_scratch();
        queue.capacity = 16;
        s_shot_event_queue = &queue;
        s_status = {};
        coffee_event_reset();
        coffee_pump_strength_init(&s_pump.state);
    }
    coffee_pump_strength_worker_available(&s_pump.state, true, nullptr);
    coffee_shot_recipe_t recipe = {};
    strcpy(recipe.id, "espresso");
    strcpy(recipe.name, "Espresso");
    recipe.revision = 1;
    recipe.pump_strength_percent = 75;
    recipe.target_output_g = 40.0f;
    recipe.target_time_s = 30.0f;
    const coffee_profile_program_t program = {};
    coffee_recipes_select(&recipe, &program);
    coffee_pump_strength_startup_calibration_update(&s_pump.state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    if (!coffee_data_plane_pump_flow_configure(true, 0,
            s_pump.state.flow_revision) ||
        !coffee_data_plane_pump_strength_override(43, nullptr,
            s_pump.state.idle_generation)) return false;

    TelemetryState telemetry = {};
    if (!parse_gicar_cycle_at(&telemetry, false, 1000000) ||
        !parse_gicar_cycle_at(&telemetry, true, 2000000) || queue.count != 1 ||
        queue.events[0].type != COFFEE_SHOT_EVENT_START) return false;
    g_now_us = 2000000;
    publish_and_brew_step(&telemetry);
    fprintf(stderr, "idle-step 1 active=%u desired=%u flowbase=%g manual=%u idle=%u\n",
        s_pump.state.shot_active, s_pump.state.desired_percent,
        s_pump.state.flow.base_percent, s_pump.state.flow.manual_suspended,
        s_pump.state.idle_request_valid);
    coffee_brew_runtime_snapshot_t owner_diag = {};
    coffee_data_plane_brew_runtime_snapshot(&owner_diag);
    fprintf(stderr, "owner diag live=%u/%s recipe=%u/%s rev=%u target=%g pump=%u/%s desired=%u flowbase=%g override=%u controller=%u/%s fresh=%u/%u pressure=%d/%u time=%llu\n",
        owner_diag.shot_live.phase, owner_diag.shot_live.shot_id,
        owner_diag.pump_recipe.valid, owner_diag.pump_recipe.recipe_id,
        owner_diag.pump_recipe.recipe_revision,
        owner_diag.pump_recipe.target_output_g, s_pump.state.shot_active,
        s_pump.state.shot_id, s_pump.state.desired_percent,
        s_pump.state.flow.base_percent, s_pump.state.active_override,
        s_brew_pump_decision->candidate.shot_active,
        s_brew_pump_decision->candidate.shot_id,
        owner_diag.pump_measurements.pressure_valid,
        owner_diag.pump_measurements.pressure_fresh,
        owner_diag.pump_measurements.filtered_pressure_mbar,
        owner_diag.pump_measurements.pressure_sequence,
        (unsigned long long)owner_diag.pump_measurements.captured_us);
    char first_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    snprintf(first_shot_id, sizeof(first_shot_id), "%s",
             queue.events[0].start.id);
    if (!s_pump.state.shot_active || s_pump.state.active_override ||
        s_pump.state.shot_recipe_percent != 75 ||
        s_pump.state.desired_percent != 43 ||
        s_pump.state.flow.base_percent != 43.0f ||
        s_pump.state.flow.manual_suspended ||
        s_pump.state.idle_request_valid ||
        !parse_gicar_cycle_at(&telemetry, false, 3000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 4000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 5000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 6000000) ||
        pump_sample_percent(queue, first_shot_id, 0) != 43) return false;
    if (replay) return replay_client_during_shot(telemetry, queue, first_shot_id);
    fprintf(stderr, "idle-step 2\n");

    if (!coffee_data_plane_pump_strength_override(56, first_shot_id, 0) ||
        !parse_gicar_cycle_at(&telemetry, false, 7000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 8000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 9000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 10000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 11000000) ||
        s_pump.state.desired_percent != 56 ||
        pump_sample_percent(queue, first_shot_id, 1) != 56 ||
        !parse_gicar_cycle_at(&telemetry, true, 12000000)) return false;
    fprintf(stderr, "idle-step 3 desired=%u active=%u\n",
        s_pump.state.desired_percent, s_pump.state.shot_active);
    g_now_us = 12001000;
    publish_and_brew_step(&telemetry);
    if (s_pump.state.shot_active || s_pump.state.active_override ||
        s_pump.state.idle_request_valid ||
        s_pump.state.desired_percent != 100 ||
        !s_pump.state.idle_apply_pending) return false;
    fprintf(stderr, "idle-step 4 desired=%u active=%u idle=%u\n",
        s_pump.state.desired_percent, s_pump.state.shot_active,
        s_pump.state.idle_apply_pending);

    // The ordinary post-shot 100% target does not become the next recipe's
    // active-shot target.
    if (!parse_gicar_cycle_at(&telemetry, false, 13000000)) return false;
    uint32_t second_start_index = queue.count;
    if (!parse_gicar_cycle_at(&telemetry, true, 14000000) ||
        queue.count <= second_start_index ||
        queue.events[second_start_index].type != COFFEE_SHOT_EVENT_START)
        return false;
    g_now_us = 14000000;
    publish_and_brew_step(&telemetry);
    fprintf(stderr, "idle-step 5 active=%u desired=%u recipe=%u\n",
        s_pump.state.shot_active, s_pump.state.desired_percent,
        s_pump.state.shot_recipe_percent);
    if (!s_pump.state.shot_active || s_pump.state.active_override ||
        s_pump.state.desired_percent != 75) return false;
    char second_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    snprintf(second_shot_id, sizeof(second_shot_id), "%s",
             queue.events[second_start_index].start.id);
    if (!parse_gicar_cycle_at(&telemetry, false, 15000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 16000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 17000000) ||
        !parse_gicar_cycle_at(&telemetry, false, 18000000) ||
        pump_sample_percent(queue, second_shot_id, 0) != 75 ||
        !parse_gicar_cycle_at(&telemetry, true, 19000000)) return false;
    fprintf(stderr, "idle-step 6 desired=%u active=%u sample=%u\n",
        s_pump.state.desired_percent, s_pump.state.shot_active,
        pump_sample_percent(queue, second_shot_id, 0));
    g_now_us = 19001000;
    publish_and_brew_step(&telemetry);
    fprintf(stderr, "idle-step 7 desired=%u active=%u\n",
        s_pump.state.desired_percent, s_pump.state.shot_active);
    if (s_pump.state.shot_active || s_pump.state.desired_percent != 100)
        return false;

    // An explicit idle reset clears a manual idle target before shot start.
    if (!coffee_data_plane_pump_strength_override(43, nullptr,
            s_pump.state.idle_generation) ||
        !coffee_data_plane_pump_strength_reset(nullptr,
            s_pump.state.idle_generation) ||
        s_pump.state.idle_request_valid ||
        s_pump.state.desired_percent != 100 ||
        !parse_gicar_cycle_at(&telemetry, false, 20000000)) return false;
    const uint32_t third_start_index = queue.count;
    if (!parse_gicar_cycle_at(&telemetry, true, 21000000) ||
        queue.count <= third_start_index ||
        queue.events[third_start_index].type != COFFEE_SHOT_EVENT_START)
        return false;
    g_now_us = 21000000;
    publish_and_brew_step(&telemetry);
    if (s_pump.state.active_override ||
        s_pump.state.desired_percent != 75) return false;
    char third_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    snprintf(third_shot_id, sizeof(third_shot_id), "%s",
             queue.events[third_start_index].start.id);
    return parse_gicar_cycle_at(&telemetry, false, 22000000) &&
        parse_gicar_cycle_at(&telemetry, false, 23000000) &&
        parse_gicar_cycle_at(&telemetry, false, 24000000) &&
        parse_gicar_cycle_at(&telemetry, false, 25000000) &&
        pump_sample_percent(queue, third_shot_id, 0) == 75;
}

static bool patch_gicar_cycle(TelemetryState *state, bool original_pressed,
                              bool output_pressed, uint64_t at_us) {
    uint8_t original[18] = {};
    uint8_t output[18] = {};
    original[0] = output[0] = 0x81;
    original[8] = output[8] = 2;
    original[9] = output[9] = 63;
    original[10] = output[10] = 127;
    original[1] = original_pressed ? 0x08 : 0;
    output[1] = output_pressed ? 0x08 : 0;
    unsigned original_sum = 0, output_sum = 0;
    for (size_t i = 0; i < 17; ++i) {
        original_sum += original[i];
        output_sum += output[i];
    }
    original[17] = static_cast<uint8_t>(original_sum & 0x7fU);
    output[17] = static_cast<uint8_t>(output_sum & 0x7fU);
    coffee_capture_record_t record = {};
    record.sequence = ++g_capture_sequence;
    record.direction = COFFEE_DIR_GICAR_TO_LCC;
    record.origin = COFFEE_ORIGIN_CONTROL;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = sizeof(original);
    record.tx_fifo_enqueued = sizeof(output);
    record.rx_read_us = at_us;
    record.tx_fifo_enqueued_us = at_us + 100;
    record.timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE;
    record.record_type = 1;
    record.control_action = 1;
    record.output_length = sizeof(output);
    memcpy(record.bytes, original, sizeof(original));
    memcpy(record.output_bytes, output, sizeof(output));
    const uint32_t sequence_before = state->cycle->sequence;
    process_telemetry_record(state, record);
    return state->cycle->sequence == sequence_before + 1;
}

static bool native_gicar_reading_loss_case() {
    char directory[] = "/tmp/coffee-shot-gicar-loss-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_event_reset();

    coffee_shot_recipe_input_t recipe = {};
    snprintf(recipe.id, sizeof(recipe.id), "loss-recipe");
    snprintf(recipe.name, sizeof(recipe.name), "Before recovery");
    snprintf(recipe.coffee_kind, sizeof(recipe.coffee_kind), "espresso");
    snprintf(recipe.coffee_beans, sizeof(recipe.coffee_beans), "Test beans");
    recipe.coffee_weight_g = 18.0f;
    recipe.grind_number = 9;
    recipe.grind_letter = 'E';
    recipe.target_time_s = 28.0f;
    recipe.target_output_g = 36.0f;
    recipe.pump_strength_percent = 100;
    coffee_shot_recipe_t selected = {};
    if (coffee_shot_store_recipe_create(&storage.db, &recipe,
            &selected) != SQLITE_OK ||
        coffee_shot_store_recipe_select(&storage.db, recipe.id, 1,
            &selected) != SQLITE_OK) return false;
    StartContext start = {};
    snprintf(start.recipe_id, sizeof(start.recipe_id), "%s", selected.id);
    start.recipe_revision = selected.revision;

    FakeQueue queue = {};
    queue.capacity = 1;
    s_shot_event_queue = &queue;
    TelemetryState telemetry = {};
    telemetry.cycle.seed().brew_active = -1;
    telemetry.shot_recorder.configure(nullptr, nullptr,
                                      make_start, &start);
    if (!parse_gicar_cycle(&telemetry, false, 1000000) ||
        !parse_gicar_cycle(&telemetry, true, 2000000) || queue.count != 1 ||
        strcmp(queue.events[0].start.id, "queue-shot-1") != 0) {
        fprintf(stderr, "GICAR first start failed count=%u id=%s\n",
            queue.count, queue.count ? queue.events[0].start.id : "none");
        return false;
    }
    if (!parse_gicar_cycle(&telemetry, false, 3000000) ||
        !parse_gicar_cycle(&telemetry, false, 4000000) ||
        !parse_gicar_cycle(&telemetry, false, 5000000) ||
        !parse_gicar_cycle(&telemetry, false, 6000000) ||
        !telemetry.shot_recorder.active() || has_loss() ||
        s_status.shot_queue_dropped == 0 || queue.count != 1) {
        fprintf(stderr, "GICAR initial drop failed active=%u loss=%u seq=%llu count=%u\n",
            telemetry.shot_recorder.active(),
            has_loss(),
            static_cast<unsigned long long>(pending_loss().failed_sequence), queue.count);
        return false;
    }

    coffee_shot_live_summary_t before_ack = {};
    telemetry.shot_recorder.live_summary(&before_ack);
    const bool active_before_ack = telemetry.shot_recorder.active();
    if (!active_before_ack || strcmp(before_ack.shot_id, "queue-shot-1") != 0)
        return false;
    if (!persist_queue(&queue)) return false;

    recipe.expected_revision = 1;
    snprintf(recipe.name, sizeof(recipe.name), "After recovery");
    recipe.target_output_g = 38.0f;
    if (coffee_shot_store_recipe_revise(&storage.db, &recipe,
            &selected) != SQLITE_OK ||
        coffee_shot_store_recipe_select(&storage.db, recipe.id, 2,
            &selected) != SQLITE_OK) return false;
    snprintf(start.recipe_id, sizeof(start.recipe_id), "%s", selected.id);
    start.recipe_revision = selected.revision;
    if (has_loss()) return false;
    coffee_shot_live_summary_t after_ack = {};
    telemetry.shot_recorder.live_summary(&after_ack);
    if (memcmp(&before_ack, &after_ack, sizeof(before_ack)) != 0 ||
        telemetry.shot_recorder.active() != active_before_ack) return false;

    coffee_shot_record_t first = {};
    coffee_shot_sample_page_t samples = {};
    coffee_shot_page_t shots = {};
    if (coffee_shot_store_shot_detail(&storage.db, "queue-shot-1",
            &first) != SQLITE_NOTFOUND || coffee_shot_store_shot_page(
            &storage.db, 0, 8, &shots) != SQLITE_OK || shots.count != 0 ||
        coffee_shot_store_sample_page(&storage.db, "queue-shot-1", 0, 8,
            &samples) != SQLITE_NOTFOUND) return false;

    queue.capacity = 16;
    if (!parse_gicar_cycle(&telemetry, true, 7000000) ||
        !persist_queue(&queue) ||
        !parse_gicar_cycle(&telemetry, false, 8000000) ||
        telemetry.shot_recorder.active()) return false;
    if (coffee_shot_store_shot_detail(&storage.db, "queue-shot-1",
            &first) != SQLITE_OK || first.status != COFFEE_SHOT_INCOMPLETE ||
        first.identity.recipe_revision != 1 ||
        !(first.quality_flags & COFFEE_SHOT_QUALITY_SEQUENCE_GAP)) return false;
    if (!parse_gicar_cycle(&telemetry, true, 9000000) || queue.count != 1 ||
        queue.events[0].type != COFFEE_SHOT_EVENT_START ||
        queue.events[0].start.recipe_revision != 2 ||
        strcmp(queue.events[0].start.recipe_id, "loss-recipe") != 0 ||
        !persist_queue(&queue) ||
        coffee_shot_store_shot_detail(&storage.db, "queue-shot-2",
            &first) != SQLITE_NOTFOUND) return false;
    bool second_frames_ok = parse_gicar_cycle(&telemetry, false, 9100000) &&
        parse_gicar_cycle(&telemetry, false, 10000000) &&
        parse_gicar_cycle(&telemetry, false, 11000000) &&
        parse_gicar_cycle(&telemetry, false, 12000000) &&
        parse_gicar_cycle(&telemetry, false, 13000000) &&
        parse_gicar_cycle(&telemetry, false, 14000000) &&
        parse_gicar_cycle(&telemetry, true, 14100000);
    const bool second_persist_ok = second_frames_ok && persist_queue(&queue);
    const int second_detail_rc = coffee_shot_store_shot_detail(
        &storage.db, "queue-shot-2", &first);
    if (!second_persist_ok || second_detail_rc != SQLITE_OK ||
        first.status != COFFEE_SHOT_COMPLETE ||
        first.identity.recipe_revision != 2) return false;

    // A 4.9-second shot is live, then closes without a history row.
    if (!parse_gicar_cycle(&telemetry, false, 14200000) ||
        !parse_gicar_cycle(&telemetry, true, 15000000) ||
        queue.count != 1 ||
        queue.events[0].type != COFFEE_SHOT_EVENT_START ||
        strcmp(queue.events[0].start.id, "queue-shot-3") != 0 ||
        !parse_gicar_cycle(&telemetry, false, 15100000) ||
        !patch_gicar_cycle(&telemetry, false, true, 19900000) ||
        telemetry.shot_recorder.active()) return false;
    bool short_terminal_found = false;
    for (uint32_t i = 0; i < queue.count; ++i) {
        const coffee_shot_event_t &event = queue.events[i];
        if (event.type != COFFEE_SHOT_EVENT_TERMINAL) continue;
        if (event.event_at_us - event.start.start_monotonic_us != 4900000ULL)
            return false;
        short_terminal_found = true;
    }
    if (!short_terminal_found || !persist_queue(&queue) ||
        coffee_shot_store_shot_detail(&storage.db, "queue-shot-3",
            &first) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_page(&storage.db, 0, 8, &shots) != SQLITE_OK ||
        shots.count != 2) return false;

    // A normal-duration shot reaches history through the same parser owner.
    if (!parse_gicar_cycle(&telemetry, false, 20000000) ||
        !parse_gicar_cycle(&telemetry, true, 20100000) || queue.count != 1 ||
        queue.events[0].type != COFFEE_SHOT_EVENT_START ||
        strcmp(queue.events[0].start.id, "queue-shot-4") != 0 ||
        !persist_queue(&queue)) return false;
    bool long_shot_frames_ok =
        parse_gicar_cycle(&telemetry, false, 20200000);
    for (uint64_t at = 21000000; long_shot_frames_ok && at <= 30000000;
         at += 1000000) {
        long_shot_frames_ok = parse_gicar_cycle(&telemetry, false, at);
    }
    if (!long_shot_frames_ok ||
        !patch_gicar_cycle(&telemetry, false, true, 30200000) ||
        telemetry.shot_recorder.active() || !persist_queue(&queue) ||
        coffee_shot_store_shot_detail(&storage.db, "queue-shot-4",
            &first) != SQLITE_OK || first.status != COFFEE_SHOT_COMPLETE ||
        first.end_monotonic_us - first.start_monotonic_us != 10100000ULL ||
        coffee_shot_store_shot_page(&storage.db, 0, 8, &shots) != SQLITE_OK ||
        shots.count != 3) return false;

    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path); unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static bool loss_before_close_case() {
    char directory[] = "/tmp/coffee-shot-loss-close-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_event_reset();
    FakeQueue queue = {};
    queue.capacity = 8;
    s_shot_event_queue = &queue;

    coffee_shot_event_t start_a = {};
    start_a.type = COFFEE_SHOT_EVENT_START;
    start_a.sequence = 1;
    start_a.event_at_us = 100000000;
    snprintf(start_a.start.id, sizeof(start_a.start.id), "close-primary");
    snprintf(start_a.start.recipe_id, sizeof(start_a.start.recipe_id),
             "unspecified");
    snprintf(start_a.start.runtime_id, sizeof(start_a.start.runtime_id),
             "runtime-q");
    snprintf(start_a.start.firmware_revision,
             sizeof(start_a.start.firmware_revision), "firmware-q");
    snprintf(start_a.start.profile_revision,
             sizeof(start_a.start.profile_revision), "profile-q");
    start_a.start.recipe_revision = 1;
    start_a.start.metric_definition_revision = 1;
    start_a.start.start_monotonic_us = start_a.event_at_us;
    coffee_shot_event_t terminal_a = {};
    terminal_a.type = COFFEE_SHOT_EVENT_TERMINAL;
    terminal_a.sequence = 2;
    terminal_a.expected_sequence = 2;
    terminal_a.event_at_us = start_a.event_at_us +
        COFFEE_SHOT_MINIMUM_DURATION_US;
    terminal_a.start = start_a.start;
    terminal_a.terminal_status = COFFEE_SHOT_COMPLETE;

    coffee_shot_event_t start_b = start_a;
    start_b.event_at_us = 200000000;
    start_b.start = start_a.start;
    snprintf(start_b.start.id, sizeof(start_b.start.id), "close-secondary");
    start_b.start.start_monotonic_us = start_b.event_at_us;
    coffee_shot_event_t terminal_b = terminal_a;
    terminal_b.event_at_us = start_b.event_at_us +
        COFFEE_SHOT_MINIMUM_DURATION_US;
    terminal_b.start = start_b.start;

    queue.events[0] = start_a;
    queue.events[1] = terminal_a;
    queue.events[2] = start_b;
    queue.events[3] = terminal_b;
    queue.count = 4;

    coffee_event_lost(&terminal_a);
    coffee_event_lost(&terminal_b);
    const auto closed = pending_loss();
    if (!closed.has_secondary ||
        strcmp(closed.start.id, "close-primary") != 0 ||
        strcmp(closed.secondary_start.id, "close-secondary") != 0 ||
        !persist_queue(&queue) || has_loss()) return false;

    coffee_shot_record_t record = {};
    coffee_shot_page_t shots = {};
    if (coffee_shot_store_shot_detail(&storage.db, "close-primary",
            &record) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_detail(&storage.db, "close-secondary",
            &record) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_page(&storage.db, 0, 8, &shots) != SQLITE_OK ||
        shots.count != 0) return false;

    coffee_shot_event_t later_start = start_a;
    later_start.event_at_us = 300000000;
    later_start.start = start_a.start;
    snprintf(later_start.start.id, sizeof(later_start.start.id), "after-loss");
    later_start.start.start_monotonic_us = later_start.event_at_us;
    coffee_shot_event_t later_terminal = terminal_a;
    later_terminal.event_at_us = later_start.event_at_us +
        COFFEE_SHOT_MINIMUM_DURATION_US;
    later_terminal.start = later_start.start;
    queue.events[0] = later_start;
    queue.events[1] = later_terminal;
    queue.count = 2;
    if (!persist_queue(&queue) ||
        coffee_shot_store_shot_detail(&storage.db, "after-loss", &record) !=
            SQLITE_OK || record.status != COFFEE_SHOT_COMPLETE) return false;

    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static bool overlap_late_loss_case() {
    char directory[] = "/tmp/coffee-shot-overlap-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_event_reset();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;
    StartContext start = {};
    CoffeeShotRecorder recorder{};
    recorder.configure(nullptr, nullptr, make_start, &start);
    recorder.qualified_cycle(100, 90.0f, 10.0f, false);
    recorder.qualified_cycle(200, 90.0f, 10.0f, true);
    recorder.qualified_cycle(300, 91.0f, 10.0f, true);
    uint8_t heater_on[5];
    make_lcc_frame(true, heater_on);
    coffee_capture_record_t output = {};
    output.direction = COFFEE_DIR_LCC_TO_GICAR;
    output.origin = COFFEE_ORIGIN_MIRRORED;
    output.flags = COFFEE_CAPTURE_COMPLETE;
    output.length = 5;
    output.tx_fifo_enqueued = 5;
    output.tx_fifo_enqueued_us = 350;
    output.timing_flags = COFFEE_TIMING_TX_ENQUEUE;
    memcpy(output.bytes, heater_on, sizeof(heater_on));
    recorder.capture_output(output);
    recorder.qualified_cycle(400, 92.0f, 10.0f, true);
    recorder.qualified_cycle(500, 93.0f, 10.0f, true);
    recorder.qualified_cycle(600, 94.0f, 10.0f, true);
    if (!persist_queue(&queue)) return false;
    recorder.qualified_cycle(700, 95.0f, 10.0f, false);
    if (!persist_queue(&queue)) return false;
    queue.capacity = 1;
    recorder.qualified_cycle(800, 90.0f, 10.0f, true);
    if (queue.count != 1 ||
        queue.events[0].type != COFFEE_SHOT_EVENT_START ||
        strcmp(queue.events[0].start.id, "queue-shot-2") != 0 ||
        has_loss()) return false;
    output.tx_fifo_enqueued_us = 350;
    recorder.capture_output(output);
    if (queue.count != 1 || has_loss())
        return false;

    if (!persist_queue(&queue)) return false;
    coffee_shot_record_t record = {};
    coffee_shot_page_t shots = {};
    if (coffee_shot_store_shot_detail(&storage.db, "queue-shot-1", &record) !=
            SQLITE_NOTFOUND ||
        coffee_shot_store_shot_detail(&storage.db, "queue-shot-2", &record) !=
            SQLITE_NOTFOUND ||
        coffee_shot_store_shot_page(&storage.db, 0, 8, &shots) != SQLITE_OK ||
        shots.count != 0) return false;
    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static bool run_drop_case(uint32_t capacity, uint8_t failed_type,
                          uint16_t expected_samples) {
    (void)expected_samples;
    char directory[] = "/tmp/coffee-shot-pipeline-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_event_reset();
    FakeQueue queue = {};
    queue.capacity = capacity;
    s_shot_event_queue = &queue;
    StartContext start = {};
    CoffeeShotRecorder recorder{};
    recorder.configure(nullptr, nullptr, make_start, &start);
    recorder.qualified_cycle(100, 90.0f, 10.0f, false);
    recorder.qualified_cycle(200, 91.0f, 10.0f, true);
    if (failed_type == COFFEE_SHOT_EVENT_SAMPLE) {
        recorder.qualified_cycle(1000000, 92.0f, 10.0f, true);
        recorder.qualified_cycle(2000000, 93.0f, 10.0f, true);
        recorder.qualified_cycle(3000000, 94.0f, 10.0f, true);
        recorder.qualified_cycle(5000200, 95.0f, 10.0f, true);
        coffee_pressure_event_t pressure = {};
        pressure.kind = COFFEE_PRESSURE_EVENT_SAMPLE;
        pressure.received_us = 5000100;
        pressure.sequence = 1;
        pressure.generation = 1;
        pressure.has_sample = 1;
        pressure.pressure_valid = 1;
        pressure.has_filtered_pressure = 1;
        pressure.filtered_pressure_millibar = 9000;
        pressure.raw_pressure_millibar = 9000;
        pressure.calibration_version = 1;
        recorder.pressure_event(pressure);
        if (s_status.shot_queue_last_drop_event != COFFEE_SHOT_EVENT_PRESSURE)
            return false;
    } else if (failed_type == COFFEE_SHOT_EVENT_TERMINAL) {
        recorder.qualified_cycle(1000000, 92.0f, 10.0f, true);
        recorder.qualified_cycle(2000000, 93.0f, 10.0f, true);
        recorder.qualified_cycle(3000000, 94.0f, 10.0f, true);
        recorder.qualified_cycle(4000000, 95.0f, 10.0f, true);
        recorder.qualified_cycle(5000200, 96.0f, 10.0f, false);
    }
    if (failed_type != COFFEE_SHOT_EVENT_START) {
        // Reproduce a stalled consumer: regular readings exhaust their
        // allowance, but the observed stop must still reach SQLite.
        if (has_loss() || s_status.shot_queue_dropped == 0 ||
            !persist_queue(&queue)) return false;
        if (failed_type == COFFEE_SHOT_EVENT_SAMPLE) {
            queue.capacity = 16;
            recorder.qualified_cycle(6000200, 96.0f, 10.0f, false);
            if (!persist_queue(&queue)) return false;
        }
        coffee_shot_record_t retained = {};
        coffee_shot_sample_page_t samples = {};
        if (coffee_shot_store_shot_detail(&storage.db, "queue-shot-1",
                &retained) != SQLITE_OK ||
            retained.status != COFFEE_SHOT_INCOMPLETE ||
            !(retained.quality_flags & COFFEE_SHOT_QUALITY_SEQUENCE_GAP) ||
            !retained.has_end || retained.end_monotonic_us < 5000200 ||
            coffee_shot_store_sample_page(&storage.db, "queue-shot-1",
                0, 8, &samples) != SQLITE_OK ||
            (failed_type == COFFEE_SHOT_EVENT_SAMPLE && samples.count == 0))
            return false;
        coffee_shot_store_close(&storage.db);
        char journal[272] = {};
        snprintf(journal, sizeof(journal), "%s-journal", path);
        unlink(path); unlink(journal); rmdir(directory);
        return true;
    }
    if (!has_loss() ||
        queue.count != capacity) {
        fprintf(stderr, "drop stage failed type=%u loss=%u queue=%u/%u\n",
            failed_type, has_loss(),
            queue.count, capacity);
        return false;
    }
    const uint32_t generation = pending_loss().generation;
    coffee_shot_live_summary_t before_ack = {};
    recorder.live_summary(&before_ack);
    const bool active_before_ack = recorder.active();
    const uint8_t cycles_before_ack = recorder.partial_cycles();
    if (failed_type != COFFEE_SHOT_EVENT_TERMINAL &&
        strcmp(before_ack.shot_id, "queue-shot-1") != 0) return false;
    if (!persist_queue(&queue)) {
        fprintf(stderr, "drop queue processing failed type=%u\n", failed_type);
        return false;
    }
    if (has_loss() && !coffee_storage_test_loss(&storage)) {
        fprintf(stderr, "drop latch processing failed type=%u\n", failed_type);
        return false;
    }
    if (has_loss())
        { fprintf(stderr, "drop ack failed type=%u pending=%u generation=%u\n",
            failed_type, has_loss(), generation);
          return false; }

    coffee_shot_record_t record = {};
    coffee_shot_sample_page_t samples = {};
    coffee_shot_page_t shots = {};
    if (coffee_shot_store_shot_detail(&storage.db, "queue-shot-1",
            &record) != SQLITE_NOTFOUND ||
        coffee_shot_store_sample_page(&storage.db, "queue-shot-1", 0, 8,
            &samples) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_page(&storage.db, 0, 8, &shots) != SQLITE_OK ||
        shots.count != 0) {
        fprintf(stderr, "drop database persistence failed type=%u rc=%d samples=%u shots=%u\n",
            failed_type, coffee_shot_store_shot_detail(&storage.db,
                "queue-shot-1", &record), samples.count, shots.count);
        fprintf(stderr, "drop database error: %s\n", storage.db.error);
        return false;
    }

    coffee_shot_live_summary_t after_ack = {};
    recorder.live_summary(&after_ack);
    if (recorder.active() != active_before_ack ||
        recorder.partial_cycles() != cycles_before_ack ||
        memcmp(&before_ack, &after_ack, sizeof(before_ack)) != 0) return false;

    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path);
    unlink(journal);
    rmdir(directory);
    return true;
}

static bool loss_snapshot_interleaving_case() {
    char directory[] = "/tmp/coffee-shot-interleave-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_event_reset();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;

    coffee_shot_event_t start = {};
    start.type = COFFEE_SHOT_EVENT_START;
    start.sequence = 1;
    start.event_at_us = 1000000;
    snprintf(start.start.id, sizeof(start.start.id), "interleave-one");
    snprintf(start.start.recipe_id, sizeof(start.start.recipe_id), "unspecified");
    snprintf(start.start.runtime_id, sizeof(start.start.runtime_id), "runtime-queue");
    snprintf(start.start.firmware_revision, sizeof(start.start.firmware_revision), "firmware-q");
    snprintf(start.start.profile_revision, sizeof(start.start.profile_revision), "profile-q");
    start.start.recipe_revision = 1;
    start.start.metric_definition_revision = 1;
    start.start.start_monotonic_us = start.event_at_us;
    if (coffee_shot_store_apply_event(&storage.db, &start) != SQLITE_OK)
        return false;
    coffee_shot_event_t prefix = {};
    prefix.type = COFFEE_SHOT_EVENT_SAMPLE;
    prefix.sequence = 2;
    prefix.event_at_us = 1540000;
    prefix.start = start.start;
    prefix.sample_index = 0;
    prefix.interval_start_us = 1000000;
    prefix.interval_end_us = 1540000;
    prefix.cycle_count = 5;
    prefix.temperature_valid = 1;
    prefix.temperature_observations = 5;
    prefix.temperature_mean_c = 93.0f;
    prefix.display_offset_mean_c = 10.0f;
    prefix.heat_valid = 1;
    prefix.heater_observations = 4;
    prefix.heater_percent = 50.0f;
    if (coffee_shot_store_apply_event(&storage.db, &prefix) != SQLITE_OK)
        return false;

    coffee_shot_event_t failed = {};
    failed.type = COFFEE_SHOT_EVENT_SAMPLE;
    failed.sequence = 3;
    failed.event_at_us = 6540000;
    failed.start = start.start;
    failed.quality_flags = COFFEE_SHOT_QUALITY_STORAGE_LOSS;
    failed.cycle_count = 5;
    failed.interval_start_us = 1540000;
    failed.interval_end_us = failed.event_at_us;
    const uint32_t generation = coffee_event_lost(&failed);
    if (pending_loss().revision != 1 || generation == 0)
        return false;

    s_inject_secondary_loss = true;
    if (coffee_storage_test_loss(&storage)) return false;
    const auto updated = pending_loss();
    if (updated.revision != 2 || updated.generation != generation ||
        queue.count != 0) return false;
    coffee_shot_record_t first = {}, second = {};
    if (coffee_shot_store_shot_detail(&storage.db, "interleave-one",
            &first) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_detail(&storage.db, "interleave-two",
            &second) != SQLITE_NOTFOUND) return false;

    if (!coffee_storage_test_loss(&storage) || has_loss() ||
        queue.count != 0 ||
        coffee_shot_store_shot_detail(&storage.db, "interleave-one",
            &first) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_detail(&storage.db, "interleave-two",
            &second) != SQLITE_NOTFOUND) return false;
    coffee_shot_store_close(&storage.db);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    if (coffee_shot_store_shot_detail(&storage.db, "interleave-one",
            &first) != SQLITE_NOTFOUND ||
        coffee_shot_store_shot_detail(&storage.db, "interleave-two",
            &second) != SQLITE_NOTFOUND) return false;
    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static bool input_gap_quality_case() {
    char directory[] = "/tmp/coffee-shot-input-gap-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_event_reset();
    FakeQueue queue = {};
    queue.capacity = 16;
    s_shot_event_queue = &queue;
    StartContext start = {};
    CoffeeShotRecorder recorder{};
    recorder.configure(nullptr, nullptr, make_start, &start);
    recorder.qualified_cycle(1000000, 90.0f, 10.0f, false);
    recorder.qualified_cycle(2000000, 91.0f, 10.0f, true);
    recorder.qualified_cycle(3000000, 92.0f, 10.0f, true);
    recorder.qualified_cycle(4000000, 93.0f, 10.0f, true);
    recorder.qualified_cycle(5000000, 94.0f, 10.0f, true);
    recorder.qualified_cycle(6000000, 95.0f, 10.0f, true);
    recorder.qualified_cycle(7000000, 95.0f, 10.0f, true);
    recorder.qualified_cycle(8000000, 95.0f, 10.0f, true);
    recorder.qualified_cycle(9000000, 95.0f, 10.0f, true);
    recorder.qualified_cycle(10000000, 95.0f, 10.0f, true);
    recorder.qualified_cycle(11000000, 95.0f, 10.0f, true);
    recorder.transport_gap(12000000,
        COFFEE_SHOT_QUALITY_STALE_MACHINE |
        COFFEE_SHOT_QUALITY_TELEMETRY_GAP);
    if (recorder.active() || queue.count < 3) {
        fprintf(stderr, "input gap recorder shape active=%u queue=%u\n",
            recorder.active(), queue.count);
        return false;
    }
    if (!persist_queue(&queue)) {
        fprintf(stderr, "input gap queue persistence failed\n");
        return false;
    }
    coffee_shot_record_t record = {};
    const int detail_rc = coffee_shot_store_shot_detail(&storage.db,
        "queue-shot-1", &record);
    if (detail_rc != SQLITE_OK ||
        record.status != COFFEE_SHOT_INTERRUPTED || !record.has_end ||
        (record.quality_flags & COFFEE_SHOT_QUALITY_STALE_MACHINE) == 0 ||
        (record.quality_flags & COFFEE_SHOT_QUALITY_TELEMETRY_GAP) == 0) {
        fprintf(stderr, "input gap row rc=%d status=%u end=%u flags=%u dropped=%u store=%u loss=%u\n",
            detail_rc, record.status, record.has_end, record.quality_flags,
            storage_status().shot_admission_dropped, storage.db.ready,
            has_loss());
        return false;
    }
    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path); unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static bool recipe_page_job_result_case() {
    char directory[] = "/tmp/coffee-shot-pages-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    for (unsigned i = 0; i < 8; ++i) {
        coffee_shot_recipe_input_t input = {};
        snprintf(input.id, sizeof(input.id), "escape-%02u", i);
        const size_t name_length = sizeof(input.name) - 1;
        const size_t kind_length = sizeof(input.coffee_kind) - 1;
        const size_t beans_length = sizeof(input.coffee_beans) - 1;
        for (size_t j = 0; j < name_length; ++j)
            input.name[j] = j % 2 == 0 ? '"' : '\\';
        for (size_t j = 0; j < kind_length; ++j)
            input.coffee_kind[j] = j % 2 == 0 ? '"' : '\\';
        for (size_t j = 0; j < beans_length; ++j)
            input.coffee_beans[j] = j % 2 == 0 ? '"' : '\\';
        input.coffee_weight_g = 18.0f;
        input.grind_number = 8;
        input.grind_letter = 'D';
        input.target_time_s = 28.0f;
        input.target_output_g = 36.0f;
        input.pump_strength_percent = 100;
        if (i == 0) {
            input.preinfusion_enabled = 1;
            input.preinfusion_start_percent = 26;
            input.preinfusion_target_pressure_mbar = 3200;
            input.bloom_duration_s = 6.5f;
            input.pressurized_bloom_duration_s = 4.0f;
        }
        coffee_shot_recipe_t created = {};
        if (coffee_shot_store_recipe_create(&storage.db, &input,
                &created) != SQLITE_OK) return false;
        if (i == 0 && (!created.preinfusion_enabled ||
                created.preinfusion_start_percent != 26 ||
                created.preinfusion_target_pressure_mbar != 3200 ||
                created.bloom_duration_s != 6.5f ||
                created.pressurized_bloom_duration_s != 4.0f)) return false;
    }
    reset_job_slots();
    const uint32_t page_job = coffee_job_fixture(5, 1);
    uint32_t offset = 0;
    char json[COFFEE_LOG_PAGE_MAX] = {};
    for (unsigned page_index = 0; page_index < 4; ++page_index) {
        coffee_shot_recipe_page_t page = {};
        if (coffee_shot_store_recipe_page(&storage.db, offset, 8, false,
                &page) != SQLITE_OK) return false;
        uint32_t next_offset = offset;
        uint8_t eof = 0;
        const size_t length = coffee_shot_json_recipe_page_bounded(
            &page, offset, json, sizeof(json), &next_offset, &eof);
        if (length == 0 || length > COFFEE_LOG_PAGE_MAX) return false;
        if (page_index == 0 &&
            (strstr(json, "\"preinfusion_enabled\":true") == nullptr ||
             strstr(json, "\"preinfusion_start_percent\":26") == nullptr ||
             strstr(json, "\"preinfusion_target_pressure_mbar\":3200") == nullptr ||
             strstr(json, "\"bloom_duration_s\":6.5") == nullptr ||
             strstr(json, "\"pressurized_bloom_duration_s\":4") == nullptr)) return false;
        coffee_job_delivery_t receipt = {};
        receipt.length = length;
        receipt.next_offset = next_offset;
        receipt.eof = eof;
        coffee_job_json(page_job, json, &receipt, sizeof(json));
        const auto job = job_status(page_job);
        if (job.state != 2 || job.length != length ||
            job.next_offset != next_offset || job.eof != eof) return false;
        printf("JOB_PAGE|%u|%u|%.*s\n", job.next_offset, job.eof,
               job.length, job.bytes);
        if (eof) {
            coffee_shot_store_close(&storage.db);
            char journal[272] = {};
            snprintf(journal, sizeof(journal), "%s-journal", path);
            unlink(path); unlink(journal); rmdir(directory);
            return true;
        }
        if (next_offset <= offset) return false;
        offset = next_offset;
    }
    return false;
}

static bool preinfusion_shot_detail_roundtrip_case() {
    char directory[] = "/tmp/coffee-preinfusion-shots-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    coffee_shot_recipe_input_t recipe_input = {};
    snprintf(recipe_input.id, sizeof(recipe_input.id), "preinfusion-a");
    snprintf(recipe_input.name, sizeof(recipe_input.name), "Bloom test");
    snprintf(recipe_input.coffee_kind, sizeof(recipe_input.coffee_kind), "espresso");
    snprintf(recipe_input.coffee_beans, sizeof(recipe_input.coffee_beans), "Test beans");
    recipe_input.coffee_weight_g = 18.0f;
    recipe_input.grind_number = 9;
    recipe_input.grind_letter = 'E';
    recipe_input.target_time_s = 28.0f;
    recipe_input.target_output_g = 36.0f;
    recipe_input.pump_strength_percent = 75;
    recipe_input.preinfusion_enabled = 1;
    recipe_input.preinfusion_start_percent = 26;
    recipe_input.preinfusion_target_pressure_mbar = 3200;
    recipe_input.bloom_duration_s = 6.5f;
    recipe_input.pressurized_bloom_duration_s = 3.0f;
    coffee_shot_recipe_input_t too_short = recipe_input;
    snprintf(too_short.id, sizeof(too_short.id), "bloom-too-short");
    too_short.bloom_duration_s = 0.099f;
    coffee_shot_recipe_t rejected = {};
    if (coffee_shot_store_recipe_create(&storage.db, &too_short,
            &rejected) == SQLITE_OK) return false;
    coffee_shot_recipe_input_t minimum = recipe_input;
    snprintf(minimum.id, sizeof(minimum.id), "bloom-minimum");
    minimum.bloom_duration_s = 0.1f;
    coffee_shot_recipe_t minimum_recipe = {};
    if (coffee_shot_store_recipe_create(&storage.db, &minimum,
            &minimum_recipe) != SQLITE_OK ||
        minimum_recipe.bloom_duration_s != 0.1f) return false;
    coffee_shot_recipe_t recipe = {};
    if (coffee_shot_store_recipe_create(&storage.db, &recipe_input,
            &recipe) != SQLITE_OK || !recipe.preinfusion_enabled ||
        recipe.preinfusion_start_percent != 26 ||
        recipe.preinfusion_target_pressure_mbar != 3200 ||
        recipe.bloom_duration_s != 6.5f ||
        recipe.pressurized_bloom_duration_s != 3.0f) return false;

    const char *ids[] = {"preinfusion-complete", "preinfusion-bloom-stop",
                         "preinfusion-pressure-timeout"};
    for (unsigned index = 0; index < 3; ++index) {
        const uint64_t start_us = 1000000ULL + index * 10000000ULL;
        coffee_shot_event_t start = {};
        start.type = COFFEE_SHOT_EVENT_START;
        start.sequence = 1;
        start.event_at_us = start_us;
        snprintf(start.start.id, sizeof(start.start.id), "%s", ids[index]);
        snprintf(start.start.recipe_id, sizeof(start.start.recipe_id),
                 "preinfusion-a");
        snprintf(start.start.runtime_id, sizeof(start.start.runtime_id),
                 "runtime-preinfusion");
        snprintf(start.start.firmware_revision,
                 sizeof(start.start.firmware_revision), "firmware-preinfusion");
        snprintf(start.start.profile_revision,
                 sizeof(start.start.profile_revision), "profile-preinfusion");
        start.start.recipe_revision = 1;
        start.start.preinfusion_enabled = 1;
        start.start.metric_definition_revision = 1;
        start.start.start_monotonic_us = start_us;
        if (coffee_shot_store_apply_event(&storage.db, &start) != SQLITE_OK)
            return false;
        coffee_shot_event_t sample = {};
        sample.type = COFFEE_SHOT_EVENT_SAMPLE;
        sample.sequence = 2;
        sample.event_at_us = start_us + 5000000ULL;
        sample.start = start.start;
        sample.sample_index = 0;
        sample.interval_start_us = start_us;
        sample.interval_end_us = sample.event_at_us;
        sample.cycle_count = 5;
        sample.temperature_valid = 1;
        sample.temperature_observations = 5;
        sample.temperature_mean_c = 93.0f;
        sample.heat_valid = 1;
        sample.heater_observations = 5;
        sample.heater_percent = 40.0f;
        if (coffee_shot_store_apply_event(&storage.db, &sample) != SQLITE_OK)
            return false;
        coffee_shot_event_t terminal = {};
        terminal.type = COFFEE_SHOT_EVENT_TERMINAL;
        terminal.sequence = 3;
        terminal.expected_sequence = 3;
        terminal.event_at_us = sample.event_at_us;
        terminal.start = start.start;
        terminal.terminal_status = index == 0 ? COFFEE_SHOT_COMPLETE :
            COFFEE_SHOT_INTERRUPTED;
        if (index < 2) {
            terminal.preinfusion.has_bloom_start_us = 1;
            terminal.preinfusion.has_bloom_end_us = 1;
            terminal.preinfusion.bloom_start_us = start_us + 1000000ULL;
            terminal.preinfusion.bloom_end_us = start_us + 3000000ULL;
        }
        if (index == 0) {
            terminal.preinfusion.has_normal_brew_start_us = 1;
            terminal.preinfusion.normal_brew_start_us = start_us + 3000000ULL;
        } else if (index == 2) {
            terminal.preinfusion.failure_reason =
                COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_TIMEOUT;
        }
        if (coffee_shot_store_apply_event(&storage.db, &terminal) != SQLITE_OK)
            return false;
        coffee_shot_record_t record = {};
        if (coffee_shot_store_shot_detail(&storage.db, ids[index],
                &record) != SQLITE_OK ||
            record.recipe.preinfusion_enabled != 1 ||
            record.preinfusion.has_bloom_start_us != (index < 2) ||
            record.preinfusion.has_bloom_end_us != (index < 2) ||
            record.preinfusion.has_normal_brew_start_us != (index == 0) ||
            record.preinfusion.failure_reason !=
                (index == 2 ? COFFEE_SHOT_PREINFUSION_FAILURE_PRESSURE_TIMEOUT :
                              COFFEE_SHOT_PREINFUSION_FAILURE_NONE)) return false;
        if (index == 1 && (record.preinfusion.bloom_end_us !=
                start_us + 3000000ULL ||
                record.preinfusion.has_normal_brew_start_us)) return false;
        char json[COFFEE_LOG_PAGE_MAX] = {};
        const size_t length = coffee_shot_json_shot_detail(
            &record, json, sizeof(json));
        if (length == 0 || length >= sizeof(json)) return false;
        if (index == 2 &&
            strstr(json, "\"preinfusion_failure_reason\":\"pressure_timeout\"") == nullptr)
            return false;
    }
    // A queued machine-stop observation can predate a phase update already
    // published by the control clock. Persist the real recorder's terminal,
    // including a stop before bloom, during bloom, and after brewing starts.
    for (unsigned index = 0; index < 3; ++index) {
        StartContext start = {};
        start.next_id = 100 + index;
        snprintf(start.recipe_id, sizeof(start.recipe_id), "%s", recipe.id);
        start.recipe_revision = recipe.revision;
        int store_rc = SQLITE_OK;
        CoffeeShotRecorder recorder{};
        recorder.configure(
            [](void *context, coffee_shot_event_t *event, uint32_t *loss) {
                *loss = 0;
                const int rc = coffee_shot_store_apply_event(&storage.db, event);
                if (rc != SQLITE_OK) *static_cast<int *>(context) = rc;
                return rc == SQLITE_OK;
            }, &store_rc,
            [](void *context, uint64_t at, coffee_shot_start_t *identity) {
                if (!make_start(context, at, identity)) return false;
                identity->preinfusion_enabled = 1;
                return true;
            }, &start);
        recorder.qualified_cycle(900000U, 93.0f, 0.0f, false);
        recorder.qualified_cycle(1000000U, 93.0f, 0.0f, true);
        coffee_shot_preinfusion_t phase = {};
        phase.has_bloom_start_us = 1;
        phase.bloom_start_us = 7200000U;
        phase.has_bloom_end_us = 1;
        phase.bloom_end_us = 9100000U;
        phase.has_normal_brew_start_us = 1;
        phase.normal_brew_start_us = 9100000U;
        recorder.preinfusion_update(phase);
        const uint64_t stop_us[] = {6100000U, 9095000U, 9200000U};
        recorder.qualified_cycle(stop_us[index], 93.0f, 0.0f, false);
        coffee_shot_record_t record = {};
        char id[64];
        snprintf(id, sizeof(id), "queue-shot-%u", start.next_id);
        if (store_rc != SQLITE_OK ||
            coffee_shot_store_shot_detail(&storage.db, id, &record) != SQLITE_OK) {
            fprintf(stderr, "queued preinfusion stop %u failed store rc=%d\n",
                    index, store_rc);
            return false;
        }
        if (record.preinfusion.has_bloom_start_us != (index > 0) ||
            record.preinfusion.has_bloom_end_us != (index > 0) ||
            record.preinfusion.has_normal_brew_start_us != (index == 2) ||
            (index == 1 && record.preinfusion.bloom_end_us != stop_us[index]) ||
            (index == 2 && record.preinfusion.normal_brew_start_us != 9100000U))
            return false;
    }
    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    return true;
}

static bool sample_page_job_result_case() {
    char directory[] = "/tmp/coffee-shot-samples-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    if (coffee_shot_store_open(&storage.db, path) != SQLITE_OK) return false;
    const uint64_t base = static_cast<uint64_t>(INT64_MAX - 20000000LL);
    coffee_shot_event_t start = {};
    start.type = COFFEE_SHOT_EVENT_START;
    start.sequence = 1;
    start.event_at_us = base;
    snprintf(start.start.id, sizeof(start.start.id), "long-sample-shot");
    snprintf(start.start.recipe_id, sizeof(start.start.recipe_id), "unspecified");
    snprintf(start.start.runtime_id, sizeof(start.start.runtime_id), "runtime-pages");
    snprintf(start.start.firmware_revision, sizeof(start.start.firmware_revision), "firmware-pages");
    snprintf(start.start.profile_revision, sizeof(start.start.profile_revision), "profile-pages");
    start.start.recipe_revision = 1;
    start.start.metric_definition_revision = 1;
    start.start.start_monotonic_us = base;
    if (coffee_shot_store_apply_event(&storage.db, &start) != SQLITE_OK)
        return false;
    for (uint16_t i = 0; i < 20; ++i) {
        coffee_shot_event_t sample = {};
        sample.type = COFFEE_SHOT_EVENT_SAMPLE;
        sample.sequence = static_cast<uint64_t>(i) + 2;
        sample.event_at_us = base + (static_cast<uint64_t>(i) + 1) * 540000;
        sample.start = start.start;
        sample.sample_index = i;
        sample.interval_start_us = base + static_cast<uint64_t>(i) * 540000;
        sample.interval_end_us = sample.event_at_us;
        sample.cycle_count = 5;
        sample.temperature_valid = 1;
        sample.temperature_observations = 5;
        sample.temperature_mean_c = 93.1234f;
        sample.display_offset_mean_c = 10.0f;
        sample.heat_valid = 1;
        sample.heater_observations = 32;
        sample.heater_percent = 33.3333f;
        if (coffee_shot_store_apply_event(&storage.db, &sample) != SQLITE_OK)
            return false;
    }
    coffee_shot_event_t terminal = {};
    terminal.type = COFFEE_SHOT_EVENT_TERMINAL;
    terminal.sequence = 22;
    terminal.expected_sequence = 22;
    terminal.event_at_us = base + 12000000;
    terminal.start = start.start;
    terminal.terminal_status = COFFEE_SHOT_COMPLETE;
    if (coffee_shot_store_apply_event(&storage.db, &terminal) != SQLITE_OK)
        return false;
    reset_job_slots();
    const uint32_t page_job = coffee_job_fixture(6, 1);
    uint32_t offset = 0;
    char json[COFFEE_LOG_PAGE_MAX] = {};
    for (unsigned page_index = 0; page_index < 8; ++page_index) {
        coffee_shot_sample_page_t page = {};
        if (coffee_shot_store_sample_page(&storage.db, "long-sample-shot",
                offset, COFFEE_SHOT_SAMPLE_PAGE_MAX, &page) != SQLITE_OK)
            return false;
        uint32_t next_offset = offset;
        uint8_t eof = 0;
        const size_t length = coffee_shot_json_sample_page_bounded(
            &page, offset, json, sizeof(json), &next_offset, &eof);
        if (length == 0 || length > COFFEE_LOG_PAGE_MAX) return false;
        coffee_job_delivery_t receipt = {};
        receipt.length = length;
        receipt.next_offset = next_offset;
        receipt.eof = eof;
        coffee_job_json(page_job, json, &receipt, sizeof(json));
        const auto job = job_status(page_job);
        if (job.state != 2 || job.length != length ||
            job.next_offset != next_offset || job.eof != eof) return false;
        printf("JOB_SAMPLE_PAGE|%u|%u|%u|%.*s\n", offset,
               job.next_offset, job.eof, job.length, job.bytes);
        if (eof) {
            coffee_shot_store_close(&storage.db);
            char journal[272] = {};
            snprintf(journal, sizeof(journal), "%s-journal", path);
            unlink(path); unlink(journal); rmdir(directory);
            return true;
        }
        if (next_offset <= offset) return false;
        offset = next_offset;
    }
    return false;
}

static bool flow_debug_storage_roundtrip_case() {
    reset_brew_decision_scratch();
    char directory[] = "/tmp/coffee-flow-debug-XXXXXX";
    if (mkdtemp(directory) == nullptr) return false;
    char path[256] = {};
    snprintf(path, sizeof(path), "%s/db.sqlite3", directory);
    int open_rc = coffee_shot_store_open(&storage.db, path);
    if (open_rc != SQLITE_OK) { fprintf(stderr, "debug open=%d\n", open_rc); return false; }
    coffee_shot_event_t start = {};
    start.type = COFFEE_SHOT_EVENT_START;
    start.sequence = 1;
    start.event_at_us = 1000000;
    snprintf(start.start.id, sizeof(start.start.id), "flow-debug-shot");
    snprintf(start.start.recipe_id, sizeof(start.start.recipe_id), "unspecified");
    snprintf(start.start.runtime_id, sizeof(start.start.runtime_id), "runtime-debug");
    snprintf(start.start.firmware_revision,
        sizeof(start.start.firmware_revision), "fw");
    snprintf(start.start.profile_revision,
        sizeof(start.start.profile_revision), "profile");
    start.start.recipe_revision = 1;
    start.start.metric_definition_revision = 1;
    start.start.start_monotonic_us = start.event_at_us;
    int start_rc = coffee_shot_store_apply_event(&storage.db, &start);
    if (start_rc != SQLITE_OK) { fprintf(stderr, "debug start=%d %s\n", start_rc, storage.db.error); return false; }

    coffee_pump_flow_debug_status_t status = {};
    fail_capture_allocation = true;
    assert(!configure_capture(true));
    assert(coffee_data_plane_flow_debug_capture_status(&status) && !status.enabled);
    fail_capture_allocation = false;
    assert(configure_capture(true));
    assert(configure_capture(true) && capture_allocations == 1);
    auto &scratch = *s_brew_pump_decision;
    auto &slot = scratch.flow_debug_slot_index;
    auto &posterior = scratch.flow_learner.candidate;
    const auto id = start.start.id;
    char other[COFFEE_SHOT_ID_BYTES] = "different-shot";
    coffee_data_plane_set_identity(start.start.runtime_id, "profile-carry", "firmware-carry", "transport-carry");
    s_pump.state = {};
    coffee_capture_observe(&slot, true, id, start.event_at_us, &s_pump.state.flow_settings,
                           &s_pump.model, &posterior);
    assert(coffee_data_plane_flow_debug_capture_status(&status) &&
        status.enabled && status.active && !strcmp(status.active_shot_id, id));
    assert(status.decision_capacity == COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT);
    assert(!coffee_capture_reserve(other));
    assert(coffee_capture_reserve(id) && coffee_capture_reserve(id));
    coffee_pump_flow_debug_decision_t row = {};
    row.decision_us = 1500000;
    row.pressure_mbar = 6000;
    row.desired_percent = 55;
    row.flow_error_percent = 12;
    coffee_capture_decide(slot, other, &row);
    for (unsigned i = 0; i <= status.decision_capacity; ++i) {
        row.independent_observations = i < 2 ? 0 : (i < 4 ? 3 : 5);
        ++row.decision_us;
        coffee_capture_decide(slot, id, &row);
    }
    assert(coffee_data_plane_flow_debug_capture_status(&status) && status.dropped_decisions == 1);

    // A manual override blocks promotion. The real close still snapshots
    // the final accepted count, even without another decision.
    strcpy(scratch.flow_learning_shot_id, id);
    scratch.flow_learning_manual_override = 1;
    posterior.independent_observations = 17;
    s_pump.prior.independent_observations = 1;
    coffee_brew_runtime_snapshot_t closing = {};
    closing.input.now_us = 6000000;
    coffee_brew_pump_decision_status_t result = {};
    (void)coffee_data_plane_brew_pump_decision_step(&scratch, &closing, &result);
    assert(slot < 0 && !coffee_capture_reserve(id));
    assert(coffee_data_plane_flow_debug_capture_status(&status) && !status.active);
    assert(!coffee_debug_store(&storage.db));
    coffee_capture_complete(other, nullptr);
    coffee_capture_complete(id, nullptr);
    assert(!coffee_debug_store(&storage.db));
    coffee_pump_flow_debug_command_t command = {};
    command.sent_us = 1550000;
    command.acknowledged_us = command.finished_us = 6010000;
    command.percent = 55;
    command.result = COFFEE_PUMP_FLOW_DEBUG_COMMAND_ACK;
    coffee_capture_complete(id, &command);
    s_pump.state.shot_active = 1;
    assert(!coffee_debug_store(&storage.db));
    s_pump.state.shot_active = 0;
    coffee_shot_store_t foreign = {};
    assert(!coffee_debug_store(&foreign));
    // SQLite still has an open shot. The BUSY retry must retain the slot.
    assert(!coffee_debug_store(&storage.db));
    assert(!strcmp(storage_status().storage_operation, "flow-debug-store"));
    // The second slot accepts a new shot while the first awaits retry.
    int8_t pending = -1, overflow = -1;
    coffee_capture_observe(&pending, true, other, 6100000, &s_pump.state.flow_settings,
                           &s_pump.model, &posterior);
    coffee_capture_observe(&overflow, true, id, 6200000, &s_pump.state.flow_settings,
                           &s_pump.model, &posterior);
    assert(pending >= 0 && overflow < 0);
    assert(coffee_data_plane_flow_debug_capture_status(&status) && status.dropped_shots == 1);
    assert(configure_capture(false));
    coffee_capture_observe(&pending, false, other, 6300000, &s_pump.state.flow_settings,
                           &s_pump.model, &posterior);
    assert(coffee_data_plane_flow_debug_capture_status(&status) && !status.active &&
           status.dropped_shots == 2 && !status.storage_errors);

    coffee_shot_event_t terminal = {};
    terminal.type = COFFEE_SHOT_EVENT_TERMINAL;
    terminal.sequence = 2;
    terminal.expected_sequence = 2;
    terminal.event_at_us = 6000000;
    terminal.start = start.start;
    terminal.terminal_status = COFFEE_SHOT_COMPLETE;
    int terminal_rc = coffee_shot_store_apply_event(&storage.db, &terminal);
    if (terminal_rc != SQLITE_OK) { fprintf(stderr, "debug terminal=%d %s\n", terminal_rc, storage.db.error); return false; }
    coffee_shot_record_t stored_shot = {};
    int detail_rc = coffee_shot_store_shot_detail(&storage.db,
        "flow-debug-shot", &stored_shot);
    if (detail_rc != SQLITE_OK) { fprintf(stderr, "debug detail=%d status=%u end=%llu %s\n", detail_rc, stored_shot.status, (unsigned long long)stored_shot.end_monotonic_us, storage.db.error); return false; }
    assert(coffee_debug_store(&storage.db));
    assert(!coffee_debug_store(&storage.db));
    coffee_pump_flow_debug_page_t page = {};
    assert(coffee_shot_store_flow_debug_page(&storage.db, id, 0, 6, &page) == SQLITE_OK);
    assert(page.count == 6 && !page.eof && page.next_offset == 6);
    coffee_pump_flow_debug_snapshot_wire_t snapshot = {};
    memcpy(&snapshot, page.records[0].payload, sizeof(snapshot));
    assert(!strcmp(snapshot.runtime_id, "runtime-debug") &&
        snapshot.format_version == COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION);
    for (unsigned i = 1; i < page.count; ++i) {
        coffee_pump_flow_debug_decision_wire_t decision = {};
        memcpy(&decision, page.records[i].payload, sizeof(decision));
        assert(decision.flow_error_percent == 12 && decision.sequence == i);
        assert(bool(decision.flags & COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED) == (i == 3 || i == 5));
    }
    const unsigned tail = status.decision_capacity + 1;
    assert(coffee_shot_store_flow_debug_page(&storage.db, id, tail, 4, &page) == SQLITE_OK);
    assert(page.count == 2 && page.eof && page.next_offset == tail + 2);
    assert(page.records[0].kind == COFFEE_PUMP_FLOW_DEBUG_ROW_COMMAND &&
           page.records[1].kind == COFFEE_PUMP_FLOW_DEBUG_ROW_END_SNAPSHOT);
    coffee_pump_flow_debug_command_wire_t receipt = {};
    memcpy(&receipt, page.records[0].payload, sizeof(receipt));
    assert(receipt.percent == 55 && receipt.acknowledged_us == 6010000);
    memcpy(&snapshot, page.records[1].payload, sizeof(snapshot));
    assert(snapshot.independent_observations == 17 && snapshot.dropped_decisions == 1);
    assert(configure_capture(false));
    coffee_data_plane_set_identity("runtime-carry", "profile-carry", "firmware-carry", "transport-carry");
    coffee_shot_store_close(&storage.db);
    char journal[272] = {};
    snprintf(journal, sizeof(journal), "%s-journal", path);
    unlink(path); unlink(journal); rmdir(directory);
    return true;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--replay")) {
        assert(coffee_target_profile(96.0f, false, nullptr));
        assert(idle_manual_handoff_case(true));
        assert(shot_query_owner_notification_case());
        return 0;
    }
    coffee_data_plane_set_identity("runtime-carry", "profile-carry", "firmware-carry", "transport-carry");
    if (argc == 3) {
        // A log failure must not prevent journal and database recovery.
        // Run this as a fresh process, before any previous task state.
        cold_start = true;
        kShotDataDirectory = argv[1];
        kShotDatabasePath = argv[2];
        resource_test::root=argv[1];
        const auto old=resource_test::root+"/"+resource_test::oversized_log;
        resource_test::seed(old,"old");
        assert(!truncate(old.c_str(),100ULL * 1024 * 1024 + 1));
        static char cold_json[COFFEE_SHOT_JOB_RESULT_MAX] = {};
        storage.json = cold_json;
        StorageDriver driver = {kStorageIoBufferBytes, COFFEE_SHOT_QUERY_BYTES, &storage};
        coffee_storage_task(&driver);
        const char *expected[] = {
            "storage_task_enter", "storage_mount_enter", "storage_mount_returned",
            "capture_log_open_enter", "capture_log_open_returned", "sqlite_directory_enter",
            "sqlite_open_migration_enter", "sqlite_open_migration_returned",
            "sqlite_selected_recipe_enter", "sqlite_store_ready", "storage_initialization_returned"};
        assert(stage_count == sizeof(expected)/sizeof(*expected));
        for (size_t i = 0; i < stage_count; ++i) {
            assert(!strcmp(expected[i],stages[i].name));
            assert(stages[i].failed == (i == 4));
        }
        assert(!strcmp(stages[4].status,"degraded") && !strcmp(stages[10].status,"ok"));
        coffee_shot_store_close(&storage.db);
        return 0;
    }
    assert(coffee_target_profile(96.0f, false, nullptr));
    assert(native_preinfusion_flow_case());
    assert(flow_debug_storage_roundtrip_case());
    assert(idle_manual_handoff_case());
    assert(live_summary_publication_case(false,
        LearningCloseRace::PRESSURE_REPUBLISH));
    assert(live_summary_publication_case(true,
        LearningCloseRace::MACHINE_STOP));
    assert(live_summary_publication_case(false,
        LearningCloseRace::AUTO_STOP_WAIT));
    assert(live_summary_publication_case(true,
        LearningCloseRace::AUTO_STOP_REVISION_CHANGE));
    assert(live_summary_publication_case(false,
        LearningCloseRace::MANUAL_OVERRIDE));
    assert(stale_brew_owner_observation_fence_case());
    assert(pressure_limiting_preserves_observations_and_output_priority(false));
    const auto fit = s_brew_pump_decision->flow_learner.shot_fit;
    assert(pressure_limiting_preserves_observations_and_output_priority(true));
    assert(!memcmp(&fit, &s_brew_pump_decision->flow_learner.shot_fit, sizeof(fit)));
    assert(configure_capture(false));
    assert(preinfusion_dataplane_control_composition_case(
        BloomBoundaryCase::ORIGINAL_PUMP_ON, false, true));
    assert(preinfusion_dataplane_control_composition_case(
        BloomBoundaryCase::ORIGINAL_PUMP_ON, true));
    assert(auto_stop_handoff_publication_case(false));
    assert(auto_stop_handoff_publication_case(true));
    assert(cleaning_auto_stop_cancellation_case());
    assert(flow_handback_publication_case());
    for (int boundary = ORIGINAL_PUMP_ON; boundary <= STOP_PENDING; ++boundary) {
        if (!preinfusion_dataplane_control_composition_case(
                static_cast<BloomBoundaryCase>(boundary))) {
            fprintf(stderr, "preinfusion composition boundary %d failed\n", boundary);
            return 1;
        }
    }
    assert(run_drop_case(0, COFFEE_SHOT_EVENT_START, 0));
    assert(run_drop_case(1, COFFEE_SHOT_EVENT_SAMPLE, 0));
    assert(run_drop_case(2, COFFEE_SHOT_EVENT_TERMINAL, 2));
    assert(overlap_late_loss_case());
    assert(loss_snapshot_interleaving_case());
    assert(native_gicar_reading_loss_case());
    assert(loss_before_close_case());
    assert(input_gap_quality_case());
    assert(recipe_page_job_result_case());
    assert(preinfusion_shot_detail_roundtrip_case());
    assert(sample_page_job_result_case());
    puts("PASS TEMP shot staging, loss-before-close, and live continuity");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-shot-pipeline-",
                                         dir="/tmp") as work:
            work = Path(work)
            source_file = work / "test-shot-pipeline.cpp"
            sqlite_object = work / "sqlite3.o"
            executable = work / "test-shot-pipeline"
            network_headers(work)
            network = work / "network.o"
            subprocess.run([compiler, "-std=c++17", "-pthread", "-fsanitize=address",
                            "-Wall", "-Wextra", "-Werror", "-I", work,
                            "-I", ROOT / "tools/native_transport", "-c",
                            NATIVE / "network_stream.cpp", "-o", network], check=True)
            openssl = shlex.split(subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "openssl"], text=True))
            source_file.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                c_compiler, "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                "-I", str(sqlite_dir), "-c",
                str(NATIVE / "coffee_sqlite3.c"), "-o", str(sqlite_object),
            ], cwd=ROOT, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            command = [
                compiler, "-std=c++11", "-D_POSIX_C_SOURCE=200809L",
                "-D_DARWIN_C_SOURCE=1", "-DCOFFEE_SQLITE_VFS_TESTING=1",
                "-fsanitize=address", "-fno-omit-frame-pointer", "-g",
                "-Wall", "-Wextra", "-Werror", "-I", str(sqlite_dir),
                "-I", str(NATIVE), "-I", str(ROOT / "tools/native_transport"), str(source_file),
                str(NATIVE / "shot_recorder.cpp"),
                str(NATIVE / "shot_store.cpp"),
                str(NATIVE / "brew_pump_decision.cpp"),
                str(NATIVE / "coffee_sqlite_vfs.cpp"), str(sqlite_object),
                str(NATIVE / "resource_history.cpp"),
                *replay_objects(work), "-pthread", str(network), *openssl,
                *rust_link_args(feature="machine-host", discard_unused=True),
                "-o", str(executable),
            ]
            built = subprocess.run(command, cwd=ROOT, text=True,
                                   capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            # Exercise the machine and replacement client from zeroed boot
            # storage, without the state seeded by the isolated fault cases.
            replay = subprocess.run([executable, "--replay"], cwd=ROOT, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(replay.returncode, 0, replay.stdout + replay.stderr)
            cold = subprocess.run([executable, work, work / "cold.sqlite3"],
                                  cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(cold.returncode, 0, cold.stdout + cold.stderr)
            self.assertIn("PASS queued upload, durable publication and readback", replay.stdout)
            self.assertIn("PASS resource history boot rollback, admission, recovery and rotation",
                          replay.stdout)
            self.assertIn("PASS TEMP shot staging, loss-before-close, and live continuity",
                          result.stdout)
            job_pages = []
            for line in result.stdout.splitlines():
                if not line.startswith("JOB_PAGE|"):
                    continue
                _, next_text, eof_text, payload = line.split("|", 3)
                value = json.loads(payload)
                next_offset = int(next_text)
                eof = bool(int(eof_text))
                self.assertEqual(value["next_offset"], next_offset)
                self.assertEqual(value["eof"], eof)
                self.assertLessEqual(len(payload.encode("utf-8")), 4096)
                job_pages.append(value)
            self.assertGreaterEqual(len(job_pages), 2)
            self.assertGreater(len(job_pages[0]["items"]), 0)
            self.assertLess(len(job_pages[0]["items"]), 8)
            all_items = [item for page in job_pages for item in page["items"]]
            expected_ids = {"unspecified"} | {
                "escape-%02d" % index for index in range(8)}
            self.assertEqual({item["id"] for item in all_items}, expected_ids)
            self.assertEqual(len(all_items), len(expected_ids))
            for item in all_items:
                if item["id"] == "unspecified":
                    continue
                self.assertEqual(len(item["name"]), 64)
                self.assertEqual(len(item["coffee_kind"]), 32)
                self.assertEqual(len(item["coffee_beans"]), 128)
                self.assertTrue(set(item["name"]) <= {"\"", "\\"})
                self.assertTrue(set(item["coffee_kind"]) <= {"\"", "\\"})
                self.assertTrue(set(item["coffee_beans"]) <= {"\"", "\\"})
            offset = 0
            for page in job_pages:
                self.assertEqual(page["offset"], offset)
                self.assertEqual(page["next_offset"], offset + len(page["items"]))
                offset = page["next_offset"]
            self.assertTrue(job_pages[-1]["eof"])
            sample_pages = []
            for line in result.stdout.splitlines():
                if not line.startswith("JOB_SAMPLE_PAGE|"):
                    continue
                _, offset_text, next_text, eof_text, payload = line.split("|", 4)
                value = json.loads(payload)
                offset = int(offset_text)
                next_offset = int(next_text)
                eof = bool(int(eof_text))
                self.assertEqual(value["offset"], offset)
                self.assertEqual(value["next_offset"], next_offset)
                self.assertEqual(value["eof"], eof)
                self.assertLessEqual(len(payload.encode("utf-8")), 4096)
                sample_pages.append(value)
            self.assertGreaterEqual(len(sample_pages), 2)
            self.assertGreater(len(sample_pages[0]["items"]), 0)
            self.assertLess(len(sample_pages[0]["items"]), 16)
            all_samples = [item for page in sample_pages for item in page["items"]]
            self.assertEqual([item["sample_index"] for item in all_samples],
                             list(range(20)))
            for item in all_samples:
                self.assertGreater(item["interval_start_us"], 9_000_000_000_000_000_000)
                self.assertGreater(item["interval_end_us"], item["interval_start_us"])
                self.assertEqual(item["display_offset_c"], 10)
                self.assertEqual(item["temperature_observations"], 5)
                self.assertEqual(item["heater_observations"], 32)
            sample_offset = 0
            for page in sample_pages:
                self.assertEqual(page["offset"], sample_offset)
                self.assertEqual(page["next_offset"],
                                 sample_offset + len(page["items"]))
                sample_offset = page["next_offset"]
            self.assertEqual(sample_offset, 20)
            self.assertTrue(sample_pages[-1]["eof"])
