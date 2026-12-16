"""Host witness for the production native brew lifecycle queue producer."""

from pathlib import Path
import ctypes
import json
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from types import SimpleNamespace
from tools.native_source import (
    extract_cpp_struct, extract_function as _extract_function, read_native_source,
)


ROOT = Path(__file__).resolve().parents[1]
DATA_PLANE = ROOT / "firmware/native_transport/data_plane.cpp"


class NativeBrewDataPlaneTests(unittest.TestCase):
    def test_lifecycle_producer_snapshots_recipe_and_fences_cancelled_start(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        source = read_native_source("data_plane.cpp")
        function = _extract_function(
            source, 'extern "C" bool coffee_data_plane_brew_lifecycle(')
        consumer = _extract_function(source, "static void apply_brew_terminal(") + "\n" + \
            _extract_function(source, "void process_brew_lifecycle_input(", last=True)
        publish_timer = _extract_function(
            source, "void telemetry_publish_shot_timer(")
        machine_stop = _extract_function(
            source, "static bool telemetry_machine_stop_observed(")
        egress_timer = _extract_function(
            source, "bool telemetry_observe_gicar_egress(")
        egress_gap = _extract_function(source, "void telemetry_gicar_egress_gap(")
        reset_timer = _extract_function(source, "static void telemetry_reset_native_shot_timer(")
        pending_terminal = _extract_function(
            source, "bool telemetry_finish_pending_brew_terminal(", last=True)
        recover_recording = _extract_function(
            source, "void telemetry_recover_brew_recording(", last=True)
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "coffee_text.h"
#include "shot_recorder.h"
#include "gicar_egress_parser.hpp"
#include "shot_store.h"
#include "data_plane.h"
#include "pump_strength_state.hpp"

void coffee_data_plane_control_owner_wake(void) {}

enum { TELEMETRY_INPUT_BREW_LIFECYCLE = 41 };
static const uint32_t kFreshMs = 5000U;
enum {
    kPendingBrewTerminalEmpty = 0,
    kPendingBrewTerminalQueued = 1,
    kPendingBrewTerminalDeferred = 2,
};
''' + extract_cpp_struct(source, "struct TelemetryBrewLifecycleInput {") + r'''
typedef struct {
    uint8_t kind;
    union { TelemetryBrewLifecycleInput brew_lifecycle; } value;
} TelemetryInput;
typedef struct {
    bool accept;
    uint32_t depth;
    TelemetryInput last;
} FakeQueue;

static int s_lock;
static FakeQueue queue = {true, 0, {}};
static const int pdTRUE = 1;
static void *s_telemetry_queue = &queue;
#define COFFEE_RECIPE_FIXTURE 1
#include "shot_recipes.hpp"
ShotRecipes s_recipes;
static coffee_pump_strength_state_t s_pump_strength;
static char s_runtime_id[COFFEE_SHOT_RUNTIME_BYTES] = "runtime-test";
static char s_firmware_revision[COFFEE_SHOT_FIRMWARE_BYTES] = "firmware-test";
static char s_profile_revision[COFFEE_SHOT_PROFILE_BYTES] = "profile-test";
static TelemetryBrewLifecycleInput s_pending_brew_terminal;
static uint8_t s_pending_brew_terminal_state;
static uint32_t s_telemetry_high_water;
static uint32_t s_shot_admission_dropped;
struct RecorderEventQueue {
    coffee_shot_event_t events[512];
    uint16_t count;
};
static RecorderEventQueue recorder_events = {};
static bool recorder_emit(void *context, coffee_shot_event_t *event,
                          uint32_t *loss_generation) {
    RecorderEventQueue *events = static_cast<RecorderEventQueue *>(context);
    if (events == nullptr || event == nullptr || loss_generation == nullptr ||
        events->count >= 512U) return false;
    *loss_generation = 0;
    events->events[events->count++] = *event;
    return true;
}
static bool recorder_make_start(void *context, uint64_t at_us,
                                coffee_shot_start_t *start) {
    const coffee_shot_recipe_t *recipe =
        static_cast<const coffee_shot_recipe_t *>(context);
    if (recipe == nullptr || start == nullptr || recipe->id[0] == '\0')
        return false;
    coffee_text_copy(start->id, sizeof(start->id), s_recipes.seed_status().request.shot_id);
    coffee_text_copy(start->recipe_id, sizeof(start->recipe_id), recipe->id);
    start->recipe_revision = recipe->revision;
    start->preinfusion_enabled = recipe->preinfusion_enabled;
    coffee_text_copy(start->runtime_id, sizeof(start->runtime_id),
        "runtime-native-timer-test");
    coffee_text_copy(start->firmware_revision,
        sizeof(start->firmware_revision), "firmware-native-timer-test");
    coffee_text_copy(start->profile_revision,
        sizeof(start->profile_revision), "profile-native-timer-test");
    start->start_monotonic_us = at_us;
    start->metric_definition_revision = 1U;
    return true;
}
static void esp_fill_random(void *bytes, size_t length) {
    static uint8_t next = 1;
    uint8_t *output = static_cast<uint8_t *>(bytes);
    for (size_t index = 0; index < length; ++index) output[index] = next++;
}

#define portENTER_CRITICAL(lock) do { (void)(lock); } while (0)
#define portEXIT_CRITICAL(lock) do { (void)(lock); } while (0)

int xQueueSend(void *handle, const TelemetryInput *input, uint32_t wait) {
    assert(handle == &queue && input != nullptr && wait == 0);
    if (!queue.accept) return 0;
    queue.last = *input;
    ++queue.depth;
    return 1;
}
uint32_t uxQueueMessagesWaiting(void *handle) {
    assert(handle == &queue);
    return queue.depth;
}

struct FakeRecorder {
    CoffeeShotRecorder recorder{};
    RecorderEventQueue *events;
    uint8_t stops;
    uint8_t last_stop_status;
    uint8_t last_close_reason;
    uint64_t last_stop_us;
    void configure(RecorderEventQueue *events,
                   const coffee_shot_recipe_t *recipe) {
        recorder.configure(recorder_emit, events, recorder_make_start,
                           const_cast<coffee_shot_recipe_t *>(recipe));
    }
    void native_request(uint64_t at_us, const char *id,
                        const coffee_shot_start_t *start) {
        recorder.native_request(at_us, id, start);
    }
    void native_admission(uint64_t at_us) { recorder.native_admission(at_us); }
    void native_start(uint64_t at_us) { recorder.native_start(at_us); }
    void native_normal_brew_start(uint64_t at_us) {
        recorder.native_normal_brew_start(at_us);
    }
    void profile_transition(const char *id, uint64_t at_us,
                            const coffee_profile_trace_entry_t &entry) {
        recorder.profile_transition(id, at_us, entry);
    }
    void native_cancel(uint64_t at_us) { recorder.native_cancel(at_us); }
    void native_stop(uint64_t at_us, uint8_t status, uint8_t close_reason,
                     const char *stop_reason) {
        ++stops;
        last_stop_status = status;
        last_close_reason = close_reason;
        last_stop_us = at_us;
        recorder.native_stop(at_us, status, close_reason, stop_reason);
    }
    bool active() const { return recorder.active(); }
    void stale_machine(uint64_t at) { recorder.stale_machine(at); }
    void transport_gap(uint64_t at, uint32_t flags) { recorder.transport_gap(at, flags); }
    void native_close_thermal_recovery(uint64_t at, uint8_t reason) {
        recorder.native_close_thermal_recovery(at, reason);
    }
    bool owns_native_lifecycle(const char *id) const { return recorder.owns_native_lifecycle(id); }
    void qualified_cycle(uint64_t at_us, float temperature_c,
                         float display_offset_c, bool machine_running) {
        recorder.qualified_cycle(at_us, temperature_c, display_offset_c,
                                 machine_running);
    }
};
struct TelemetryState {
    FakeRecorder shot_recorder;
    GicarEgressParser gicar_egress;
    uint64_t shot_started_us = 0;
    uint32_t last_shot_ms = 0;
    uint64_t native_shot_start_us = 0;
    char native_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    uint64_t native_shot_stop_us = 0;
    int brew_active = -1;
    int brew_input_active = -1;
    uint64_t shot_recorder_last_us = 0;
    float shot_display_temperature_c = 94.0f;
    float shot_display_offset_c = 10.0f;
    bool powered = true;
    bool native_shot_timer_owned = false;
    bool suppress_egress_brew_edges = false;
    bool gicar_egress_gap_active = false;
    bool steam_mode_known = true;
    bool steam_mode = false;
    coffee_cleaning_state_t cleaning = {};
    coffee_brew_input_t brew_input = {};
};
static void telemetry_reset_cleaning_edges(TelemetryState *state) { state->cleaning = {}; }
bool telemetry_finish_pending_brew_terminal(TelemetryState *state);

''' + function + "\n" + consumer + "\n" + pending_terminal + "\n" + \
    recover_recording + "\n" + publish_timer + "\n" + machine_stop + "\n" + \
    reset_timer + "\n" + egress_gap + "\n" + egress_timer + r'''
int main(void) {
    strcpy(s_recipes.seed_selected().recipe.id, "recipe-at-request");
    s_recipes.seed_selected().recipe.revision = 7;
    s_recipes.seed_selected().recipe.target_temperature_c = 93.0f;
    s_recipes.seed_selected().recipe.target_time_s = 30.0f;
    s_recipes.seed_selected().recipe.target_output_g = 36.0f;
    s_recipes.seed_selected().recipe.profile_kind = COFFEE_RECIPE_STAGES;
    s_recipes.seed_selected().program.version = COFFEE_RECIPE_PROFILE_VERSION;
    s_recipes.seed_selected().program.stages[0].temperature_c = 91.0f;
    s_recipes.seed_selected().yield_g = 36.0f;
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_REQUEST, 100, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(s_recipes.seed_status().recording_pending);
    assert(s_recipes.seed_status().request.requested_us == 100);
    assert(strcmp(s_recipes.seed_requested().recipe.id, "recipe-at-request") == 0);
    assert(s_recipes.seed_requested().recipe.revision == 7);
    assert(s_recipes.seed_status().request.valid &&
           s_recipes.seed_status().request.target_temperature_c == 93.0f &&
           s_recipes.seed_status().request.target_output_g == 36.0f &&
           fabsf(s_recipes.seed_status().request.target_flow_g_s - 1.2f) < 0.001f);
    assert(s_recipes.seed_status().request.profile_kind == COFFEE_RECIPE_STAGES &&
           s_recipes.seed_status().request.profile_entry_temperature_c == 91.0f &&
           s_recipes.seed_requested().yield_g == 36.0f);
    assert(queue.last.kind == TELEMETRY_INPUT_BREW_LIFECYCLE);
    assert(queue.last.value.brew_lifecycle.kind ==
           COFFEE_BREW_LIFECYCLE_REQUEST);
    assert(queue.last.value.brew_lifecycle.at_us == 100);
    assert(queue.last.value.brew_lifecycle.terminal_status == 0);

    strcpy(s_recipes.seed_selected().recipe.id, "recipe-edited-later");
    s_recipes.seed_selected().recipe.revision = 8;
    s_recipes.seed_selected().recipe.target_temperature_c = 104.0f;
    s_recipes.seed_selected().recipe.target_time_s = 10.0f;
    s_recipes.seed_selected().recipe.target_output_g = 20.0f;
    s_recipes.seed_selected().program.stages[0].temperature_c = 104.0f;
    s_recipes.seed_selected().yield_g = 20.0f;
    assert(!coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_REQUEST, 110, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(!coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_START, 99, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(s_recipes.seed_status().recording_pending);
    assert(strcmp(s_recipes.seed_requested().recipe.id, "recipe-at-request") == 0);
    assert(s_recipes.seed_status().request.target_temperature_c == 93.0f);
    assert(s_recipes.seed_requested().program.stages[0].temperature_c == 91.0f &&
           s_recipes.seed_requested().yield_g == 36.0f);
    assert(s_recipes.seed_status().request.target_output_g == 36.0f &&
           fabsf(s_recipes.seed_status().request.target_flow_g_s - 1.2f) < 0.001f);

    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_CANCEL, 120, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(!s_recipes.seed_status().recording_pending);
    assert(s_recipes.seed_status().request.requested_us == 0);
    assert(!coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_START, 130, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(queue.last.value.brew_lifecycle.kind ==
           COFFEE_BREW_LIFECYCLE_CANCEL);

    queue.accept = false;
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_REQUEST, 200, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(s_recipes.seed_status().recording_pending && s_recipes.seed_status().request.requested_us == 200);
    assert(s_shot_admission_dropped == 1);
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_CANCEL, 205, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    queue.accept = true;
    TelemetryState state = {};
    state.powered = true;
    state.shot_recorder.configure(&recorder_events,
        &s_recipes.seed_requested().recipe);
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_REQUEST, 210, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    process_brew_lifecycle_input(&state, queue.last.value.brew_lifecycle);
    queue.accept = false;
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_ADMISSION, 219, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(s_recipes.seed_status().request.admission_us == 219);
    queue.accept = true;
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_ADMISSION, 220, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(s_recipes.seed_status().request.admission_us == 220);
    process_brew_lifecycle_input(&state, queue.last.value.brew_lifecycle);
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_START, 230, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(queue.last.value.brew_lifecycle.kind ==
           COFFEE_BREW_LIFECYCLE_START);
    assert(queue.last.value.brew_lifecycle.at_us == 230);
    assert(s_telemetry_high_water == queue.depth);

    process_brew_lifecycle_input(&state, queue.last.value.brew_lifecycle);
    assert(state.shot_recorder.active());
    assert(state.native_shot_timer_owned && state.shot_started_us == 230 &&
           state.brew_input.timer_state == COFFEE_MACHINE_TIMER_SHOT);
    state.brew_input.original_lcc_known = 1U;
    state.brew_input.original_lcc_rx_us = 240U;
    state.brew_input.original_pump = 0U;
    state.brew_input.original_valve = 0U;
    coffee_shot_live_summary_t shot_live = {};
    shot_live.start_monotonic_us = 230;
    assert(!telemetry_machine_stop_observed(&state, &shot_live));
    coffee_machine_snapshot_t timer_snapshot = {};
    timer_snapshot.sample_age_ms = 0;
    uint8_t gicar_on[COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH];
    uint8_t gicar_off[COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH];
    uint8_t payload[sizeof(gicar_on) - 2] = {};
    assert(coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                                     payload, sizeof(payload), gicar_off));
    payload[0] = 0x08;  // Brew button pressed.
    assert(coffee_builtin_frame_make(COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                                     payload, sizeof(payload), gicar_on));
    assert(telemetry_observe_gicar_egress(&state, gicar_on, 240));
    assert(state.brew_active == 1);
    assert(telemetry_observe_gicar_egress(&state, gicar_off, 250));
    assert(state.brew_active == 0 && state.shot_started_us == 230 && state.last_shot_ms == 0 &&
           state.shot_recorder.stops == 0);
    telemetry_publish_shot_timer(&state, &timer_snapshot, 2000230);
    assert(timer_snapshot.timer_state == COFFEE_MACHINE_TIMER_SHOT &&
           timer_snapshot.timer_seconds == 2);
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_STOP, 25000230, COFFEE_SHOT_COMPLETE,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, "manual_stop"));
    assert(s_pending_brew_terminal_state == kPendingBrewTerminalQueued);
    process_brew_lifecycle_input(&state, queue.last.value.brew_lifecycle);
    assert(state.shot_recorder.stops == 1);
    assert(!strcmp(recorder_events.events[recorder_events.count - 1U].stop_reason,
                   "manual_stop"));
    assert(state.shot_recorder.last_stop_status == COFFEE_SHOT_COMPLETE);
    assert(state.shot_recorder.last_close_reason ==
           COFFEE_SHOT_THERMAL_CLOSE_NONE);
    assert(recorder_events.count >= 2U &&
        recorder_events.events[0].type == COFFEE_SHOT_EVENT_START &&
        recorder_events.events[recorder_events.count - 1U].type ==
            COFFEE_SHOT_EVENT_TERMINAL &&
        recorder_events.events[recorder_events.count - 1U].terminal_status ==
            COFFEE_SHOT_COMPLETE &&
        strcmp(recorder_events.events[0].start.id,
            recorder_events.events[recorder_events.count - 1U].start.id) == 0);
    assert(!state.native_shot_timer_owned &&
           state.native_shot_stop_us == 25000230 &&
           state.last_shot_ms == 25000U && state.shot_started_us == 0);
    assert(telemetry_machine_stop_observed(&state, &shot_live));
    assert(telemetry_observe_gicar_egress(&state, gicar_on, 25000240));
    assert(telemetry_observe_gicar_egress(&state, gicar_off, 25000250));
    telemetry_publish_shot_timer(&state, &timer_snapshot, 25000400);
    assert(timer_snapshot.timer_state == COFFEE_MACHINE_TIMER_LAST_SHOT &&
           timer_snapshot.timer_seconds == 25U &&
           state.shot_recorder.stops == 1);
    assert(s_pending_brew_terminal_state == kPendingBrewTerminalEmpty);

    // The sensor queue is full from REQUEST through START. Execution and
    // selection still advance, and history can catch up from the pinned recipe.
    queue.depth = 8;
    queue.accept = false;
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_REQUEST,
        26000000, 0, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_ADMISSION,
        26100000, 0, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_START,
        26200000, 0, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(s_recipes.seed_status().request.execution_start_us == 26200000);
    telemetry_recover_brew_recording(&state);
    assert(state.native_shot_start_us == 26200000 && state.shot_recorder.active());
    // No next forwarded frame before the control tick. Elapsed time still
    // comes from the execution edge recovered from the pinned request.
    telemetry_gicar_egress_gap(&state, 26200000 + 6176463);
    telemetry_publish_shot_timer(&state, &timer_snapshot, 26200000 + 6376463);
    assert(timer_snapshot.timer_state == COFFEE_MACHINE_TIMER_SHOT &&
           timer_snapshot.timer_seconds == 6 && state.brew_input.timer_known &&
           state.shot_recorder.active() && state.native_shot_timer_owned);
    assert(telemetry_observe_gicar_egress(&state, gicar_off, 32700000));
    assert(!state.gicar_egress_gap_active && state.shot_recorder.active());
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_STOP,
        33000000, COFFEE_SHOT_INTERRUPTED, COFFEE_SHOT_THERMAL_CLOSE_STEAM, NULL));
    assert(s_pending_brew_terminal_state == kPendingBrewTerminalDeferred);
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_REQUEST,
        34000000, 0, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    assert(telemetry_finish_pending_brew_terminal(&state));
    assert(state.shot_recorder.last_stop_us == 33000000 && state.shot_recorder.stops == 2);
    assert(state.shot_recorder.last_close_reason == COFFEE_SHOT_THERMAL_CLOSE_STEAM);
    assert(s_recipes.seed_status().request.valid && s_recipes.seed_status().request.requested_us == 34000000);
    assert(!telemetry_finish_pending_brew_terminal(&state));
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_CANCEL,
        34100000, 0, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    puts("PASS production DataPlane brew lifecycle producer");
    fflush(stdout);

    queue.accept = true;
    queue.depth = 0;
    s_telemetry_high_water = 0;
    s_recipes.seed_status().recording_pending = false;
    s_pending_brew_terminal_state = kPendingBrewTerminalEmpty;
    memset(&s_pending_brew_terminal, 0, sizeof(s_pending_brew_terminal));
    memset(&s_recipes.seed_selected().recipe, 0, sizeof(s_recipes.seed_selected().recipe));
    coffee_text_copy(s_recipes.seed_selected().recipe.id, sizeof(s_recipes.seed_selected().recipe.id),
        "stop-native-recipe");
    s_recipes.seed_selected().recipe.revision = 9U;
    s_recipes.seed_selected().recipe.target_temperature_c = 94.0f;
    s_recipes.seed_selected().recipe.target_time_s = 25.0f;
    s_recipes.seed_selected().recipe.target_output_g = 40.0f;
    s_recipes.seed_selected().recipe.pump_strength_percent = 70U;

    TelemetryState p3c_state = {};
    p3c_state.powered = true;
    RecorderEventQueue p3c_events = {};
    p3c_state.shot_recorder.configure(&p3c_events,
        &s_recipes.seed_requested().recipe);
    const uint8_t scale_address[6] = {0x65, 0x54, 0x43, 0x32, 0x21, 0x10};
    coffee_shot_scale_event_t scale_event = {};
    scale_event.kind = COFFEE_SHOT_SCALE_QUALITY;
    scale_event.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    scale_event.address_type = 1U;
    memcpy(scale_event.address, scale_address, sizeof(scale_address));
    scale_event.count = 1U;
    scale_event.received_us = 300000U;
    p3c_state.shot_recorder.recorder.scale_event(scale_event);
    scale_event.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    scale_event.received_us = 310000U;
    p3c_state.shot_recorder.recorder.scale_event(scale_event);
    uint32_t scale_sequence = 0;
    auto sample_scale = [&](uint64_t at_us, int32_t weight_cg) {
        scale_event.kind = COFFEE_SHOT_SCALE_SAMPLE;
        scale_event.reason = COFFEE_SHOT_SCALE_REASON_NONE;
        scale_event.generation = 1U;
        scale_event.scale_sequence = ++scale_sequence;
        scale_event.received_us = at_us;
        scale_event.weight_cg = weight_cg;
        scale_event.filtered_weight_cg = weight_cg;
        scale_event.reported_flow_cg_s = 150;
        p3c_state.shot_recorder.recorder.scale_event(scale_event);
        p3c_state.shot_recorder.recorder.advance_scale_watermark(at_us);
        p3c_state.shot_recorder.recorder.advance_scale_watermark(at_us);
    };
    for (uint64_t at = 400000U; at < 2000000U; at += 100000U)
        sample_scale(at, 0);
    const uint64_t request_us = 1000000ULL;
    const uint64_t admission_us = 1100000ULL;
    const uint64_t start_us = 2000000ULL;
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_REQUEST, request_us, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    process_brew_lifecycle_input(&p3c_state,
        queue.last.value.brew_lifecycle);
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_ADMISSION, admission_us, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    process_brew_lifecycle_input(&p3c_state,
        queue.last.value.brew_lifecycle);
    // A scale callback can be consumed before the delayed native START event
    // whose timestamp identifies an already observed pump edge.
    sample_scale(start_us + 100000U, 0);
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_START, start_us, 0,
        COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    process_brew_lifecycle_input(&p3c_state,
        queue.last.value.brew_lifecycle);
    assert(p3c_state.shot_recorder.active() &&
           p3c_state.native_shot_timer_owned &&
           p3c_state.shot_started_us == start_us);

    const uint64_t read_us = 26000000ULL;
    for (uint64_t at = start_us + 200000U; at <= read_us; at += 100000U)
        sample_scale(at, static_cast<int32_t>(
            (at - start_us) * 4000ULL / (read_us - start_us)));
    coffee_machine_snapshot_t p3c_timer_snapshot = {};
    p3c_timer_snapshot.sample_age_ms = 0;
    telemetry_publish_shot_timer(&p3c_state, &p3c_timer_snapshot, read_us);
    coffee_brew_input_t stop_input = p3c_state.brew_input;
    stop_input.now_us = read_us;
    stop_input.gicar_known = 1U;
    stop_input.lcc_known = 1U;
    stop_input.timer_known = 1U;
    stop_input.timer_state = p3c_timer_snapshot.timer_state;
    stop_input.last_gicar_rx_us = read_us;
    stop_input.last_lcc_rx_us = read_us;
    stop_input.brew_button_rx_us = read_us;
    stop_input.brew_button = 0U;
    coffee_shot_live_summary_t live = {};
    p3c_state.shot_recorder.recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_MACHINE &&
           live.start_monotonic_us == start_us && live.shot_id[0] != '\0');
    assert(live.scale_eligible && live.has_last_weight_delta &&
           live.last_weight_delta_cg == 4000 && live.has_cup_onset);
    coffee_shot_stop_scale_sample_t stop_scale = {};
    p3c_state.shot_recorder.recorder.stop_input_scale_sample(&stop_scale);
    assert(stop_scale.valid && stop_scale.sequence == scale_sequence);
    coffee_stop_input_cache_t stop_cache = {};
    coffee_stop_input_cache_begin(&stop_cache, 1U, request_us, 0U);
    coffee_stop_input_snapshot_t prepared = {};
    assert(coffee_stop_input_build_snapshot(&prepared, 1U,
        stop_cache.lifecycle_epoch, request_us, &stop_input, &live, true,
        40.0f, stop_scale.valid, stop_scale.received_us,
        stop_scale.generation, stop_scale.sequence, 1U, scale_address));
    prepared.shot_reported_flow_cg_s = stop_scale.reported_flow_cg_s;
    prepared.scale_published_us = read_us;
    assert(coffee_stop_input_cache_commit(&stop_cache, 1U,
        stop_cache.lifecycle_epoch, &prepared));
    coffee_stop_input_snapshot_t published = {};
    assert(coffee_stop_input_cache_copy(&stop_cache, 1U, &published));
    published.read_us = read_us;
    char address_hex[13] = {};
    snprintf(address_hex, sizeof(address_hex), "%02x%02x%02x%02x%02x%02x",
        published.scale_address[0], published.scale_address[1],
        published.scale_address[2], published.scale_address[3],
        published.scale_address[4], published.scale_address[5]);
    printf("P3C_START {\"run_generation\":%u,\"lifecycle_epoch\":%u,"
           "\"publication_generation\":%u,\"telemetry_gap_generation\":%u,"
           "\"admission_us\":%llu,\"read_us\":%llu,\"ready\":%s,"
           "\"gicar_known\":%s,\"lcc_known\":%s,\"timer_known\":%s,"
           "\"timer_state\":%u,\"brew_button\":false,"
           "\"brew_button_rx_us\":%llu,\"brew_rise_rx_us\":0,"
           "\"last_gicar_rx_us\":%llu,\"last_lcc_rx_us\":%llu,"
           "\"shot_phase\":%u,\"shot_id\":\"%s\","
           "\"shot_start_us\":%llu,\"shot_scale_quality_flags\":0,"
           "\"shot_scale_eligible\":true,\"shot_has_delta\":true,"
           "\"shot_delta_cg\":4000,\"shot_reported_flow_cg_s\":150,"
           "\"shot_recipe_identity_hash\":%llu,"
           "\"shot_recipe_revision\":%u,\"target_valid\":true,"
           "\"target_output_g\":40,\"scale_sample_valid\":true,"
           "\"scale_address_type\":%u,\"scale_address\":\"%s\","
           "\"scale_generation\":%u,\"scale_sequence\":%u,"
           "\"scale_received_us\":%llu,\"scale_published_us\":%llu}\n",
        published.run_generation, published.lifecycle_epoch,
        published.publication_generation,
        published.telemetry_gap_generation,
        (unsigned long long)published.admission_us,
        (unsigned long long)published.read_us,
        published.ready ? "true" : "false",
        published.brew_input.gicar_known ? "true" : "false",
        published.brew_input.lcc_known ? "true" : "false",
        published.brew_input.timer_known ? "true" : "false",
        published.brew_input.timer_state,
        (unsigned long long)published.brew_input.brew_button_rx_us,
        (unsigned long long)published.brew_input.last_gicar_rx_us,
        (unsigned long long)published.brew_input.last_lcc_rx_us,
        published.shot_live.phase, published.shot_live.shot_id,
        (unsigned long long)published.shot_live.start_monotonic_us,
        (unsigned long long)published.shot_live.recipe_identity_hash,
        published.shot_live.recipe_revision,
        published.scale_address_type, address_hex,
        published.scale_generation, published.scale_sequence,
        (unsigned long long)published.scale_received_us,
        (unsigned long long)published.scale_published_us);
    fflush(stdout);
    char command[32] = {};
    if (fgets(command, sizeof(command), stdin) == nullptr ||
        strcmp(command, "WEIGHT_STOP\n") != 0) return 8;
    const uint64_t stop_us = 26000000ULL;
    assert(coffee_data_plane_brew_lifecycle(
        COFFEE_BREW_LIFECYCLE_WEIGHT_STOP, stop_us,
        COFFEE_SHOT_COMPLETE, COFFEE_SHOT_THERMAL_CLOSE_NONE, "weight_stop"));
    process_brew_lifecycle_input(&p3c_state,
        queue.last.value.brew_lifecycle);
    coffee_machine_snapshot_t stopped_timer = {};
    stopped_timer.sample_age_ms = 0;
    telemetry_publish_shot_timer(&p3c_state, &stopped_timer, stop_us + 100000U);
    const coffee_shot_event_t &terminal_event =
        p3c_events.events[p3c_events.count - 1U];
    assert(terminal_event.type == COFFEE_SHOT_EVENT_TERMINAL &&
           strcmp(terminal_event.stop_reason, "weight_stop") == 0 &&
           terminal_event.terminal_status == COFFEE_SHOT_COMPLETE &&
           strcmp(terminal_event.start.id, live.shot_id) == 0);
    printf("P3C_STOP {\"timer_state\":%u,\"timer_seconds\":%u,"
           "\"terminal_type\":%u,\"terminal_status\":%u,"
           "\"terminal_id\":\"%s\",\"event_count\":%u,"
           "\"stop_us\":%llu}\n",
        stopped_timer.timer_state, stopped_timer.timer_seconds,
        terminal_event.type, terminal_event.terminal_status,
        terminal_event.start.id, p3c_events.count,
        (unsigned long long)stop_us);
    fflush(stdout);
    puts("PASS native timer and Output Stop handoff");
    // A connected stream without pre-shot weight history still records scale
    // data. Missing baseline means no weight delta, not no scale stream.
    s_recipes.seed_status().recording_pending = false;
    TelemetryState no_history_state = {};
    RecorderEventQueue no_history_events = {};
    no_history_state.shot_recorder.configure(&no_history_events,
        &s_recipes.seed_requested().recipe);
    const uint8_t phases[] = {COFFEE_BREW_LIFECYCLE_REQUEST,
                              COFFEE_BREW_LIFECYCLE_ADMISSION};
    for (uint8_t kind : phases) {
        assert(coffee_data_plane_brew_lifecycle(kind, 30000000U + kind, 0,
            COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
        process_brew_lifecycle_input(&no_history_state,
            queue.last.value.brew_lifecycle);
    }
    coffee_shot_scale_event_t connected = {};
    connected.kind = COFFEE_SHOT_SCALE_QUALITY;
    connected.reason = COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION;
    connected.address_type = connected.count = 1;
    memcpy(connected.address, scale_address, sizeof(scale_address));
    connected.received_us = 30100000U;
    no_history_state.shot_recorder.recorder.scale_event(connected);
    connected.reason = COFFEE_SHOT_SCALE_REASON_STREAM_READY;
    connected.received_us = 30200000U;
    no_history_state.shot_recorder.recorder.scale_event(connected);
    no_history_state.shot_recorder.recorder.advance_scale_watermark(31000000U);
    assert(coffee_data_plane_brew_lifecycle(COFFEE_BREW_LIFECYCLE_START,
        32000000U, 0, COFFEE_SHOT_THERMAL_CLOSE_NONE, NULL));
    process_brew_lifecycle_input(&no_history_state,
        queue.last.value.brew_lifecycle);
    connected.kind = COFFEE_SHOT_SCALE_SAMPLE;
    connected.generation = connected.scale_sequence = 1;
    connected.received_us = 32100000U;
    connected.filtered_weight_cg = connected.weight_cg = 50000;
    no_history_state.shot_recorder.recorder.scale_event(connected);
    no_history_state.shot_recorder.recorder.advance_scale_watermark(32200000U);
    coffee_shot_live_summary_t no_history_live = {};
    no_history_state.shot_recorder.recorder.live_summary(&no_history_live);
    assert(no_history_live.scale_eligible && !no_history_live.has_last_weight_delta);
    bool recorded_sample = false;
    for (uint16_t i = 0; i < no_history_events.count; ++i)
        recorded_sample |= no_history_events.events[i].type == COFFEE_SHOT_EVENT_SCALE;
    assert(recorded_sample);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-brew-data-plane-",
                                         dir="/tmp") as work:
            work = Path(work)
            harness_path = work / "lifecycle.cpp"
            executable = work / "lifecycle"
            from tools import test_shot_output as output_fixture
            output_fixture.setUpModule()
            self.addCleanup(output_fixture.tearDownModule)
            harness_path.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-I", str(ROOT / "firmware/native_transport"),
                str(harness_path),
                str(ROOT / "firmware/native_transport/shot_recorder.cpp"),
                *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            process = subprocess.Popen([str(executable)], cwd=ROOT,
                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, text=True, bufsize=1)
            for pipe in (process.stdin, process.stdout, process.stderr):
                self.addCleanup(pipe.close)

            def read_child_line():
                line = process.stdout.readline()
                if not line:
                    error = process.stderr.read()
                    raise AssertionError("native lifecycle harness exited: " +
                                         error)
                return line.rstrip("\n")

            start_line = None
            prior_output = []
            while start_line is None:
                line = read_child_line()
                if line.startswith("P3C_START "):
                    start_line = line[len("P3C_START "):]
                else:
                    prior_output.append(line)
            projection = json.loads(start_line)
            self.assertEqual(projection["timer_state"], 3)
            self.assertTrue(projection["ready"])
            self.assertEqual(projection["shot_phase"], 1)
            projection["scale_address"] = bytes.fromhex(
                projection["scale_address"])

            from firmware.shot_output import OutputStopPolicy
            from tools.test_shot_output import _scale_status, _stop_input_projection

            scale = _scale_status(projection["read_us"], sequence=7,
                                  generation=1)
            scale["sample_sequence"] = projection["scale_sequence"]
            scale["sample_received_us"] = projection["scale_received_us"]
            scale["sample_age_ms"] = 0

            class IntegrationService:
                def __init__(self):
                    self.projection = dict(projection)
                    self.native_stop_requests = []
                    self.stop_result = None
                    self.transport = output_fixture.NativeStopDriver(self)
                    self.transport.runtime_id = "runtime-test"
                    self.transport.stop_input_snapshot = lambda: self.projection
                    self.transport.scale_provider = lambda: scale
                    self.transport.stop_learning_status = lambda: {
                            "loaded": True, "pending": False,
                            "available": False, "revision": 1,
                            "correction_cg": 0, "profile_key": None,
                            "last_trained_shot_id": None, "error": None}
                    self.native_status = self.transport.brew_status
                    self.transport.brew_status = self.consume_native_stop

                def _publish_output_stop(self):
                    pass

                def consume_native_stop(self):
                    result = self.native_status()
                    if result["output_stop_state"] == 2 and self.stop_result is None:
                        process.stdin.write("WEIGHT_STOP\n")
                        process.stdin.flush()
                        line = read_child_line()
                        if not line.startswith("P3C_STOP "):
                            raise AssertionError("missing native stop result: " + line)
                        self.stop_result = json.loads(line[len("P3C_STOP "):])
                    return result

            service = IntegrationService()
            idle = _stop_input_projection(
                now_us=projection["read_us"], phase=0, shot_id="",
                start_us=0, timer_state="ready", target_g=40.0,
                gap_generation=projection["telemetry_gap_generation"],
                native_received_us=projection["scale_received_us"],
                native_sequence=projection["scale_sequence"])
            idle.update({key: projection[key] for key in (
                "run_generation", "lifecycle_epoch", "publication_generation",
                "telemetry_gap_generation", "admission_us", "read_us",
                "scale_address", "scale_address_type", "scale_generation",
                "scale_sequence", "scale_received_us", "scale_published_us")})
            service.projection = idle
            policy = OutputStopPolicy(service.transport, lambda: scale,
                publish_snapshot=service._publish_output_stop)
            policy._evaluate()
            self.assertFalse(policy.wait_for_idle)
            service.projection = projection
            policy._evaluate()
            self.assertEqual(service.native_stop_requests, [(
                projection["shot_id"], projection["run_generation"],
                projection["lifecycle_epoch"])] )
            self.assertEqual(policy.snapshot()["last_stop"]["state"],
                             "requested")
            self.assertIsNotNone(service.stop_result)
            self.assertEqual(service.stop_result["timer_state"], 4)
            self.assertEqual(service.stop_result["terminal_status"], 2)
            self.assertEqual(service.stop_result["terminal_type"], 4)
            self.assertEqual(service.stop_result["terminal_id"],
                             projection["shot_id"])
            self.assertGreaterEqual(service.stop_result["event_count"], 2)
            self.assertEqual(service.stop_result["stop_us"], 26000000)
            self.assertEqual(process.wait(timeout=10), 0,
                             "\n".join(prior_output) + process.stderr.read())

    def test_telemetry_owner_builds_one_second_thermal_sample(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        source = read_native_source("data_plane.cpp")
        milli = _extract_function(source, "int32_t thermal_milli(")
        sampler = _extract_function(
            source, "void sample_shot_thermal_context(")
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "brew_observations.hpp"
#include "shot_store.h"
#include "pump_strength_state.hpp"

enum { COFFEE_BREW_OWNER_ID = 0x42525701U,
       COFFEE_BREW_OUTPUT_OWNER_ID = 0x42525703U };
typedef struct {
    uint8_t engaged;
    uint8_t control_mode;
    uint8_t brew_override_enabled;
    uint8_t armed;
    uint8_t brew_path_owner_active;
    uint8_t brew_path_pump_on;
    uint8_t brew_path_valve_on;
    uint8_t reserved_path;
    float total_demand;
} coffee_brew_status_t;
static int s_lock;
#define COFFEE_RECIPE_FIXTURE 1
#include "shot_recipes.hpp"
ShotRecipes s_recipes;
static coffee_pump_strength_state_t s_pump_strength;
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
static coffee_brew_status_t s_runtime_status;
#define portENTER_CRITICAL(lock) do { (void)(lock); } while (0)
#define portEXIT_CRITICAL(lock) do { (void)(lock); } while (0)
void coffee_brew_runtime_status(coffee_brew_status_t *status) {
    *status = s_runtime_status;
}
struct FakeRecorder {
    bool is_active;
    bool trace_active;
    bool cup_valid;
    uint64_t cup_at_us;
    coffee_shot_live_summary_t live;
    coffee_shot_thermal_sample_t last;
    uint32_t count;
    bool active() const { return is_active; }
    bool thermal_recording_active() const { return trace_active; }
    bool thermal_cup_onset(uint64_t *at_us) const {
        if (!trace_active || !cup_valid) return false;
        *at_us = cup_at_us;
        return true;
    }
    void live_summary(coffee_shot_live_summary_t *summary) const {
        *summary = live;
    }
    void thermal_observation(
        const coffee_shot_thermal_observation_t &observation) {
        last = observation.sample;
        ++count;
    }
};
struct TelemetryState {
    FakeRecorder shot_recorder;
    coffee_brew_status_t thermal_brew_status;
    coffee_shot_live_summary_t thermal_live_summary;
    coffee_drive_inlet_t thermal_flow;
    uint64_t thermal_last_sample_us;
    float sensor_c;
    struct {
        uint64_t sensor_rx_us, heater_actual_rx_us;
        uint64_t reported_output_flow_rx_us, pump_model_flow_rx_us;
        uint16_t heater_actual_permille;
        int32_t reported_output_flow_cg_s, pump_model_flow_milli_g_s;
        uint8_t heater_actual_valid, reported_output_flow_valid;
        uint8_t pump_model_flow_valid;
    } brew_input;
    CoffeeMeter meter;
};
static constexpr uint32_t kFreshMs = 5000;
static void publish_scale_flow(uint64_t received_us, int32_t flow_cg_s) {
    const BrewObservationStopRun run =
        s_brew_observations.stop_input_run_locked();
    coffee_stop_input_snapshot_t snapshot = {};
    snapshot.run_generation = run.run_generation;
    snapshot.lifecycle_epoch = run.lifecycle_epoch;
    snapshot.admission_us = run.admission_us;
    snapshot.scale_sample_valid = 1U;
    snapshot.scale_received_us = received_us;
    snapshot.shot_reported_flow_cg_s = flow_cg_s;
    BrewObservationPublicationChanges changes = {};
    s_brew_observations.publish_stop_input_locked(&snapshot,
        run.run_generation, run.lifecycle_epoch, received_us, &changes);
}
''' + milli + "\n" + sampler + r'''
int main() {
    TelemetryState state = {};
    const uint64_t now = 10000000ULL;
    state.sensor_c = 104.0f;
    state.meter.step(COFFEE_METER_HEATER, now - 4000000ULL, true);
    state.meter.step(COFFEE_METER_HEATER, now - 900000ULL, true);
    state.meter.step(COFFEE_METER_HEATER, now - 100000ULL, false);
    state.brew_input.sensor_rx_us = now - 1000;
    state.shot_recorder.is_active = true;
    state.shot_recorder.trace_active = true;
    state.shot_recorder.cup_valid = true;
    state.shot_recorder.cup_at_us = now - 50000;
    state.shot_recorder.live.preinfusion.has_bloom_start_us = 1;
    state.shot_recorder.live.preinfusion.bloom_start_us = now - 100;
    s_pump_strength.flow.state = COFFEE_PUMP_FLOW_TRACKING;
    s_pump_strength.flow.predicted_flow_g_s = 1.45f;
    s_pump_strength.flow.last_sample_us = now - 1000;
    s_runtime_status.engaged = 1;
    s_runtime_status.control_mode = 1;
    s_runtime_status.brew_override_enabled = 1;
    s_runtime_status.armed = 1;
    s_runtime_status.brew_path_owner_active = 1;
    s_runtime_status.brew_path_pump_on = 0;
    s_runtime_status.brew_path_valve_on = 1;
    s_runtime_status.total_demand = 0.5f;
    s_brew_observations.begin_stop_input_run_locked(1U, now - 1000U, 0U);
    publish_scale_flow(now - 1000U, 180);
    state.meter.step(COFFEE_METER_SETTLE, now);
    sample_shot_thermal_context(&state, now, 10.0f);
    const coffee_shot_thermal_sample_t &bloom = state.shot_recorder.last;
    assert(state.shot_recorder.count == 1);
    assert(bloom.sensor_temperature_valid &&
        bloom.sensor_temperature_milli_c == 104000);
    assert(bloom.display_offset_valid && bloom.display_offset_milli_c == 10000);
    assert(bloom.heater_request_valid && bloom.heater_request_permille == 500);
    assert(bloom.heater_actual_valid && bloom.heater_actual_permille == 500);
    assert(bloom.heater_owner_id == COFFEE_BREW_OWNER_ID);
    assert(bloom.path_owner_id == COFFEE_BREW_OUTPUT_OWNER_ID);
    assert(!bloom.pump_on && bloom.valve_on);
    assert(bloom.reported_output_flow_valid &&
        bloom.reported_output_flow_cg_s == 180 &&
        bloom.reported_output_flow_source ==
            COFFEE_SHOT_FLOW_SOURCE_SCALE_REPORTED);
    assert(!bloom.pump_inlet_estimate_valid);
    assert(bloom.water_load_valid &&
        bloom.water_load_source == COFFEE_SHOT_WATER_LOAD_NONE &&
        bloom.water_load_milli_g_s == 0);

    state.meter.step(COFFEE_METER_SETTLE, now + 500000ULL);
    sample_shot_thermal_context(&state, now + 500000ULL, 10.0f);
    assert(state.shot_recorder.count == 1);  // Existing 1 Hz recorder cadence.
    state.shot_recorder.is_active = false;
    state.shot_recorder.trace_active = true;
    state.shot_recorder.cup_valid = true;
    state.shot_recorder.cup_at_us = now + 500000ULL;
    s_recipes.seed_status().recording_pending = true;
    s_runtime_status.brew_path_owner_active = 1;
    s_runtime_status.brew_path_pump_on = 1;
    s_runtime_status.brew_path_valve_on = 1;
    publish_scale_flow(now + 999000ULL, 180);
    s_pump_strength.flow.last_sample_us = now + 999000ULL;
    state.meter.step(COFFEE_METER_SETTLE, now + 1000000ULL);
    sample_shot_thermal_context(&state, now + 1000000ULL, 10.0f);
    assert(state.shot_recorder.count == 2);
    assert(state.shot_recorder.last.pump_inlet_estimate_valid &&
        state.shot_recorder.last.pump_inlet_estimate_milli_g_s == 1450 &&
        state.shot_recorder.last.pump_inlet_estimate_source ==
            COFFEE_SHOT_FLOW_SOURCE_PUMP_MODEL);
    assert(state.shot_recorder.last.water_load_source ==
        COFFEE_SHOT_WATER_LOAD_REPORTED_OUTPUT &&
        state.shot_recorder.last.water_load_valid &&
        state.shot_recorder.last.water_load_milli_g_s == 1800);
    assert(state.shot_recorder.last.pump_on &&
        state.shot_recorder.last.valve_on);
    s_recipes.seed_status().recording_pending = false;
    state.shot_recorder.trace_active = false;
    s_runtime_status.brew_path_owner_active = 0;
    s_runtime_status.brew_path_pump_on = 0;
    s_runtime_status.brew_path_valve_on = 0;
    state.meter.step(COFFEE_METER_SETTLE, now + 2000000ULL);
    sample_shot_thermal_context(&state, now + 2000000ULL, 10.0f);
    assert(state.shot_recorder.count == 3);
    assert(state.shot_recorder.last.path_owner_id == 0 &&
        !state.shot_recorder.last.pump_on &&
        !state.shot_recorder.last.valve_on &&
        state.shot_recorder.last.water_load_valid &&
        state.shot_recorder.last.water_load_milli_g_s == 0 &&
        state.shot_recorder.last.water_load_source ==
            COFFEE_SHOT_WATER_LOAD_NONE);
    state.meter.step(COFFEE_METER_SETTLE, now + 6000000ULL);
    sample_shot_thermal_context(&state, now + 6000000ULL, 10.0f);
    assert(state.shot_recorder.count == 4);
    assert(!state.shot_recorder.last.sensor_temperature_valid &&
        !state.shot_recorder.last.reported_output_flow_valid &&
        !state.shot_recorder.last.pump_inlet_estimate_valid &&
        !state.shot_recorder.last.heater_actual_valid);
    puts("PASS production DataPlane thermal sample producer");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-brew-thermal-plane-",
                                         dir="/tmp") as work:
            work = Path(work)
            harness_path = work / "thermal.cpp"
            executable = work / "thermal"
            harness_path.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(harness_path), *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT,
                                    text=True, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS production DataPlane thermal sample producer",
                          result.stdout)


if __name__ == "__main__":
    unittest.main()
