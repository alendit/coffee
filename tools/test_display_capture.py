"""Behavior witnesses for the native one-frame screenshot path and PNG client."""
import base64
import asyncio
import ast
import binascii
import shutil
import struct
import subprocess
import sys
import tempfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import threading
from urllib.parse import parse_qs, urlsplit
import unittest
from unittest import mock
import zlib
from types import SimpleNamespace

from firmware.native_transport import (DISPLAY_CAPTURE_BYTES,
                                       NativeTransport,
                                       NativeTransportError)
from firmware.resource_history import ResourceHistorySampler
from firmware.coffee_control import ControlService
from firmware.brew_temperature import BrewTemperatureService
from tools.native_protocol import NATIVE_PROTOCOL
from tools.rust_host import rust_link_args
from firmware.brew_temperature_ui import BrewTemperatureUI
from firmware.task_view import TaskView
from firmware.workspace import Workspace
from firmware.workspace_framework import PublishedArea, WorkspaceFramework
from tools.display_screenshot import (BYTE_COUNT, CAPTURE_PATH, HEIGHT, WIDTH,
                                      ScreenshotError, _metadata,
                                      export_screenshot)
from tools.workspace_connection import WorkspaceConnection, WorkspaceConnectionError
from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "firmware/native_transport"
CAPTURE_ID = "0123456789abcdef0123456789abcdef"
RUNTIME_ID = "runtime-display-test"


class DisplayDriver:
    def __init__(self):
        self.calls = []
        self.status = {"capture_id": CAPTURE_ID, "state": "pending",
                       "width": WIDTH, "height": HEIGHT,
                       "pixel_format": "rgb888",
                       "stride_bytes": WIDTH * 3, "byte_count": BYTE_COUNT,
                       "rotation": 1, "display_geometry_generation": 3,
                       "presented_generation": 4, "presented_at_us": 100,
                       "captured_at_us": 101, "display_awake": False,
                       "error": None}

    def display_capture_request(self, capture_id, expected_runtime):
        self.calls.append(("request", capture_id, expected_runtime))
        return dict(self.status)

    def display_capture_status(self, capture_id, expected_runtime):
        self.calls.append(("status", capture_id, expected_runtime))
        return dict(self.status)

    def display_capture_read(self, capture_id, expected_runtime, offset, length):
        self.calls.append(("read", capture_id, expected_runtime, offset, length))
        return dict(self.status, state="ready", offset=offset, length=length,
                    bytes=b"x" * length)

    def display_capture_release(self, capture_id, expected_runtime):
        self.calls.append(("release", capture_id, expected_runtime))
        return {"capture_id": capture_id, "released": True}

    def display_ui_wake(self, expected_runtime, seconds):
        self.calls.append(("wake", expected_runtime, seconds))
        return True


class DisplayCaptureTests(unittest.TestCase):
    def test_statistics_opcode_passes_the_native_display_admission_rule(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        witness = r'''
#include "display_model.h"
#include <cassert>
int main() {
    coffee_display_ui_command_t commands[COFFEE_DISPLAY_UI_MAX_COMMANDS] = {};
    auto &c = commands[1];
    commands[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    c.opcode = COFFEE_DISPLAY_UI_STATISTICS;
    assert(coffee_display_validate(commands, 2, 320, 240, false));
    c.opcode = COFFEE_DISPLAY_UI_PLAN;
    assert(coffee_display_validate(commands, 2, 240, 320, false));
    c.opcode = 255;
    assert(!coffee_display_validate(commands, 2, 320, 240, false));
    // Exercise the real parser's full layout capacity. Each nested branch
    // must jump past its own end. A partial layout cannot be published.
    const size_t count = COFFEE_DISPLAY_UI_MAX_COMMANDS;
    for (size_t i = 1; i < count/2; ++i) {
        commands[i].opcode = COFFEE_DISPLAY_UI_WHEN;
        commands[i].binding = COFFEE_DISPLAY_FIELD_ready;
        commands[count - i].opcode = COFFEE_DISPLAY_UI_END_WHEN;
    }
    commands[count/2].opcode = COFFEE_DISPLAY_UI_PLAN;
    assert(coffee_display_link(commands, count - 1) < 0);
    assert(coffee_display_link(commands, count) == 0);
    assert(coffee_display_validate(commands, count, 320, 240, false));
    for (size_t i = 1; i < count/2; ++i) assert(size_t(commands[i].args[0]) == count - i);
    commands[1].args[0] = 0;
    assert(!coffee_display_validate(commands, count, 320, 240, false));
    commands[1].opcode = COFFEE_DISPLAY_UI_END_WHEN;
    assert(coffee_display_link(commands, count) < 0);
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-admission-",
                                         dir="/tmp") as directory:
            path = Path(directory) / "display_admission.cpp"
            binary = Path(directory) / "display_admission"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE), "-I", str(ROOT / "tools/native_transport"),
                 str(path), *rust_link_args(), "-o", str(binary)],
                cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], cwd=ROOT,
                capture_output=True, timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def _capture_replay(self, scenario):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = ROOT / "tools/native_transport/test_display_capture_geometry.cpp"
        with tempfile.TemporaryDirectory(prefix="coffee-display-capture-") as temp:
            binary = Path(temp) / "capture"
            subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(CORE), str(source),
                            *rust_link_args(feature="screen-host", discard_unused=True),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary), scenario], timeout=5, check=True)

    def test_native_capture_contract_tracks_rotation_specific_frame_metadata(self):
        self._capture_replay("geometry")

    def test_native_capture_core_lifecycle_rgb_copy_and_bounded_ranges(self):
        self._capture_replay("lifecycle")

    def test_actual_display_loop_captures_asleep_and_unchanged_frames(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        service_start = source.index('extern "C" bool coffee_display_capture_runtime(')
        service_end = source.index("\nvoid touch_event_store(", service_start)
        service_code = source[service_start:service_end]
        task_start = source.index('extern "C" void coffee_panel_sound_locked(')
        task_end = source.index("\n}  // namespace", task_start)
        task_code = source[task_start:task_end]
        geometry_helper_code = extract_function(
            source, 'extern "C" bool coffee_data_plane_display_rotation_request(')
        wake_api_start = source.index(
            'extern "C" bool coffee_data_plane_display_ui_wake(')
        wake_api_end = source.index(
            '\nextern "C" bool coffee_data_plane_display_rotation_initialize(',
            wake_api_start)
        wake_api_code = source[wake_api_start:wake_api_end]
        wake_api_code += "\n".join(extract_function(source, call) for call in (
            'extern "C" bool coffee_data_plane_display_model(',
            'extern "C" void coffee_data_plane_display_context('))
        apply_code = extract_function(source, "void display_ui_apply(")
        font_code = extract_function(source, "static void display_set_font(")
        capture_code = extract_function(source, 'extern "C" bool coffee_capture_send(')
        witness = (r'''
#include "data_plane.h"
#include "brew_runtime.h"
#include "coffee_ble.h"
#include "brew_observations.hpp"
#include "display_capture.h"
#include "display_test_bindings.hpp"
#include "display_model.h"
#include "display_rotation_state.hpp"
#include "touch_event_ring.h"
#include "display_palette.h"
#include "display_timing.h"
#include "update_commands.h"
#include "ready_graph.h"
#include "shot_sounds.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef int *SemaphoreHandle_t;
typedef int portMUX_TYPE;
typedef int esp_err_t;
struct wifi_ap_record_t {};
struct StopLoop {};
#define pdTRUE 1
#define pdMS_TO_TICKS(value) (value)
#define portMAX_DELAY UINT32_MAX
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define ESP_OK 0
#define ESP_FAIL -1
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
static esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *) { return ESP_FAIL; }
#define IRAM_ATTR
using TaskHandle_t = void *;
static bool xPortInIsrContext() { return false; }
static TaskHandle_t xTaskGetCurrentTaskHandle() { return nullptr; }
#include "display_wifi.h"
static unsigned failure_mode, deleted;
static const char *failure_stage;
static void coffee_startup_diagnostics_worker(
    const char *stage, const char *, const char *status, const char *) {
    if (!strcmp(status, "degraded")) failure_stage = stage;
}
static coffee_brew_status_t s_brew_status = {};
extern "C" void coffee_brew_runtime_status(coffee_brew_status_t *status) {
    if (status != nullptr) *status = s_brew_status;
}
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *output) {
    if (output == nullptr) return false;
    *output = {};
    return true;
}

static portMUX_TYPE s_lock = 0;
static int s_capture_mutex_storage = 0;
static SemaphoreHandle_t s_display_capture_mutex = &s_capture_mutex_storage;
static constexpr char transaction[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static void reset_update() {
    coffee_update_reset();
    coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_ABSENT, nullptr);
}
static void publish_frame(uint16_t color) {
    coffee_display_ui_command_t *commands = nullptr;
    coffee_display_ui_graph_t *graph = nullptr;
    assert(coffee_layout_parse_begin(&commands, &graph));
    commands[0] = {};
    commands[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    commands[0].color = color;
    assert(coffee_display_link(commands, 1) == 0);
    assert(coffee_data_plane_display_ui_validate_for_geometry(commands, 1, nullptr, 0));
    assert(coffee_data_plane_display_ui_submit_for_geometry(commands, 1, nullptr, 0));
    coffee_layout_parse_end();
}
static coffee_machine_snapshot_t s_snapshot = {};
#define COFFEE_RECIPE_FIXTURE 1
#include "shot_recipes.hpp"
ShotRecipes s_recipes;
static coffee_pressure_status_t s_pressure_status = {};
static coffee_pump_strength_status_t s_pump_strength_status = {};
static time_t g_wall_time = 1765756800; // 01:00 Berlin in winter.
static bool g_advance_to_morning = false;
static BrewObservationOwner s_brew_observations = {};
static coffee_data_plane_status_t s_status = {};
static int *s_telemetry_queue = nullptr;
enum { TELEMETRY_INPUT_CAPTURE = 1, TELEMETRY_INPUT_SCALE = 2 };
struct TelemetryInput {
    uint8_t kind;
    union {
        coffee_capture_record_t capture;
        coffee_shot_scale_event_t scale;
    } value;
};
static bool activity_locked;
static TelemetryInput captured;
static bool queue_full;
static int xQueueSend(int *queue, const TelemetryInput *item, int wait) {
    assert(!activity_locked && queue == s_telemetry_queue && !wait);
    if (queue_full) return 0;
    captured = *item;
    return pdTRUE;
}
static uint32_t uxQueueMessagesWaiting(int *) { return 1; }
extern "C" void coffee_slot_lock(bool enter) {
    assert(activity_locked != enter);
    activity_locked = enter;
}
#include "pump_strength_state.hpp"
static bool s_started = true;
extern "C" bool coffee_data_plane_started(void) { return s_started; }
static int touch_notifications;
static TaskHandle_t s_touch_task = &touch_notifications;
static SemaphoreHandle_t s_display_ui_mutex = nullptr;
static bool allow_ui_read();
static bool replace_during_apply;
static int ui_lock;
static int xSemaphoreTake(SemaphoreHandle_t handle, TickType_t wait) {
    if (handle != &ui_lock) return pdTRUE;
    if (!wait && !allow_ui_read()) return 0;
    if (ui_lock) return 0;
    ui_lock = 1;
    return pdTRUE;
}
static void xTaskNotifyGive(TaskHandle_t task) {
    assert(!activity_locked && task == s_touch_task);
    ++touch_notifications;
}
static uint64_t g_now = 1000000000ULL;
static uint32_t g_tick = 0;
static int g_delay_calls = 0;
static bool g_inject_sleep = false;
static bool g_inject_sound = false;
static bool g_inject_uart_after_frame_start = false;
static bool g_publish_after_frame_start = false;
static bool g_publish_during_acquire = false;
static bool g_fail_first_wake_acquire = false;
static bool g_inject_remote_wake = false;
static bool g_inject_ota_on_second_frame = false;
static bool g_dual_slot = false;
static bool g_inject_confirm_after_ota = false;
static bool g_fail_first_ota_restore_acquire = false;
static int g_render_count = 0;
static int g_allocation_count = 0;
static constexpr const char capture_id[] = "0123456789abcdef0123456789abcdef";
static constexpr const char capture_runtime[] = "runtime-wake";

static coffee_display_capture_status_t frozen(std::vector<uint8_t> &pixels) {
    coffee_display_capture_status_t status = {};
    assert(coffee_data_plane_display_capture_status(capture_id, capture_runtime,
            &status) == COFFEE_DISPLAY_CAPTURE_OK);
    assert(status.state == 3 && status.byte_count == COFFEE_DISPLAY_CAPTURE_BYTES);
    pixels.resize(status.byte_count);
    for (uint32_t off = 0; off < status.byte_count; off += COFFEE_DISPLAY_CAPTURE_READ_MAX) {
        uint16_t length = std::min<uint32_t>(status.byte_count - off,
                                             COFFEE_DISPLAY_CAPTURE_READ_MAX);
        assert(coffee_data_plane_display_capture_read(capture_id, capture_runtime, off,
            length, pixels.data() + off, &status) == COFFEE_DISPLAY_CAPTURE_OK);
    }
    return status;
}
static int g_render_state_allocation_count = 0;
static int g_stale_markers = 0;
static int g_ui_acquire_calls = 0;
static std::vector<uint8_t> g_presented;
static std::vector<uint8_t> g_frame_markers;

static void reset_brew_observation_fixture() {
    s_brew_observations.reset_brew_input_locked();
    const BrewObservationStopRun run = s_brew_observations.stop_input_run_locked();
    if (run.run_active)
        s_brew_observations.invalidate_stop_input_run_locked(run.run_generation);
}

static void publish_brew_observation_fixture(bool timer_known, bool run_active) {
    coffee_brew_input_t input = {};
    input.timer_known = timer_known ? 1U : 0U;
    input.brew_rise_rx_us = 0U;
    s_brew_observations.publish_telemetry_input_locked(input, 0);

    const BrewObservationStopRun run = s_brew_observations.stop_input_run_locked();
    if (run_active && !run.run_active) {
        uint32_t run_generation = run.run_generation + 1U;
        if (run_generation == 0U) run_generation = 1U;
        s_brew_observations.begin_stop_input_run_locked(
            run_generation, g_now, 0U);
    } else if (!run_active && run.run_active) {
        s_brew_observations.invalidate_stop_input_run_locked(run.run_generation);
    }
}

struct TestFont { int value; };
static std::vector<std::string> g_drawn_text;
namespace fonts {
TestFont Font0={0}, DejaVu9={1}, DejaVu12={2}, DejaVu18={3}, DejaVu40={4};
TestFont DejaVu24={24}, DejaVu56={56};
}

bool display_capture_take(TickType_t timeout = 0) {
    (void)timeout;
    return true;
}
void xSemaphoreGive(SemaphoreHandle_t handle) {
    if (handle == &ui_lock) {
        assert(ui_lock == 1);
        ui_lock = 0;
    }
}
void *heap_caps_calloc(size_t count, size_t size, uint32_t) {
    if (count * size == COFFEE_DISPLAY_CAPTURE_BYTES) ++g_allocation_count;
    else if (failure_mode == 2) return nullptr;
    else ++g_render_state_allocation_count;
    return calloc(count, size);
}
extern "C" bool coffee_data_plane_snapshot(coffee_machine_snapshot_t *out) {
    if (out == nullptr) return false;
    *out = s_snapshot;
    return true;
}
extern "C" bool coffee_data_plane_brew_runtime_snapshot(
        coffee_brew_runtime_snapshot_t *out) {
    if (out == nullptr) return false;
    *out = {};
    portENTER_CRITICAL(&s_lock);
    s_brew_observations.copy_runtime_projection_locked(s_status, out);
    out->native_request = s_recipes.seed_status().request;
    out->pump_decision = s_recipes.status().progress.decision;
    portEXIT_CRITICAL(&s_lock);
    return true;
}
extern "C" bool coffee_data_plane_pressure_status(coffee_pressure_status_t *out) {
    if (out == nullptr) return false;
    *out = s_pressure_status;
    return true;
}
extern "C" bool coffee_data_plane_pump_strength_status(
        coffee_pump_strength_status_t *out) {
    if (out == nullptr) return false;
    *out = s_pump_strength_status;
    return true;
}
static unsigned ui_notifications;
extern "C" void coffee_data_plane_control_owner_wake_ui(void) {
    assert(!activity_locked && !ui_lock);
    ++ui_notifications;
}
extern "C" const char coffee_firmware_version[] = "20260718094325";
uint64_t now_us() { g_now += 1000; return g_now; }
extern "C" uint64_t coffee_slot_clock() {
    return now_us();
}
TickType_t xTaskGetTickCount() { return g_tick; }
void vTaskDelete(void *task) { assert(!task); ++deleted; throw StopLoop(); }
void vTaskDelayUntil(TickType_t *last, TickType_t interval) {
    static uint64_t simulated_start_us = 0;
    ++g_delay_calls;
    if (g_inject_sound) {
        if (g_delay_calls == 1) simulated_start_us = 0;
        if (g_delay_calls == 18) throw StopLoop();
        s_snapshot.sample_rx_us = g_delay_calls == 8 || g_delay_calls == 9 ?
            g_now - 5000001ULL : g_now;
        s_snapshot.timer_state = g_delay_calls >= 10 ? COFFEE_MACHINE_TIMER_WARMING :
            g_delay_calls <= 2 ? COFFEE_MACHINE_TIMER_READY :
            g_delay_calls >= 6 ? COFFEE_MACHINE_TIMER_LAST_SHOT :
                                COFFEE_MACHINE_TIMER_SHOT;
        s_snapshot.timer_seconds = g_delay_calls >= 3 ? 1 : 0;
        if (g_delay_calls == 2) {
            s_recipes.seed_status().request.valid = 1;
            s_recipes.seed_status().request.requested_us = g_now - 1000000ULL;
            s_recipes.seed_status().request.admission_us = g_now;
            snprintf(s_recipes.seed_status().request.shot_id,
                     sizeof(s_recipes.seed_status().request.shot_id), "display-start");
        }
        if (g_delay_calls >= 6) s_recipes.seed_status().request = {};
        if (g_delay_calls == 3) simulated_start_us = g_now;
        s_snapshot.steam_mode_known = true;
        s_snapshot.steam_mode = g_delay_calls == 12 || g_delay_calls == 13 ||
            g_delay_calls == 16;
        s_snapshot.steam_mode_source = g_delay_calls < 12 ?
            COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW :
            g_delay_calls == 14 || g_delay_calls == 15 ?
                COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT :
                COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE;
        publish_brew_observation_fixture(true, g_delay_calls < 8);
        s_status.shot_live.phase = g_delay_calls >= 3 ?
            COFFEE_SHOT_LIVE_MACHINE : COFFEE_SHOT_LIVE_IDLE;
        snprintf(s_status.shot_live.shot_id,
                 sizeof(s_status.shot_live.shot_id), "display-start");
        s_status.shot_live.start_monotonic_us = simulated_start_us;
        s_status.shot_live.preinfusion.has_normal_brew_start_us = g_delay_calls >= 4;
        s_status.shot_live.preinfusion.normal_brew_start_us = g_now;
        *last += interval;
        ++g_tick;
        return;
    }
    if (g_delay_calls == 2) {
        coffee_telemetry_bind_locked(g_inject_sleep ? 1 : g_now);
        coffee_display_capture_status_t status = {};
        assert(coffee_data_plane_display_capture_request(capture_id, capture_runtime,
            &status) == COFFEE_DISPLAY_CAPTURE_OK);
        if (g_dual_slot) {
            coffee_usb_ota_poc_record_t slots = {};
            coffee_usb_ota_poc_upload_t upload = {};
            constexpr char newer[] =
                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
            assert(coffee_usb_ota_poc_record_init(&slots, 1024, transaction, transaction));
            assert(coffee_usb_ota_poc_begin_upload(&slots, 1024, newer, newer, false, &upload));
            assert(coffee_usb_ota_poc_finish_upload(&slots, &upload, 1024, newer, newer));
            assert(coffee_usb_ota_poc_prepare_activation(&slots));
            coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_PRESENT, &slots);
        } else if (g_inject_ota_on_second_frame) {
            coffee_update_request_t request = {};
            request.size_bytes = 1024;
            memcpy(request.transaction_id, transaction, sizeof(transaction));
            coffee_update_activating(&request);
            coffee_update_state(kOtaRebooting, nullptr);
            assert(coffee_update_waiting(transaction, 0, 100));
        }
    }
    if (g_delay_calls == 3 && g_dual_slot) {
        // A failed observation must discard the previous frame's valid scratch.
        coffee_update_loaded(COFFEE_USB_OTA_POC_LOOKUP_CORRUPT, nullptr);
    } else if (g_delay_calls == 3 && g_inject_confirm_after_ota) {
        assert(!coffee_update_waiting(transaction, 0, 100));
        coffee_ota_upload_status_t latest = {};
        assert(coffee_data_plane_ota_status(nullptr, &latest));
        assert(latest.transaction_id[0] == 'a');
        assert(coffee_update_waiting(latest.transaction_id, 0, 100));
        coffee_update_state(kOtaConfirmed, nullptr);
    }
    if (g_delay_calls == 3 && g_inject_remote_wake) {
        publish_frame(70);
        assert(coffee_data_plane_display_ui_wake("runtime-wake", 1));
    }
    if (g_delay_calls == (g_fail_first_wake_acquire ? 5 : 4) &&
        g_inject_remote_wake) g_now += 2000000ULL;
    if (g_delay_calls == 3 && g_advance_to_morning) g_wall_time += 6 * 3600;
    const int stop_after = g_advance_to_morning ? 4 : g_inject_remote_wake ?
        (g_fail_first_wake_acquire ? 6 : 5) :
        (g_fail_first_ota_restore_acquire ? 5 :
         (g_inject_confirm_after_ota ? 4 : 3));
    if (g_delay_calls == stop_after) throw StopLoop();
    *last += interval;
    ++g_tick;
}

struct FakeDisplay {
    int sleep_calls = 0;
    int wakeup_calls = 0;
    int pushes = 0;
    bool awake = true;
    uint8_t rotation = COFFEE_DISPLAY_DEFAULT_ROTATION;
    void setRotation(uint8_t value) { rotation = value; }
    bool wrong_size = false;
    int width() const { return failure_mode == 1 ? 0 : rotation & 1 ? 320 : wrong_size ? 239 : 240; }
    int height() const { return rotation & 1 ? 240 : 320; }
    void sleep() { assert(!activity_locked && awake); ++sleep_calls; awake = false; }
    void wakeup() { assert(!activity_locked && !awake); ++wakeup_calls; awake = true; }
    void startWrite() {}
    void endWrite() {}
    void waitDisplay() {
        if (g_inject_ota_on_second_frame && g_delay_calls == 2) {
            assert(coffee_update_waiting(transaction, 0, 100));
            // A new transaction reaches the update owner before DMA completes.
            // Only the ID from the frame already in flight may be acknowledged.
            coffee_update_request_t newer = {};
            memset(newer.transaction_id, 'a', 64);
            coffee_update_activating(&newer);
        }
    }
};
struct FakeButton {
    bool wasPressed() {
        // Simulate a UART worker updating activity between the frame's clock
        // sample and its activity snapshot.
        if (g_inject_uart_after_frame_start && g_delay_calls == 2) {
            coffee_capture_record_t record = {};
            record.length = 1;
            record.rx_read_us = g_now + 1;
            coffee_data_plane_capture(&record);
        }
        if (g_publish_after_frame_start && g_delay_calls == 2) {
            publish_frame(43);
        }
        return false;
    }
};
struct FakeTouchDetail {
    int16_t x = 0, y = 0;
    bool isPressed() const { return false; }
    bool wasPressed() const { return false; }
    bool wasReleased() const { return false; }
    bool wasClicked() const { return false; }
    int16_t distanceX() const { return 0; }
    int16_t distanceY() const { return 0; }
};
struct FakeTouch {
    FakeTouchDetail getDetail(int) const { return {}; }
    uint8_t getCount() const { return 0; }
};
struct FakeSpeakerConfig {
    uint32_t sample_rate = 48000;
    size_t dma_buf_count = 8;
    size_t dma_buf_len = 256;
};
struct FakeM5 {
    struct SpeakerDevice {
        std::vector<coffee_shot_sounds::Cue> played;
        FakeSpeakerConfig configuration;
        int begin_calls = 0;
        int end_calls = 0;
        int volume_calls = 0;
        uint8_t volume = 0;
        bool begin_succeeds = true;
        bool running = false;
        bool playing = false;
        bool isEnabled() const { return true; }
        FakeSpeakerConfig config() const { return configuration; }
        void config(const FakeSpeakerConfig &next) { configuration = next; }
        bool begin() {
            ++begin_calls;
            running = true; // A failing begin may have partially allocated resources.
            return begin_succeeds;
        }
        void end() { ++end_calls; running = playing = false; }
        bool isPlaying() const { return playing; }
        void setVolume(uint8_t value) {
            ++volume_calls;
            volume = value;
        }
        void reset() {
            played.clear();
            configuration = FakeSpeakerConfig{};
            begin_calls = end_calls = volume_calls = 0;
            volume = 0;
            begin_succeeds = true;
            running = playing = false;
        }
        bool playRaw(const int8_t *pcm, size_t count, uint32_t rate,
                     bool stereo, uint32_t repeat, int channel, bool replace) {
            using namespace coffee_shot_sounds;
            assert(rate == kSampleRate && !stereo && repeat == 1);
            assert(channel == 7 && replace);
            if (pcm == kStartPcm) {
                assert(s_snapshot.timer_state == COFFEE_MACHINE_TIMER_READY ||
                       s_snapshot.timer_state == COFFEE_MACHINE_TIMER_SHOT);
                assert(count == sizeof(kStartPcm)); played.push_back(Cue::Start);
            } else if (pcm == kPreinfusionEndPcm) {
                assert(count == sizeof(kPreinfusionEndPcm));
                played.push_back(Cue::PreinfusionEnd);
            } else if (pcm == kEndPcm) {
                assert(count == sizeof(kEndPcm));
                played.push_back(Cue::End);
            } else if (pcm == kWakePcm) {
                assert(count == sizeof(kWakePcm)); played.push_back(Cue::Wake);
            } else if (pcm == kStandbyPcm) {
                assert(count == sizeof(kStandbyPcm));
                played.push_back(Cue::Standby);
            } else if (pcm == kSteamStartPcm) {
                assert(count == sizeof(kSteamStartPcm));
                played.push_back(Cue::SteamStart);
            } else {
                assert(pcm == kSteamEndPcm && count == sizeof(kSteamEndPcm));
                played.push_back(Cue::SteamEnd);
            }
            playing = true;
            return true;
        }
    } Speaker;
    FakeDisplay Display;
    FakeButton BtnB;
    FakeTouch Touch;
    void update() {}
};
static FakeM5 M5;

static int destroyed_canvases;
class M5Canvas {
public:
    ~M5Canvas() { ++destroyed_canvases; }
    std::vector<uint8_t> pixels;
    struct Bar { int x, y, w, h; uint16_t color; };
    std::vector<Bar> bars;
    std::vector<int> window_edges, readings, requests;
    bool portrait = false;
    explicit M5Canvas(FakeDisplay *) : pixels(COFFEE_DISPLAY_CAPTURE_BYTES) {}
    void setColorDepth(int) {}
    void deleteSprite() { pixels.assign(COFFEE_DISPLAY_CAPTURE_BYTES, 0); }
    void *createSprite(int width, int height) {
        assert(width == M5.Display.width() && height == M5.Display.height());
        assert(width == 240 || width == 320);
        if (failure_mode == 3) return nullptr;
        if (replace_during_apply) {
            replace_during_apply = false;
            assert(coffee_data_plane_display_rotation_request(2));
            return nullptr;
        }
        portrait = width == 240;
        return this;
    }
    int width() const { return portrait ? 240 : COFFEE_DISPLAY_CAPTURE_WIDTH; }
    int height() const { return portrait ? 320 : COFFEE_DISPLAY_CAPTURE_HEIGHT; }
    void pushSprite(int, int) {
        ++M5.Display.pushes;
        g_presented = pixels;
        g_frame_markers.push_back(pixels.size() > 1 ? pixels[1] : 0);
    }
    void readRectRGB(int x, int y, int width, int height, uint8_t *out) {
        assert(x == 0 && y == 0 &&
               width == COFFEE_DISPLAY_CAPTURE_WIDTH &&
               height == COFFEE_DISPLAY_CAPTURE_HEIGHT);
        memcpy(out, pixels.data(), pixels.size());
    }
    void fillScreen(uint16_t color) {
        ++g_render_count;
        std::fill(pixels.begin(), pixels.end(), static_cast<uint8_t>(color));
    }
    void fillSprite(uint16_t color) { fillScreen(color); }
    void setTextWrap(bool) {}
    int textWidth(const char *text) const { return strlen(text) * 8; }
    void setTextColor(uint16_t, uint16_t) {}
    void setFont(const TestFont *) {}
    void setTextSize(float) {}
    void drawString(const char *text, int, int) {
        if (strcmp(text, "Firmware update") == 0) pixels[1] = 99;
        g_drawn_text.push_back(text);
    }
    void drawRightString(const char *text, int, int) { g_drawn_text.push_back(text); }
    void drawPixel(int x, int y, uint16_t color) {
        assert(x >= 0 && x < width() && y >= 0 && y < height());
        pixels[(y * width() + x) * 3] = color != 0;
    }
    void drawLine(int x, int, int end_x, int, uint16_t color) {
        if (x == end_x && color == kDisplayWeight) window_edges.push_back(x);
    }
    void drawSmoothLine(int, int, int, int, uint16_t) {}
    void drawRect(int, int, int, int, uint16_t) {}
    void fillRect(int x, int y, int w, int h, uint16_t color) {
        if (color == kDisplayDayBar || color == kDisplayWeight)
            bars.push_back({x, y, w, h, color});
    }
    void drawCircle(int x, int y, int radius, uint16_t color) {
        if (x + radius < width() - 82 && y <= 26 && radius == 3 && color == kDisplayAmber)
            ++g_stale_markers;
    }
    void fillCircle(int x, int, int radius, uint16_t color) {
        if (radius == 1 && color == kDisplayBlue) readings.push_back(x);
        if (radius == 1 && color == kDisplayAmber) requests.push_back(x);
    }
    void drawArc(int, int, int, int, int, int, uint16_t) {}
};

#include "display_layout.hpp"
static bool allow_ui_read() {
    ++g_ui_acquire_calls;
    if (g_fail_first_wake_acquire && g_delay_calls == 3) {
        assert(!M5.Display.awake); // A busy mailbox must not wake the panel.
        return false;
    }
    if (g_fail_first_ota_restore_acquire &&
        g_delay_calls >= 3 &&
        g_ui_acquire_calls == 2) {
        return false;
    }
    if (g_publish_during_acquire && g_ui_acquire_calls == 1) {
        // A publication wins the race just before the reader takes the mutex.
        publish_frame(42);
    }
    return true;
}
''' + font_code + "\n" + capture_code + r'''
''' + geometry_helper_code + r'''
''' + apply_code + "\n" +
service_code + "\n" + wake_api_code + r'''
// Use the same clock inside the included renderer and the display task.
#define time(unused) g_wall_time
''' + task_code + r'''
#undef time
// End a simulated run inside the adapter. No C++ exception crosses Rust.
static void *simulated_panel(void *workspace, coffee_display_timing::Exchange *turn) {
    try {
        return panel_driver.service(workspace, turn);
    } catch (const StopLoop &) {
        return nullptr;
    }
}
extern "C" void coffee_test_panel_invalidate();
extern "C" void coffee_test_panel_status(coffee_data_plane_status_t *);
static coffee_data_plane_status_t panel_before;
static void run_panel() {
    coffee_test_panel_status(&panel_before);
    coffee_display_timing::Driver port = {simulated_panel};
    coffee_display_timing::coffee_display_task(&port);
    coffee_test_panel_status(&s_status);
}
extern "C" bool coffee_test_audio(void *, void *, const coffee_display_timing::Driver *,
                                  coffee_display_timing::Exchange *, uint8_t);
struct Sound {
    uint64_t owner[5] = {};
    DisplayTaskState task = {};
    coffee_display_timing::Exchange turn = {};
    bool active = false;
    void sample(const coffee_brew_runtime_snapshot_t &runtime, uint8_t view) {
        task.render.input = runtime;
        task.render.frame.view = view;
        active = coffee_test_audio(owner, &task, &panel_driver, &turn, 80);
    }
    void sample() {
        coffee_brew_runtime_snapshot_t runtime = {};
        coffee_data_plane_brew_runtime_snapshot(&runtime);
        sample(runtime, COFFEE_DISPLAY_BREW);
    }
};

static void run_case(bool sleeping, bool stale = false,
                     bool uart_after_frame_start = false,
                     bool publish_after_frame_start = false,
                     bool publish_during_acquire = false) {
    coffee_display_capture_open_locked(false);
    reset_update();
    s_snapshot = {};
    s_status = {};
    publish_frame(42);
    if (stale) coffee_test_panel_invalidate();
    coffee_telemetry_bind_locked(g_now);
    g_delay_calls = 0;
    g_render_count = 0;
    const int render_state_allocations_before = g_render_state_allocation_count;
    g_stale_markers = 0;
    g_ui_acquire_calls = 0;
    g_presented.clear();
    M5.Display.sleep_calls = 0;
    M5.Display.wakeup_calls = 0;
    M5.Display.pushes = 0;
    M5.Display.awake = true;
    g_inject_sleep = sleeping;
    g_inject_uart_after_frame_start = uart_after_frame_start;
    g_publish_after_frame_start = publish_after_frame_start;
    g_publish_during_acquire = publish_during_acquire;
    g_inject_remote_wake = false;
    coffee_display_profile_t before = {}, after = {};
    coffee_panel_profile_locked(&before, g_now);
    run_panel();
    coffee_panel_profile_locked(&after, g_now);
    assert(after.at_us == g_now);
    const auto pushes = static_cast<unsigned>(M5.Display.pushes);
    assert(after.presentations - before.presentations == pushes);
    assert(s_status.display_renders - panel_before.display_renders == pushes);
    assert(s_status.display_awake == M5.Display.awake);
    assert(after.cycles - before.cycles >= after.presentations - before.presentations);
    unsigned prepared = 0, pushed = 0;
    for (unsigned i = 0; i < 64; ++i) {
        prepared += after.prepare_times[i] - before.prepare_times[i];
        pushed += after.push_times[i] - before.push_times[i];
    }
    assert(prepared == pushes && pushed == pushes);

    const int expected_frames = publish_after_frame_start || g_advance_to_morning ? 2 : 1;
    assert(g_render_count == expected_frames);
    assert(M5.Display.pushes == expected_frames);
    assert(g_allocation_count == 1); // One buffer across releases and panel restarts.
    assert(g_render_state_allocation_count == render_state_allocations_before + 1);
    assert(g_presented.size() == COFFEE_DISPLAY_CAPTURE_BYTES);
    std::vector<uint8_t> captured_pixels;
    const auto capture = frozen(captured_pixels);
    assert(capture.state == 3);
    assert(capture.presented_generation ==
           static_cast<uint32_t>(g_advance_to_morning ? 1 : expected_frames));
    assert(capture.display_awake == (sleeping ? 0 : 1));
    assert(memcmp(captured_pixels.data(), g_presented.data(),
                  g_presented.size()) == 0);
    assert(M5.Display.sleep_calls == (sleeping ? 1 : 0));
    assert(M5.Display.wakeup_calls == (g_advance_to_morning ? 1 : 0));
    assert(g_stale_markers == (stale && !publish_during_acquire ? 1 : 0));
    assert(s_status.display_sleep_transitions - panel_before.display_sleep_transitions == (sleeping ? 1 : 0));
    assert(s_status.display_wake_transitions - panel_before.display_wake_transitions == (g_advance_to_morning ? 1 : 0));
    const char *reason = g_advance_to_morning ? "sleep_disabled" :
        sleeping ? "uart_idle" : "uart";
    assert(strcmp(s_status.display_power_reason, reason) == 0);
    if (sleeping) assert(s_status.display_last_sleep_uart_age_ms > 30000);
    g_publish_after_frame_start = false;
    g_publish_during_acquire = false;
    g_inject_uart_after_frame_start = false;
    assert(coffee_data_plane_display_capture_release(capture_id, capture_runtime)
           == COFFEE_DISPLAY_CAPTURE_OK);
}

static void run_explicit_wake_case(bool busy_mailbox = false) {
    coffee_display_capture_open_locked(false);
    reset_update();
    s_snapshot = {};
    s_status = {};
    publish_frame(42);
    coffee_telemetry_bind_locked(g_now);
    coffee_display_timing::Input discarded = {};
    coffee_display_timing::coffee_panel_inputs_locked(&discarded, g_now);
    g_delay_calls = 0;
    g_render_count = 0;
    g_stale_markers = 0;
    g_ui_acquire_calls = 0;
    g_presented.clear();
    M5.Display.sleep_calls = 0;
    M5.Display.wakeup_calls = 0;
    M5.Display.pushes = 0;
    M5.Display.awake = true;
    g_inject_sleep = true;
    g_inject_remote_wake = true;
    g_fail_first_wake_acquire = busy_mailbox;
    run_panel();

    assert(g_delay_calls == (busy_mailbox ? 6 : 5));
    assert(M5.Display.sleep_calls == 2); // It returns to normal idle sleep after the request expires.
    assert(M5.Display.wakeup_calls == 1);
    assert(!M5.Display.awake);
    assert(g_render_count == 2 && M5.Display.pushes == 2);
    assert(g_presented[0] == 70); // The owner rendered the latest mailbox after waking.
    assert(s_status.display_manual_wakes - panel_before.display_manual_wakes == 1);
    assert(s_status.display_awake == 0);
    assert(s_status.display_sleep_transitions - panel_before.display_sleep_transitions == 2);
    assert(s_status.display_wake_transitions - panel_before.display_wake_transitions == 1);
    assert(s_status.display_last_wake_us > 0);
    assert(s_status.display_last_sleep_us > s_status.display_last_wake_us);
    std::vector<uint8_t> captured_pixels;
    const auto capture = frozen(captured_pixels);
    assert(capture.state == 3);
    assert(capture.display_awake == 0);
    assert(captured_pixels[0] == 42); // Capture stayed frozen; wake did not replace it.
    assert(coffee_data_plane_display_capture_release(capture_id, capture_runtime)
           == COFFEE_DISPLAY_CAPTURE_OK);
    g_fail_first_wake_acquire = false;
}

static void run_ota_overlay_capture_case(bool dual = false) {
    coffee_display_capture_open_locked(false);
    s_snapshot = {};
    s_status = {};
    publish_frame(42);
    // Keep UI status stale across the baseline and OTA frames so a changed
    // generation or staleness signal cannot hide a broken OTA force-render.
    coffee_test_panel_invalidate();
    reset_update();
    coffee_telemetry_bind_locked(g_now);
    coffee_display_timing::Input discarded = {};
    coffee_display_timing::coffee_panel_inputs_locked(&discarded, g_now);
    g_delay_calls = 0;
    g_render_count = 0;
    g_stale_markers = 0;
    g_ui_acquire_calls = 0;
    g_presented.clear();
    g_frame_markers.clear();
    M5.Display.sleep_calls = 0;
    M5.Display.wakeup_calls = 0;
    M5.Display.pushes = 0;
    M5.Display.awake = true;
    g_inject_sleep = true;
    g_inject_remote_wake = false;
    g_dual_slot = dual;
    g_inject_ota_on_second_frame = !dual;
    g_inject_confirm_after_ota = true;
    g_fail_first_ota_restore_acquire = true;
    run_panel();

    assert(M5.Display.sleep_calls == 0); // OTA and restoration bypass UART-idle sleep.
    assert(M5.Display.pushes == 3); // Baseline, OTA, then the complete restored UI.
    assert(g_ui_acquire_calls == 3); // Baseline and two restore attempts; OTA bypasses UI.
    assert(g_frame_markers.size() == 3);
    assert(g_frame_markers[1] == 99); // The second frame is the OTA overlay.
    assert(g_frame_markers[2] == 42); // A busy restore never presents a blank frame.
    assert(g_presented[0] == 42); // Confirmed status restored the normal composition.
    std::vector<uint8_t> captured_pixels;
    const auto capture = frozen(captured_pixels);
    assert(capture.state == 3);
    assert(captured_pixels[0] ==
           static_cast<uint8_t>(kDisplayBackground));
    assert(captured_pixels[1] == 99); // Capture froze the OTA frame.
    assert(memcmp(captured_pixels.data(), g_presented.data(),
                  g_presented.size()) != 0); // Frozen capture is the prior OTA frame.
    assert(coffee_update_waiting(transaction, 0, 100) == dual);
    g_dual_slot = false;
    g_inject_ota_on_second_frame = false;
    g_inject_confirm_after_ota = false;
    g_fail_first_ota_restore_acquire = false;
    assert(coffee_data_plane_display_capture_release(capture_id, capture_runtime)
           == COFFEE_DISPLAY_CAPTURE_OK);
}

int main() {
    coffee_identity_bind_locked(nullptr, "runtime-wake", nullptr, nullptr, nullptr);
    // A replacement arrives while the panel driver is allocating its
    // sprite. Failure restores the old geometry without releasing touch
    // or erasing the newer request. The next frame must apply it.
    {
        DisplayTaskState task;
        auto &panel = task.canvas;
        s_status.touch_input_available = true;
        assert(coffee_data_plane_display_rotation_request(0));
        assert(!coffee_display_timing::coffee_test_rotation(&task, &panel_driver));
        assert(coffee_rotation_poll_locked() == COFFEE_TOUCH_IO_PAUSED);
        s_display_ui_mutex = &ui_lock;
        ui_lock = 1;
        assert(!coffee_display_timing::coffee_test_rotation(&task, &panel_driver));
        assert(ui_lock == 1 && M5.Display.rotation == 1 && !touch_notifications);
        ui_lock = 0;
        coffee_touch_event_t contact = {};
        contact.x = 333;
        assert(coffee_touch_store_locked(&contact));
        coffee_touch_event_batch_t batch = {};
        const unsigned wakes_before_rotation = ui_notifications;
        replace_during_apply = true;
        assert(!coffee_display_timing::coffee_test_rotation(&task, &panel_driver));
        assert(ui_notifications == wakes_before_rotation);
        assert(!ui_lock && !replace_during_apply && M5.Display.rotation == 1 && !panel.portrait);
        assert(coffee_touch_read_locked(true, 0, 16, &batch));
        assert(batch.count == 1 && batch.events[0].display_rotation == 1);
        coffee_test_panel_status(&s_status);
        coffee_rotation_machine_locked(&s_snapshot);
        assert(!touch_notifications && s_status.display_rotation_pending &&
               s_snapshot.display_rotation_requested == 2);
        assert(coffee_display_timing::coffee_test_rotation(&task, &panel_driver));
        assert(ui_notifications == wakes_before_rotation + 1);
        assert(M5.Display.rotation == 2 && panel.portrait && touch_notifications == 1);
        assert(coffee_touch_read_locked(true, 0, 16, &batch));
        assert(!batch.count && batch.newest_sequence == 1 && batch.display_rotation == 2);
        assert(coffee_touch_store_locked(&contact));
        assert(coffee_touch_read_locked(true, 0, 16, &batch));
        assert(batch.count == 1 && batch.newest_sequence == 2 && batch.lost == 1);
        assert(batch.events[0].display_geometry_generation == 2 &&
               batch.events[0].display_rotation == 2 && batch.events[0].x == 333);
        coffee_test_panel_status(&s_status);
        coffee_rotation_machine_locked(&s_snapshot);
        assert(s_snapshot.display_width == 240 && s_snapshot.display_height == 320 &&
               s_status.display_geometry_generation == 2);
        assert(coffee_data_plane_display_rotation_request(1));
        assert(coffee_display_timing::coffee_test_rotation(&task, &panel_driver));
        assert(!ui_lock && !panel.portrait && touch_notifications == 2);
        // Reject inconsistent hardware dimensions before allocating the
        // new sprite. Retain the last committed orientation and generation.
        coffee_test_panel_status(&s_status);
        const auto generation = s_status.display_geometry_generation;
        M5.Display.wrong_size = true;
        assert(coffee_data_plane_display_rotation_request(0));
        assert(!coffee_display_timing::coffee_test_rotation(&task, &panel_driver));
        assert(!ui_lock && M5.Display.rotation == 1 && !panel.portrait);
        coffee_test_panel_status(&s_status);
        assert(s_status.display_geometry_generation == generation);
        assert(s_status.display_rotation_error == COFFEE_DISPLAY_ROTATION_ERROR_CANVAS);
        assert(!s_status.display_rotation_pending && touch_notifications == 3);
        assert(ui_notifications == wakes_before_rotation + 2);
        // Request the still-applied orientation. This clears the error
        // without replacing the canvas or carrying portrait into next boot.
        assert(coffee_data_plane_display_rotation_request(1));
        assert(touch_notifications == 4);
        coffee_test_panel_status(&s_status);
        assert(!s_status.display_rotation_error && !s_status.display_rotation_pending);
        assert(s_status.display_geometry_generation == generation);
        assert(coffee_layout_open());
        s_status.touch_input_available = false;
        coffee_rotation_poll_locked();
        M5.Display = FakeDisplay{};
        g_frame_markers.clear();
    }
    const char *failures[] = {nullptr, "display_rotation_init_failed",
        "display_model_create_failed", "display_canvas_create_failed"};
    for (failure_mode = 1; failure_mode <= 3; ++failure_mode) {
        failure_stage = nullptr;
        const int before = destroyed_canvases;
        const int allocations = g_render_state_allocation_count;
        run_panel();
        assert(destroyed_canvases - before == (failure_mode == 3));
        assert(g_render_state_allocation_count - allocations == (failure_mode == 3));
        assert(deleted == failure_mode && failure_stage);
        assert(!strcmp(failure_stage, failures[failure_mode]));
        assert(s_status.display_errors - panel_before.display_errors == (failure_mode == 3));
        assert(!s_status.display_awake && !M5.Display.pushes);
    }
    failure_mode = 0;
    // Both rotations must show every build digit beneath the icon row.
    for (bool rotated : {false, true}) {
        M5Canvas panel(&M5.Display);
        panel.portrait = rotated;
        DisplayRenderState idle = {};
        coffee_display_ui_command_t version = {};
        version.opcode = COFFEE_DISPLAY_UI_TEXT_RIGHT;
        version.binding = COFFEE_DISPLAY_FIELD_firmware;
        strcpy(version.payload.text, "v%s");
        version.args[0] = panel.width() - 8;
        version.args[1] = 20;
        display_retained_apply(panel, &version, 1, nullptr, idle);
        for (int digit = 0; digit < 14; ++digit) {
            int dots = 0;
            const int left = panel.width() - 77 + digit * 5;
            for (int y = 20; y < 26; ++y)
                for (int x = left; x < left + 4; ++x)
                    dots += panel.pixels[(y * panel.width() + x) * 3];
            assert(dots > 0);
        }
        idle.frame.view = COFFEE_DISPLAY_STANDBY;
        idle.frame.statistics.loaded = true;
        strcpy(idle.frame.statistics.today_count, "1");
        strcpy(idle.frame.statistics.today_dose, "~18 g");
        strcpy(idle.frame.statistics.month_name, "January");
        strcpy(idle.frame.statistics.month_count, "13");
        strcpy(idle.frame.statistics.month_dose, "~216 g*");
        auto &stats = idle.frame.statistics;
        stats.day_count = 31;
        stats.day_counts[0] = 8;
        stats.day_counts[2] = 4;
        stats.day_counts[30] = 1;
        coffee_display_ui_command_t summary = {};
        summary.opcode = COFFEE_DISPLAY_UI_STATISTICS;
        display_retained_apply(panel, &summary, 1, nullptr, idle);
        for (auto text : {"Today", "1", "shot", "~18 g coffee", "January", "13",
                          "shots", "31", "Swipe up for statistics"})
            assert(std::find(g_drawn_text.begin(), g_drawn_text.end(), text) != g_drawn_text.end());
        assert(std::any_of(g_drawn_text.begin(), g_drawn_text.end(),
            [](const std::string &s) { return s.find("~216 g*") == 0; }));
        const auto &bars = panel.bars;
        assert(bars.size() == 3);
        assert(bars[0].x + 2 * bars[0].w <= bars[1].x); // Day two stays empty.
        assert(bars[0].h > bars[1].h && bars[1].h > bars[2].h);
        assert(bars[2].x > panel.width() * 9 / 10 && bars[2].color == kDisplayWeight);
        for (const auto &bar : bars) {
            assert(bar.w > 0 && bar.x >= 0 && bar.x + bar.w <= panel.width());
            assert(bar.h > 0 && bar.y > 105 && bar.y + bar.h < panel.height() - 31);
        }
        const auto signature = display_frame_signature(&summary, 1, nullptr, idle);
        std::swap(stats.day_counts[0], stats.day_counts[1]);
        assert(signature != display_frame_signature(&summary, 1, nullptr, idle));
        stats = {};
        stats.loaded = true;
        stats.day_count = 1;
        panel.bars.clear();
        display_retained_apply(panel, &summary, 1, nullptr, idle);
        assert(panel.bars.empty());

        // The extra heater scale narrows the plot. A completed extraction
        // must still start and end at the samples with those timestamps.
        for (int mask : {1, 3}) {
            M5Canvas steam(&M5.Display);
            steam.portrait = rotated;
            DisplayRenderState state = {};
            state.frame.graph_mask = mask;
            state.frame.value[COFFEE_DISPLAY_FIELD_display_target] = 136;
            state.machine.graph_count = 2;
            state.machine.graph_head_us = 61000000;
            state.machine.graph_timestamps_us[0] = 31000000;
            state.machine.graph_timestamps_us[1] = 61000000;
            state.machine.graph_tenths[0] = 920;
            state.machine.graph_tenths[1] = 1250;
            state.machine.heater_graph_percent[1] = 100;
            state.model.window_count = 1;
            state.model.windows[0] = {31000000, 61000000, true};
            coffee_display_ui_command_t graph = {};
            graph.opcode = COFFEE_DISPLAY_UI_TEMPERATURE_GRAPH;
            display_retained_apply(steam, &graph, 1, nullptr, state);
            assert(steam.window_edges.size() == 2);
            assert(steam.window_edges == steam.readings);
            if (mask & 2) assert(steam.requests == steam.readings);
            else assert(steam.requests.empty());
        }
        g_drawn_text.clear();
    }
    // On a rotated review, the stage duration must remain readable next to
    // the Details control even when the imported label fills the text slot.
    DisplayRenderState review = {};
    review.frame.view = COFFEE_DISPLAY_HISTORY;
    review.frame.value[COFFEE_DISPLAY_FIELD_shot_page] = 1;
    strcpy(review.frame.timestamp, "Extra long stage 10.2 s");
    coffee_display_ui_command_t stamp = {};
    stamp.opcode = COFFEE_DISPLAY_UI_TEXT;
    stamp.binding = COFFEE_DISPLAY_FIELD_timestamp;
    strcpy(stamp.payload.text, "%s");
    stamp.args[0] = 8;
    stamp.args[1] = 30;
    M5Canvas portrait(&M5.Display);
    portrait.portrait = true;
    display_retained_apply(portrait, &stamp, 1, nullptr, review);
    assert(g_drawn_text.size() == 1);
    const auto &label = g_drawn_text.back();
    assert(portrait.textWidth(label.c_str()) + 8 < 176);
    assert(label.size() >= 6 && label.substr(label.size() - 6) == "10.2 s");
    g_drawn_text.clear();

    DisplayRenderState planned = {};
    coffee_display_model_init(&planned.model);
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    coffee_display_frame_t navigation_context = {};
    navigation_context.view = COFFEE_DISPLAY_PLAN;
    navigation_context.plan.page = 2;
    navigation_context.plan.count = 2;
    navigation_context.plan.row_count = 1;
    strcpy(navigation_context.plan.heading, "Extraction");
    strcpy(navigation_context.plan.rows[0][0], "Finish");
    strcpy(navigation_context.plan.rows[0][1], "38.0 g predicted");
    coffee_display_ui_command_t plan_command = {};
    plan_command.opcode = COFFEE_DISPLAY_UI_PLAN;
    M5Canvas plan_canvas(&M5.Display);
    coffee_display_model_t published = {};
    coffee_data_plane_display_context(&navigation_context);
    display_refresh_model(planned);
    assert(planned.frame.view == COFFEE_DISPLAY_PLAN);
    assert(coffee_data_plane_display_model(&published));
    assert(published.frame.view == COFFEE_DISPLAY_READY);
    assert(published.frame.value[COFFEE_DISPLAY_FIELD_ready_page] == 0);
    display_retained_apply(plan_canvas, &plan_command, 1, nullptr, planned);
    const std::vector<std::string> expected_plan = {
        "SHOT PLAN", "", "0g > 0g > 0s > 0C", "Extraction",
        "Finish", "38.0 g predicted", "2 / 2"};
    assert(g_drawn_text == expected_plan);
    const uint64_t plan_signature = display_frame_signature(
        &plan_command, 1, nullptr, planned);
    assert(plan_signature == display_frame_signature(&plan_command, 1, nullptr, planned));
    coffee_display_remember(&planned);
    assert(coffee_display_unchanged(&planned));
    ++planned.machine.graph_sequence;
    assert(!coffee_display_unchanged(&planned));
    --planned.machine.graph_sequence;
    assert(coffee_display_unchanged(&planned));
    ++planned.frame.plan.page;
    assert(!coffee_display_unchanged(&planned));
    ++navigation_context.plan.page;
    display_refresh_model(planned);
    assert(planned.frame.plan.page == 2);
    coffee_data_plane_display_context(&navigation_context);
    display_refresh_model(planned);
    assert(planned.frame.plan.page == 3);
    assert(!coffee_display_unchanged(&planned));
    assert(plan_signature != display_frame_signature(&plan_command, 1, nullptr, planned));
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snprintf(s_status.shot_live.shot_id,
             sizeof(s_status.shot_live.shot_id), "planned-live");
    s_status.shot_live.start_monotonic_us = g_now;
    display_refresh_model(planned);
    assert(planned.frame.view == COFFEE_DISPLAY_BREW);
    g_drawn_text.clear();
    display_retained_apply(plan_canvas, &plan_command, 1, nullptr, planned);
    assert(g_drawn_text.empty());
    // A stock timer can run without an active recording. The previous
    // request and the currently selected plan do not describe that timer.
    navigation_context = {};
    coffee_data_plane_display_context(&navigation_context);
    s_status.shot_live = {};
    s_status.shot_live.completed.available = 1;
    strcpy(s_status.shot_live.completed.shot_id, "previous-shot");
    s_recipes.seed_status().request = {};
    s_recipes.seed_status().request.requested_us = g_now - 1000000;
    s_recipes.seed_selected().recipe.profile_kind = COFFEE_RECIPE_STAGES;
    s_recipes.seed_selected().recipe.stage_count = 4;
    s_recipes.seed_selected().recipe.target_output_g = 36;
    DisplayRenderState stock = {};
    coffee_display_model_init(&stock.model);
    display_refresh_model(stock);
    assert(stock.frame.view == COFFEE_DISPLAY_BREW);
    assert(stock.frame.pump_start_ms == 0 && !stock.frame.stage_count &&
           !stock.model.shot_id[0] &&
           !(stock.frame.value[COFFEE_DISPLAY_FIELD_output] > 0));
    g_now += 6000000;
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    display_refresh_model(stock);
    assert(stock.frame.view == COFFEE_DISPLAY_READY && stock.model.window_count == 0);
    s_snapshot = {};
    navigation_context = {};
    coffee_data_plane_display_context(&navigation_context);

    M5.Speaker.reset();
    s_snapshot = {};
    s_status = {};
    s_recipes.seed_status().request = {};
    s_pump_strength_status = {};
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    s_snapshot.sample_age_ms = 0;
    s_snapshot.sample_rx_us = g_now;
    s_snapshot.temperature_c = 94.0f;
    s_snapshot.target_temperature_c = 94.0f;
    publish_brew_observation_fixture(true, true);
    s_recipes.seed_status().request.valid = 1;
    s_recipes.seed_status().request.requested_us = g_now - 1000000ULL;
    snprintf(s_recipes.seed_status().request.shot_id,
             sizeof(s_recipes.seed_status().request.shot_id), "coherent-start");
    DisplayRenderState coherent_start = {};
    coffee_display_model_init(&coherent_start.model);
    display_refresh_model(coherent_start);
    assert(coherent_start.frame.view == COFFEE_DISPLAY_READY);
    Sound coherent_sounds;
    coherent_sounds.sample(coherent_start.input, coherent_start.frame.view);
    assert(M5.Speaker.played.empty() && M5.Speaker.begin_calls == 0);

    s_recipes.seed_status().request.admission_us = g_now - 500000ULL;
    s_recipes.seed_status().recording_pending = true;
    s_recipes.seed_requested().recipe.profile_kind = COFFEE_RECIPE_STAGES;
    s_recipes.seed_requested().recipe.revision = 1;
    s_recipes.seed_requested().recipe.stage_count = 4;
    s_recipes.seed_status().request.profile_entry_temperature_c = 92;
    s_recipes.seed_status().request.target_temperature_c = 94;
    s_brew_status.loading = {s_recipes.seed_status().request.requested_us - 1, 80, 90, 94};
    const auto previous_time = g_wall_time;
    g_wall_time = 1765756800;  // 15 December 2025, UTC midnight.
    display_refresh_model(coherent_start);
    assert(coherent_start.frame.view == COFFEE_DISPLAY_BREW);
    assert(!strcmp(coherent_start.frame.timestamp, "15.12.2025 00:00 UTC"));
    g_wall_time += 60;
    assert(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 1.0);
    assert(coherent_start.frame.goal.value == 92 &&
           !isfinite(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction]));
    s_brew_status.loading = {s_recipes.seed_status().request.requested_us, 86, 89, 92};
    display_refresh_model(coherent_start);
    assert(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction] == .5);
    char loading_text[24];
    assert(!strcmp(display_bound_text(coherent_start.frame, COFFEE_DISPLAY_FIELD_stage_caption,
        loading_text, sizeof(loading_text)), "Heat loading"));
    assert(!strcmp(display_bound_text(coherent_start.frame, COFFEE_DISPLAY_FIELD_shot_secondary,
        loading_text, sizeof(loading_text)), "Projected 89.0 C"));
    s_brew_status.loading.projected_c = NAN;
    display_refresh_model(coherent_start);
    assert(!isfinite(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction]));
    assert(coherent_start.input.shot_live.phase == COFFEE_SHOT_LIVE_IDLE);
    coherent_sounds.sample(coherent_start.input, coherent_start.frame.view);
    assert((M5.Speaker.played == std::vector<coffee_shot_sounds::Cue>{
        coffee_shot_sounds::Cue::Start}));

    s_status.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snprintf(s_status.shot_live.shot_id,
             sizeof(s_status.shot_live.shot_id), "coherent-start");
    s_status.shot_live.start_monotonic_us = g_now - 250000ULL;
    display_refresh_model(coherent_start);
    assert(coherent_start.frame.view == COFFEE_DISPLAY_BREW);
    assert(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_brew] == 1.0);
    assert(!strcmp(coherent_start.frame.timestamp, "15.12.2025 00:00 UTC"));
    g_wall_time = previous_time;
    assert(coherent_start.input.shot_live.start_monotonic_us ==
           s_status.shot_live.start_monotonic_us);
    coherent_sounds.sample(coherent_start.input, coherent_start.frame.view);
    assert((M5.Speaker.played == std::vector<coffee_shot_sounds::Cue>{
        coffee_shot_sounds::Cue::Start}));
    char mode_text[32];
    assert(strcmp(display_bound_text(coherent_start.frame,
        COFFEE_DISPLAY_FIELD_mode_label, mode_text, sizeof(mode_text)),
        "BREW") == 0);

    // The operator changes the selected recipe while the pinned profile runs.
    // A pressure ramp after two sensor exits uses its observed entry time.
    s_recipes.seed_selected().recipe.revision = 3;
    const auto profile_start_us = s_status.shot_live.start_monotonic_us;
    s_recipes.seed_status().request.execution_start_us = profile_start_us;
    coffee_brew_pump_decision_status_t step = {};
    step.profile_active = true;
    coffee_recipes_publish(&s_recipes, &step, profile_start_us, profile_start_us);
    step.profile_stage = 1;
    coffee_recipes_publish(&s_recipes, &step, profile_start_us, profile_start_us + 2599000);
    auto &program = s_recipes.seed_requested().program;
    program.version = COFFEE_RECIPE_PROFILE_VERSION;
    program.stage_count = 4;
    auto &ramp = program.stages[2];
    ramp.pump = COFFEE_PROFILE_PUMP_PRESSURE;
    ramp.end = 9;
    ramp.curve = COFFEE_PROFILE_CURVE_LINEAR;
    ramp.span = 10;
    ramp.axis = COFFEE_PROFILE_STAGE_TIME;
    ramp.exit_count = 2;
    ramp.exits[0] = {COFFEE_PROFILE_PRESSURE, 0, COFFEE_PROFILE_ADVANCE, 0, 9};
    ramp.exits[1] = {COFFEE_PROFILE_SHOT_TIME, 0, COFFEE_PROFILE_ADVANCE, 0, 27};
    step.profile_stage = 2;
    step.profile_pump = ramp.pump;
    step.profile_target = 2.77;
    coffee_recipes_publish(&s_recipes, &step, profile_start_us, profile_start_us + 15199000);
    const uint64_t saved_now = g_now;
    g_now = profile_start_us + 16650000;
    // The live footer follows the scale, even while the objective is pressure.
    // Zero is a reading. The last sample must expire as the shot continues.
    auto publish_flow = [&](int32_t cg_s) {
        coffee_shot_stop_scale_sample_t sample = {};
        sample.valid = sample.flow_valid = 1;
        sample.received_us = g_now;
        sample.reported_flow_cg_s = cg_s;
        s_brew_observations.publish_live_state_locked(s_status, coherent_start.input.input,
            s_status.shot_live, g_now, {}, sample, false, {}, false);
        display_refresh_model(coherent_start);
    };
    publish_flow(0);
    assert(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_flow] == 0);
    publish_flow(135);
    assert(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_flow] == 1.35);
    const auto &goal = coherent_start.frame.goal;
    assert(goal.value == 9 && goal.target_ms == 25199 && goal.exit_ms == 27000);
    assert(coherent_start.frame.pump_start_ms ==
           (profile_start_us - s_recipes.seed_status().request.requested_us) / 1000);
    // End the ramp early. Only the first and third intervals count here.
    program.stages[3].pump = COFFEE_PROFILE_PUMP_TIME;
    program.stages[3].end = 36;
    program.stages[3].span = 50;
    program.count_time_from[3] = 5;
    s_recipes.seed_live().recipe = s_recipes.seed_requested().recipe;
    s_recipes.seed_live().program = program;
    s_recipes.seed_status().recording_pending = false;
    step.profile_stage = 3;
    step.profile_pump = COFFEE_PROFILE_PUMP_TIME;
    coffee_recipes_publish(&s_recipes, &step, profile_start_us, profile_start_us + 18000000);
    g_now = profile_start_us + 40300000;
    display_refresh_model(coherent_start);
    assert(!isfinite(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_flow]));
    assert(goal.value == 36 && goal.target_ms == 62600 && !goal.exit_ms);
    assert(fabs(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction] - .5) < .0001);
    assert(!strcmp(display_bound_text(coherent_start.frame, COFFEE_DISPLAY_FIELD_shot_target,
        mode_text, sizeof(mode_text)), "36 g / 62.6 s"));
    // A late display turn must stop at 100% while the stage is still live.
    g_now = profile_start_us + 63000000;
    display_refresh_model(coherent_start);
    assert(goal.target_ms == 62600);
    assert(coherent_start.frame.value[COFFEE_DISPLAY_FIELD_stage_fraction] == 1.0);
    // Neither a pressure exit nor the safety timeout is a planned duration.
    coffee_profile_stage_t sensor = {};
    sensor.pump = COFFEE_PROFILE_PUMP_PRESSURE;
    sensor.end = 1.5;
    sensor.exit_count = 2;
    sensor.exits[0] = {COFFEE_PROFILE_PRESSURE, 0, COFFEE_PROFILE_ADVANCE, 0, 1.5};
    sensor.exits[1] = coffee_victoria_acquisition_abort;
    auto &active = coherent_start.frame;
    const coffee_brew_request_snapshot_t no_request = {};
    const coffee_brew_loading_t no_loading = {};
    coffee_display_brew_goal(&active, &s_recipes.seed_live().recipe, &no_request, &no_loading, &sensor, 0);
    assert(goal.value == 1.5 && !goal.target_ms && !goal.exit_ms);
    // A scalar recipe starts its extraction clock after observed preinfusion.
    coffee_shot_recipe_t scalar = {};
    scalar.preinfusion_enabled = 1;
    scalar.preinfusion_target_pressure_mbar = 1500;
    scalar.bloom_duration_s = 5;
    scalar.target_time_s = 30;
    scalar.target_output_g = 36;
    active.stage_entries = active.stage_count = 0;
    active.value[COFFEE_DISPLAY_FIELD_profile_pump] = NAN;
    active.value[COFFEE_DISPLAY_FIELD_brewing_time] = NAN;
    active.value[COFFEE_DISPLAY_FIELD_bloom] = 1;
    active.bloom_start_ms = active.pump_start_ms + 1700;
    coffee_display_brew_goal(&active, &scalar, &no_request, &no_loading, nullptr, 0);
    assert(goal.value == 1.5 && goal.exit_ms == 6700);
    char scalar_target[COFFEE_DISPLAY_UI_TEXT_BYTES];
    assert(!strcmp(display_bound_text(active, COFFEE_DISPLAY_FIELD_shot_target,
        scalar_target, sizeof(scalar_target)), "1.5 bar / 6.7 s"));
    active.value[COFFEE_DISPLAY_FIELD_output] = 36;
    active.value[COFFEE_DISPLAY_FIELD_bloom] = 0;
    active.value[COFFEE_DISPLAY_FIELD_preinfusion_time] = 6.8;
    active.value[COFFEE_DISPLAY_FIELD_brewing_time] = 1;
    coffee_display_brew_goal(&active, &scalar, &no_request, &no_loading, nullptr, 0);
    assert(goal.value == 36 && goal.target_ms == 36800);
    assert(!strcmp(display_bound_text(active, COFFEE_DISPLAY_FIELD_shot_target,
        scalar_target, sizeof(scalar_target)), "36 g / 36.8 s"));
    active.value[COFFEE_DISPLAY_FIELD_preinfusion_time] = NAN;
    scalar.preinfusion_enabled = 0;
    coffee_display_brew_goal(&active, &scalar, &no_request, &no_loading, nullptr, 0);
    assert(goal.target_ms == 30000);
    g_now = saved_now;
    s_recipes.seed_status().progress = {};
    s_recipes.seed_selected().recipe = s_recipes.seed_live().recipe = s_recipes.seed_requested().recipe = {};
    s_brew_status = {};
    M5.Speaker.reset();
    s_status = {};
    s_recipes.seed_status().request = {};
    navigation_context = {};
    navigation_context.view = COFFEE_DISPLAY_HISTORY;
    coffee_data_plane_display_context(&navigation_context);
    s_brew_status.brew_path_flushing = 1;
    DisplayRenderState flushing = {};
    coffee_display_model_init(&flushing.model);
    display_refresh_model(flushing);
    assert(flushing.frame.view == COFFEE_DISPLAY_READY);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_flushing] == 1.0);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_ready_page] == 1.0);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_shot_page] == 0.0);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_history] == 0.0);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_result] == 0.0);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_shot_loading] == 0.0);
    assert(!isfinite(flushing.frame.value[COFFEE_DISPLAY_FIELD_display_elapsed]));
    assert(strcmp(display_bound_text(flushing.frame,
        COFFEE_DISPLAY_FIELD_mode_label, mode_text, sizeof(mode_text)),
        "FLUSHING") == 0);
    Sound flush_sounds;
    flush_sounds.sample(flushing.input, flushing.frame.view);
    assert(M5.Speaker.begin_calls == 0 && M5.Speaker.played.empty());
    s_brew_status.brew_path_flushing = 0;
    display_refresh_model(flushing);
    assert(flushing.frame.value[COFFEE_DISPLAY_FIELD_flushing] == 0.0);
    assert(flushing.frame.view == COFFEE_DISPLAY_HISTORY);
    navigation_context = {};
    coffee_data_plane_display_context(&navigation_context);

    using namespace coffee_shot_sounds;
    coffee_capture_record_t record = {};
    record.length = 1;
    record.rx_read_us = g_now + 90000000ULL;
    coffee_data_plane_capture(&record);
    const uint64_t first_activity = coffee_uart_activity_locked();
    assert(first_activity == g_now && record.rx_read_us > g_now);
    assert(!s_telemetry_queue && !coffee_capture_drops_locked());
    record.rx_read_us = 1; // Delayed records from another UART cannot rewind idle time.
    coffee_data_plane_capture(&record);
    assert(coffee_uart_activity_locked() > first_activity && record.rx_read_us == 1);
    const uint64_t last_activity = coffee_uart_activity_locked();
    record.length = 0;
    coffee_data_plane_capture(&record);
    coffee_data_plane_capture(nullptr);
    assert(coffee_uart_activity_locked() == last_activity);
    int queue = 0;
    s_telemetry_queue = &queue;
    record.length = 1;
    record.sequence = 90;
    coffee_data_plane_capture(&record);
    assert(captured.kind == TELEMETRY_INPUT_CAPTURE &&
           captured.value.capture.sequence == 90 && captured.value.capture.rx_read_us == 1);
    const uint64_t delivered = coffee_uart_activity_locked();
    queue_full = true;
    record.sequence = 91;
    coffee_data_plane_capture(&record);
    coffee_data_plane_status_t counters = {};
    coffee_telemetry_snapshot_locked(&counters);
    assert(captured.value.capture.sequence == 90 && counters.telemetry_dropped_records == 1);
    assert(counters.telemetry_queue_high_water == 1 && counters.display_uart_activity_us > delivered);
    assert(counters.display_uart_activity_us == g_now && !activity_locked);
    s_telemetry_queue = nullptr;
    run_case(true);  // The sleeping branch serves the pending request.
    g_advance_to_morning = true;
    run_case(true);  // Daytime wakes the panel even without UART or a touch.
    g_advance_to_morning = false;
    g_wall_time -= 6 * 3600;
    run_case(false); // The unchanged-frame branch serves it without rendering.
    run_case(false, false, true); // New UART activity must not cause idle sleep.
    run_case(false, false, false, true); // Publication after the early clock stays fresh.
    run_case(false, true, false, false, true); // Freshness belongs to the acquired frame.
    run_case(false, true); // A stopped Python publisher gets a visible stale marker.
    run_explicit_wake_case(); // Explicit wake is consumed by the display owner only.
    run_explicit_wake_case(true); // Failed acquisition defers wake until a complete frame.
    run_ota_overlay_capture_case(); // OTA draws and captures without Python/UI activity.
    run_ota_overlay_capture_case(true); // Pending slot followed by an unreadable record.
    assert(M5.Speaker.begin_calls == 0 && M5.Speaker.end_calls == 0);
    assert(M5.Speaker.played.empty()); // Panel sleep/wake leaves machine standby unchanged.
    // The real display loop queues each cue once even with no UI publication.
    g_inject_sound = true;
    g_delay_calls = 0;
    g_fail_first_ota_restore_acquire = false;
    s_status.shot_live = {};
    reset_brew_observation_fixture();
    assert(coffee_data_plane_sound_settings_set(120, false));
    assert(!coffee_data_plane_sound_settings_set(256, true));
    assert(!coffee_data_plane_sound_settings_set(-1, true));
    M5.Speaker.played.clear();
    run_panel();
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start, Cue::PreinfusionEnd,
        Cue::End, Cue::Standby, Cue::Wake, Cue::SteamStart, Cue::SteamEnd,
        Cue::SteamStart, Cue::SteamEnd}));
    assert(M5.Speaker.begin_calls == 1 && M5.Speaker.end_calls == 0);
    assert(M5.Speaker.volume == 120);
    assert(M5.Speaker.configuration.sample_rate == kOutputSampleRate);
    assert(M5.Speaker.configuration.dma_buf_count == kDmaBufferCount);
    assert(M5.Speaker.configuration.dma_buf_len == kDmaBufferLength);
    assert(coffee_data_plane_sound_settings_set(80, false));

    // Exercise the production service's idle grace, release, retry, and
    // begin-failure cleanup through the same fake Speaker API.
    M5.Speaker.reset();
    Sound lifecycle_sounds;
    g_now = 1000000000ULL;
    s_snapshot = {};
    reset_brew_observation_fixture();
    s_recipes.seed_status().request = {};
    s_status = {};
    s_snapshot.sample_rx_us = g_now;
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    publish_brew_observation_fixture(true, true);
    M5.Speaker.setVolume(80);
    lifecycle_sounds.sample();
    assert(M5.Speaker.begin_calls == 0); // Idle observation never starts audio.

    s_recipes.seed_status().request.requested_us = g_now;
    s_recipes.seed_status().request.valid = 1;
    snprintf(s_recipes.seed_status().request.shot_id,
             sizeof(s_recipes.seed_status().request.shot_id), "lifecycle-shot");
    lifecycle_sounds.sample();
    assert(M5.Speaker.played.empty() && M5.Speaker.begin_calls == 0);
    // A hold clears the provisional shot request to run a flush.
    s_recipes.seed_status().request = {};
    lifecycle_sounds.sample();
    assert(M5.Speaker.played.empty() && M5.Speaker.begin_calls == 0);

    s_recipes.seed_status().request.requested_us = g_now - 1000000ULL;
    s_recipes.seed_status().request.admission_us = g_now;
    s_recipes.seed_status().request.valid = 1;
    snprintf(s_recipes.seed_status().request.shot_id,
             sizeof(s_recipes.seed_status().request.shot_id), "lifecycle-shot");
    lifecycle_sounds.sample();
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start}));
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snprintf(s_status.shot_live.shot_id,
             sizeof(s_status.shot_live.shot_id), "lifecycle-shot");
    s_status.shot_live.start_monotonic_us = g_now - 500000ULL;
    lifecycle_sounds.sample();
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start}));
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_SHOT;
    lifecycle_sounds.sample();
    assert(lifecycle_sounds.active && M5.Speaker.running && M5.Speaker.playing);
    assert(M5.Speaker.begin_calls == 1);
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start}));

    lifecycle_sounds.sample();
    assert(M5.Speaker.end_calls == 0); // Active playback is retained.
    M5.Speaker.playing = false;
    lifecycle_sounds.sample();
    assert(M5.Speaker.end_calls == 0);
    lifecycle_sounds.sample();
    assert(lifecycle_sounds.active && M5.Speaker.end_calls == 0); // Catch-up pass cannot truncate DMA.
    g_now += 200000;
    lifecycle_sounds.sample();
    assert(!lifecycle_sounds.active && !M5.Speaker.running && M5.Speaker.end_calls == 1);
    lifecycle_sounds.sample();
    assert(M5.Speaker.end_calls == 1); // Inactive service does not end twice.

    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_OFF;
    lifecycle_sounds.sample();
    assert(lifecycle_sounds.active && M5.Speaker.begin_calls == 2);
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start, Cue::Standby}));
    M5.Speaker.playing = false;
    lifecycle_sounds.sample();
    g_now += 200000;
    lifecycle_sounds.sample();
    assert(!lifecycle_sounds.active && M5.Speaker.end_calls == 2);

    M5.Speaker.begin_succeeds = false;
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    lifecycle_sounds.sample();
    assert(!lifecycle_sounds.active && !M5.Speaker.running && M5.Speaker.end_calls == 3);
    assert(M5.Speaker.begin_calls == 3);
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start, Cue::Standby}));

    // Steam uses the published mode even without shot admission. Startup in
    // steam, unknown state, assumed-brew resets and stale gaps rebaseline.
    M5.Speaker.reset();
    Sound steam_shots;
    s_recipes.seed_status().request = {};
    publish_brew_observation_fixture(true, false);
    s_snapshot.steam_mode_known = true;
    s_snapshot.steam_mode = true;
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE;
    auto observe_mode = [&]() {
        steam_shots.sample();
    };
    observe_mode();
    assert(M5.Speaker.played.empty()); // Startup in steam is a silent baseline.
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW;
    s_snapshot.steam_mode = false;
    observe_mode();
    assert(M5.Speaker.played.empty()); // Transport reset is not steam finish.
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE;
    s_snapshot.steam_mode = true;
    observe_mode();
    observe_mode();
    assert((M5.Speaker.played == std::vector<Cue>{Cue::SteamStart}));
    s_snapshot.steam_mode_known = false;
    s_snapshot.steam_mode = false;
    observe_mode();
    s_snapshot.steam_mode_known = true;
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_UNKNOWN;
    observe_mode();
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE;
    observe_mode();
    assert((M5.Speaker.played == std::vector<Cue>{Cue::SteamStart}));
    s_snapshot.steam_mode = true;
    observe_mode();
    s_snapshot.sample_rx_us = g_now - 5000001ULL;
    observe_mode();
    s_snapshot.sample_rx_us = g_now;
    observe_mode();
    assert((M5.Speaker.played == std::vector<Cue>{Cue::SteamStart,
        Cue::SteamStart, Cue::Standby, Cue::Wake}));
    s_snapshot.steam_mode = false;
    s_snapshot.steam_mode_source = COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT;
    observe_mode();
    assert(M5.Speaker.played.back() == Cue::SteamEnd);

    // Mute and volume changes are observed by this same display owner. Cues
    // encountered while muted advance their observers and are never replayed.
    M5.Speaker.reset();
    Sound mute_shots;
    assert(coffee_data_plane_sound_settings_set(80, false));
    s_snapshot = {};
    reset_brew_observation_fixture();
    s_recipes.seed_status().request = {};
    s_status = {};
    s_snapshot.sample_rx_us = g_now;
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    publish_brew_observation_fixture(true, true);
    M5.Speaker.setVolume(80);
    mute_shots.sample();
    s_recipes.seed_status().request.requested_us = g_now;
    s_recipes.seed_status().request.valid = 1;
    s_recipes.seed_status().request.admission_us = g_now;
    snprintf(s_recipes.seed_status().request.shot_id,
             sizeof(s_recipes.seed_status().request.shot_id), "mute-shot");
    mute_shots.sample();
    assert(mute_shots.active && M5.Speaker.playing);
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start}));
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    snprintf(s_status.shot_live.shot_id,
             sizeof(s_status.shot_live.shot_id), "mute-shot");
    s_status.shot_live.start_monotonic_us = g_now;
    mute_shots.sample();
    assert(mute_shots.active && M5.Speaker.playing);
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start}));

    assert(coffee_data_plane_sound_settings_set(120, false));
    mute_shots.sample();
    assert(M5.Speaker.volume == 120 && M5.Speaker.playing &&
           mute_shots.active);
    assert(coffee_data_plane_sound_settings_set(120, true));
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_OFF;
    mute_shots.sample();
    assert(!mute_shots.active && !M5.Speaker.running &&
           M5.Speaker.end_calls == 1);
    assert((M5.Speaker.played == std::vector<Cue>{Cue::Start}));
    assert(coffee_data_plane_sound_settings_set(120, false));
    mute_shots.sample();
    assert(!mute_shots.active && M5.Speaker.begin_calls == 1 &&
           M5.Speaker.played.size() == 1);
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    mute_shots.sample();
    assert(mute_shots.active && M5.Speaker.played.back() == Cue::Wake &&
           M5.Speaker.volume == 120);

    assert(coffee_data_plane_sound_settings_set(0, false));
    mute_shots.sample();
    assert(!mute_shots.active && !M5.Speaker.running &&
           M5.Speaker.volume == 0 && M5.Speaker.end_calls == 2);
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_OFF;
    mute_shots.sample();
    assert(!mute_shots.active && M5.Speaker.begin_calls == 2 &&
           M5.Speaker.played.size() == 2);
    assert(coffee_data_plane_sound_settings_set(100, false));
    mute_shots.sample();
    assert(!mute_shots.active && M5.Speaker.volume == 100 &&
           M5.Speaker.begin_calls == 2 && M5.Speaker.played.size() == 2);
    return 0;
}
''')
        with tempfile.TemporaryDirectory(prefix="coffee-display-loop-") as temp:
            path = Path(temp) / "display_loop.cpp"
            binary = Path(temp) / "display_loop"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run(
                [compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(CORE), "-I", str(ROOT / "tools/native_transport"),
                 str(path), *rust_link_args(feature="screen-host", discard_unused=True), "-o", str(binary)],
                text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_wrapper_rejects_stale_runtime_bools_and_bad_driver_identity(self):
        driver = DisplayDriver()
        native = NativeTransport({}, "revision", RUNTIME_ID, driver)
        request = native.display_capture_request(CAPTURE_ID, RUNTIME_ID)
        self.assertEqual((request["capture_id"], request["runtime_id"],
                          request["state"]), (CAPTURE_ID, RUNTIME_ID, "pending"))
        status = native.display_capture_status(CAPTURE_ID, RUNTIME_ID)
        self.assertEqual(status["runtime_id"], RUNTIME_ID)
        page = native.display_capture_read(CAPTURE_ID, RUNTIME_ID, 0, 3)
        self.assertEqual((page["offset"], page["length"], page["bytes"]),
                         (0, 3, b"xxx"))
        native.display_capture_release(CAPTURE_ID, RUNTIME_ID)
        self.assertEqual([call[0] for call in driver.calls],
                         ["request", "status", "read", "release"])
        for offset, length in ((True, 1), (0, True), (DISPLAY_CAPTURE_BYTES, 1),
                               (0, 4097)):
            with self.subTest(offset=offset, length=length), \
                    self.assertRaises(NativeTransportError):
                native.display_capture_read(CAPTURE_ID, RUNTIME_ID, offset, length)
        with self.assertRaises(NativeTransportError) as caught:
            native.display_capture_status(CAPTURE_ID, "stale-runtime")
        self.assertEqual(caught.exception.code, "stale_runtime")
        with self.assertRaises(NativeTransportError) as caught:
            native.display_capture_status(CAPTURE_ID.upper(), RUNTIME_ID)
        self.assertEqual(caught.exception.code, "invalid_display_capture_id")
        driver.display_capture_status = lambda *_args: {"result_error": "capture_id_mismatch"}
        with self.assertRaises(NativeTransportError) as caught:
            native.display_capture_status(CAPTURE_ID, RUNTIME_ID)
        self.assertEqual(caught.exception.code, "display_capture_id_mismatch")

    def test_workspace_display_area_describes_capture_and_explicit_wake(self):
        driver = DisplayDriver()
        native = NativeTransport({}, "revision", RUNTIME_ID, driver)
        workspace = Workspace.__new__(Workspace)
        workspace.workspace_id = "controller"
        workspace.runtime_id = RUNTIME_ID
        workspace.native = native
        workspace.profile = {}
        workspace.profile_revision = "revision"
        workspace.limits = {}
        framework = workspace._build_framework()
        display = framework.area("display")
        description = display.describe()
        self.assertEqual({item["name"] for item in description["operations"]},
                         {"ui_wake", "request", "status", "read", "release"})
        self.assertTrue(any("last pushed framebuffer" in item
                            for item in description["constraints"]))
        wake = display.ui_wake(RUNTIME_ID, 5)
        self.assertEqual(wake["wake_requested"], True)
        self.assertEqual(wake["seconds"], 5)
        display.request(CAPTURE_ID, RUNTIME_ID)
        display.status(CAPTURE_ID, RUNTIME_ID)
        display.read(CAPTURE_ID, RUNTIME_ID, 0, 3)
        display.release(CAPTURE_ID, RUNTIME_ID)
        self.assertEqual([call[0] for call in driver.calls],
                         ["wake", "request", "status", "read", "release"])

    def test_capture_metadata_accepts_portrait_and_checks_immutable_geometry(self):
        portrait = frame_metadata(CAPTURE_ID, RUNTIME_ID)
        portrait.update(rotation=0, width=240, height=320,
            stride_bytes=720, byte_count=240 * 320 * 3,
            display_geometry_generation=12)
        metadata = _metadata(portrait, CAPTURE_ID, RUNTIME_ID)
        self.assertEqual((metadata["rotation"], metadata["width"],
            metadata["height"], metadata["stride_bytes"],
            metadata["display_geometry_generation"]),
            (0, 240, 320, 720, 12))
        legacy = dict(portrait)
        legacy.pop("rotation")
        legacy.pop("display_geometry_generation")
        compatible = _metadata(legacy, CAPTURE_ID, RUNTIME_ID)
        self.assertIsNone(compatible["rotation"])
        self.assertIsNone(compatible["display_geometry_generation"])
        invalid = dict(portrait, width=320)
        with self.assertRaises(ScreenshotError):
            _metadata(invalid, CAPTURE_ID, RUNTIME_ID)

    def test_workspace_display_area_discovers_rotation_state_and_request(self):
        driver = DisplayDriver()
        native = NativeTransport({}, "revision", RUNTIME_ID, driver)
        calls = []
        manager = SimpleNamespace(
            display_rotation_status=lambda: {"rotation": 1, "revision": 0},
            display_rotation_request=lambda *args: calls.append(args) or {
                "request_id": args[0], "rotation": args[1], "state": "queued"},
            status=lambda: {}, source=lambda *args: {},
            replace_begin=lambda *args: {}, replace_write=lambda *args: {},
            edit_status=lambda *args: {}, replace_preview=lambda *args: {},
            replace_commit=lambda *args: {}, replace_abort=lambda *args: {},
            reset=lambda *args: {})
        workspace = Workspace.__new__(Workspace)
        workspace.workspace_id = "controller"
        workspace.runtime_id = RUNTIME_ID
        workspace.native = native
        workspace.profile = {}
        workspace.profile_revision = "revision"
        workspace.limits = {}
        workspace.display_ui = manager
        workspace.preferences = manager
        display = workspace._build_framework().area("display")
        operations = {item["name"] for item in display.describe()["operations"]}
        self.assertIn("rotation_status", operations)
        self.assertIn("rotation_request", operations)
        self.assertEqual(display.rotation_status(), {"rotation": 1, "revision": 0})
        self.assertEqual(display.rotation_request("rotate-2", 3, 0, RUNTIME_ID),
            {"request_id": "rotate-2", "rotation": 3, "state": "queued"})
        self.assertEqual(calls, [("rotate-2", 3, 0, RUNTIME_ID)])

    def test_workspace_display_area_uses_preferences_without_temperature_service(self):
        native = NativeTransport({}, "revision", RUNTIME_ID, DisplayDriver())
        calls = []
        service = SimpleNamespace(
            display_rotation_status=lambda: {"runtime_id": RUNTIME_ID,
                "rotation": 1, "revision": 2, "state": "valid"},
            display_rotation_request=lambda *args: calls.append(args) or {
                "request_id": args[0], "rotation": args[1], "state": "queued"})
        workspace = Workspace.__new__(Workspace)
        workspace.workspace_id = "controller"
        workspace.runtime_id = RUNTIME_ID
        workspace.native = native
        workspace.profile = {}
        workspace.profile_revision = "revision"
        workspace.limits = {}
        workspace.display_ui = None
        workspace.preferences = service
        display = workspace._build_framework().area("display")
        operations = {item["name"] for item in display.describe()["operations"]}
        self.assertIn("rotation_status", operations)
        self.assertIn("rotation_request", operations)
        self.assertEqual(display.rotation_status()["rotation"], 1)
        self.assertEqual(display.rotation_request("rotate-fallback", 0, 2,
            RUNTIME_ID), {"request_id": "rotate-fallback", "rotation": 0,
            "state": "queued"})
        self.assertEqual(calls, [("rotate-fallback", 0, 2, RUNTIME_ID)])


def frame_metadata(capture_id, runtime_id, state="ready"):
    return _frame_metadata(capture_id, runtime_id, state, 1)


def _frame_metadata(capture_id, runtime_id, state, rotation):
    width, height = ((240, 320) if rotation % 2 == 0 else (320, 240))
    return {"capture_id": capture_id, "runtime_id": runtime_id,
            "state": state, "width": width, "height": height,
            "rotation": rotation, "display_geometry_generation": 3,
            "pixel_format": "rgb888", "stride_bytes": width * 3,
            "byte_count": width * height * 3, "presented_generation": 77,
            "presented_at_us": 123456, "captured_at_us": 123999,
            "display_awake": False, "error": None}


class ScreenshotConnection:
    """In-memory controller fixture; never used as hardware evidence."""

    def __init__(self, unknown_submission=False, fail_second_read=False,
                 fail_release=False, status_failure=False, rotation=1):
        self.live_frame = bytes((index * 17 + index // 3) & 255
                                for index in range(BYTE_COUNT))
        self.snapshot = None
        self.capture_id = None
        self.runtime_id = None
        self.calls = []
        self.unknown_submission = unknown_submission
        self.fail_second_read = fail_second_read
        self.fail_release = fail_release
        self.status_failure = status_failure
        self.rotation = rotation
        self.range_count = 0

    def request(self, method, path, payload=None):
        self.calls.append((method, path, payload))
        if method == "POST" and path == CAPTURE_PATH:
            if self.unknown_submission:
                raise WorkspaceConnectionError("socket closed after submission",
                                               code="connection_failed")
            self.capture_id = payload["capture_id"]
            self.runtime_id = payload["expected_runtime"]
            self.snapshot = self.live_frame
            return _frame_metadata(self.capture_id, self.runtime_id, "pending",
                                   self.rotation)
        if method == "GET" and path.startswith(CAPTURE_PATH + "/") and "/range?" not in path:
            if self.status_failure:
                raise WorkspaceConnectionError("status disconnected",
                                               code="connection_failed")
            self.live_frame = b"\xee" * BYTE_COUNT
            return _frame_metadata(self.capture_id, self.runtime_id, "ready",
                                   self.rotation)
        if method == "GET" and "/range?" in path:
            parts = urlsplit(path)
            capture_id = parts.path.split("/")[-2]
            query = parse_qs(parts.query)
            offset = int(query["offset"][0])
            length = int(query["length"][0])
            self.range_count += 1
            metadata = _frame_metadata(capture_id,
                query["expected_runtime"][0], "ready", self.rotation)
            if self.fail_second_read and self.range_count == 2:
                metadata["capture_id"] = "f" * 32
            block = self.snapshot[offset:offset + length]
            return dict(metadata, offset=offset, length=length,
                        data_base64=base64.b64encode(block).decode("ascii"))
        if method == "POST" and path.endswith("/release"):
            if self.fail_release:
                raise WorkspaceConnectionError("slot release disconnected",
                                               code="connection_failed")
            return {"capture_id": self.capture_id, "released": True}
        raise AssertionError("unexpected screenshot operation %s %s" % (method, path))


class NetworkDisplayDriver:
    def __init__(self):
        self.frame = bytes((index * 31 + index // 5 + 7) & 255
                           for index in range(BYTE_COUNT))
        self.capture_id = None
        self.runtime_id = None
        self.calls = []

    def display_capture_request(self, capture_id, expected_runtime):
        self.calls.append("request")
        self.capture_id, self.runtime_id = capture_id, expected_runtime
        return frame_metadata(capture_id, expected_runtime, "pending")

    def display_capture_status(self, capture_id, expected_runtime):
        self.calls.append("status")
        return frame_metadata(capture_id, expected_runtime)

    def display_capture_read(self, capture_id, expected_runtime, offset, length):
        self.calls.append("read")
        return dict(frame_metadata(capture_id, expected_runtime),
                    offset=offset, length=length,
                    bytes=self.frame[offset:offset + length])

    def display_capture_release(self, capture_id, expected_runtime):
        self.calls.append("release")
        return {"capture_id": capture_id, "released": True}


class _HTTPWriter:
    def __init__(self):
        self.output = bytearray()

    def write(self, value):
        self.output.extend(value)

    async def drain(self):
        return None

    def close(self):
        return None

    async def wait_closed(self):
        return None


class _HTTPBody:
    def __init__(self, body):
        self.body = body

    async def readexactly(self, count):
        if count != len(self.body):
            raise OSError("unexpected request body length")
        return self.body


class _NativeDisplayHTTPIntegrationTests(unittest.TestCase):
    def _boot_native(self, display_driver):
        # Exercise the actual boot wiring with the native module injected.
        tree = ast.parse((ROOT / "firmware/main.py").read_text())
        load_identity = next(node for node in tree.body
                             if isinstance(node, ast.FunctionDef) and
                             node.name == "_load_identity")
        wake_asyncio_main_task = next(node for node in tree.body
                                      if isinstance(node, ast.FunctionDef) and
                                      node.name == "_wake_asyncio_main_task")
        control_stack_size = next(node for node in tree.body
                                  if isinstance(node, ast.Assign) and
                                  any(isinstance(target, ast.Name) and
                                      target.id == "CONTROL_WORKER_STACK_BYTES"
                                      for target in node.targets))
        native_module = SimpleNamespace(
            data_start=lambda *_: {}, data_status=lambda: {}, snapshot=lambda: {},
            panic_context=lambda *_: None,
            control_owner_wake=lambda *_: None, asyncio_wake_main_task=lambda: None)
        # This HTTP/display witness takes snapshots only; it does not exercise
        # filtered subscription decoding, which has a separate native C test.
        for name in ("protocol_validate_frame", "protocol_decode_frame",
                     "protocol_decode_signal", "protocol_encode_signal",
                     "protocol_repair_frame", "protocol_make_frame"):
            setattr(native_module, name, getattr(NATIVE_PROTOCOL, name))
        machine_frame = bytes((0x80, 0, 0, 0, 0))
        machine_records = [{"sequence": 1, "frame_id": 1, "kind": "frame",
            "direction": "lcc_to_gicar", "action": "pass", "rx_us": 100,
            "original": machine_frame, "output": machine_frame,
            "output_length": len(machine_frame), "owner_ids": []}]

        def control_service(_session_id, request_id, _payload):
            return {"state": "accepted", "request_id": request_id,
                    "generation": 1, "control_result": 0,
                    "duplicate": False}

        def machine_events(after_sequence, limit):
            records = [dict(record) for record in machine_records
                       if record["sequence"] > after_sequence][:limit]
            return {"newest_sequence": 1, "lost": 0, "records": records}

        native_module.control_service = control_service
        native_module.machine_events = machine_events
        native_module.display_rotation_initialize = lambda _rotation: True
        native_module.display_rotation_request = lambda _rotation: True
        native_module.set_target_profile = lambda _temperature: True
        native_module.set_steam_target_profile = lambda _temperature: True
        native_module.display_model = lambda: {
            "view": "ready", "recipe_name": "test", "values": {},
            "monotonic_us": 1000,
        }
        native_module.display_context = lambda *_args: True
        native_module.touch_events = lambda after, _limit: {
            "newest_sequence": after, "lost": 0, "records": []}
        for name in ("display_capture_request", "display_capture_status",
                     "display_capture_read", "display_capture_release"):
            setattr(native_module, name, getattr(display_driver, name))

        class ThreadSafeFlagStub:
            def set(self):
                return None

            async def wait(self):
                return None

        class DisplayUIRuntimeStub:
            def __init__(self, *_args, **kwargs):
                self.started = False
                self.snapshot_provider = kwargs.get("snapshot_provider")
                self.rotation_settings = kwargs.get("rotation_settings")

            def start(self):
                self.started = True

            def status(self):
                return {"available": True}

        namespace = {
            "PROFILE_PATH": "unused", "MAX_PROFILE_BYTES": 4096,
            "_read_small_file": lambda *args: b"{}",
            "decode_profile": lambda raw: {},
            "profile_revision": lambda raw: "revision",
            "machine": SimpleNamespace(unique_id=lambda: b"\x80\x45\x6b"),
            "os": SimpleNamespace(urandom=lambda length: b"\x11" * length),
            "time": SimpleNamespace(ticks_ms=lambda: 42),
            "asyncio": SimpleNamespace(ThreadSafeFlag=ThreadSafeFlagStub),
            "ubinascii": binascii,
            "boot_log": lambda *args, **kwargs: None,
            "NativeTransport": NativeTransport,
            "ScaleService": lambda *args, **kwargs: SimpleNamespace(),
            "ControlService": ControlService,
            "BrewTemperatureService": BrewTemperatureService,
            "BrewTemperatureUI": BrewTemperatureUI,
            "TaskView": TaskView,
            "WakeService": lambda *_args: SimpleNamespace(
                start=lambda: None, status=lambda: {"configured": False},
                request=lambda *_args: {"state": "queued"}),
            "network": SimpleNamespace(STA_IF=0, WLAN=lambda interface:
                                       SimpleNamespace(active=lambda value: None)),
            "Workspace": lambda *args, **kwargs: SimpleNamespace(
                start=lambda: None, **kwargs),
            "_state_snapshot": lambda: {},
            "_initialize_machine_power_service": lambda: None,
            "_network_state": lambda: {"connected": False, "rssi": None},
            "_monotonic_us": lambda: 1000,
            "ResourceHistorySampler": ResourceHistorySampler,
            "_ticks_diff": lambda later, earlier: later - earlier,
        }

        def display_snapshot():
            value = namespace["_MACHINE_DATA"].snapshot()
            service = namespace.get("_BREW_TEMP")
            ui = namespace.get("_BREW_TEMP_UI")
            if service is not None:
                value["brew_temperature"] = service.status()
            if ui is not None:
                value["brew_temperature_ui"] = ui.snapshot()
            return value

        namespace["_display_snapshot"] = display_snapshot
        modules = {
            "coffee_uart": native_module,
            "display_ui_runtime": SimpleNamespace(
                DisplayUIRuntime=DisplayUIRuntimeStub),
            "coffee_release": SimpleNamespace(release_id=lambda: "a" * 64,
                                               version=lambda: "20261016225351"),
            "coffee_secrets": SimpleNamespace(SSID="", WIFI_PASSWORD=""),
            "workspace_secrets": SimpleNamespace(TOKEN="b" * 64),
        }
        with mock.patch.dict(sys.modules, modules):
            exec(compile(ast.Module(body=[control_stack_size,
                                         wake_asyncio_main_task, load_identity],
                                    type_ignores=[]),
                         "firmware/main.py", "exec"), namespace)
            namespace["_load_identity"]()
        return namespace

    def test_authenticated_discovery_capture_and_png_export_compose(self):
        token = "display-integration-token"
        driver = NetworkDisplayDriver()
        boot = self._boot_native(driver)
        self.assertEqual(boot["_RESOURCE_BOOT_ID"], "11" * 16)
        native = boot["_TRANSPORT"]
        machine_data = boot["_MACHINE_DATA"]
        self.assertIs(machine_data, boot["_CONTROL"].machine_data)
        self.assertIs(boot["_WORKSPACE"].preferences,
                      boot["_PREFERENCES"])
        self.assertIs(boot["_DISPLAY_UI"].rotation_settings,
                      boot["_PREFERENCES"])
        self.assertTrue(callable(boot["_DISPLAY_UI"].snapshot_provider))
        live_snapshot = boot["_DISPLAY_UI"].snapshot_provider()
        self.assertEqual(live_snapshot["to_gicar"]["frame_id"], 1)
        runtime_id = native.runtime_id
        area = PublishedArea("display", "Rendered display",
                             "Last presented frame.", operations={
            "request": {"signature": "(capture_id, expected_runtime)",
                        "summary": "Queue a capture.",
                        "callable": native.display_capture_request}})
        framework = WorkspaceFramework(
            "controller", runtime_id, {"name": "Python"}, {}, [area])
        workspace = SimpleNamespace(
            workspace_id="controller", runtime_id=runtime_id, limits={},
            framework=framework, status=lambda: {"state": "ready"})

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_args):
                return

            def do_GET(self):
                self.dispatch()

            def do_POST(self):
                self.dispatch()

            def dispatch(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length) if length else b""
                request = SimpleNamespace(
                    method=self.command, path=self.path,
                    headers={key.lower(): value for key, value in self.headers.items()})
                writer = _HTTPWriter()
                asyncio.run(connection_module._application(
                    request, _HTTPBody(body), writer, token, native,
                    lambda: {"network": {"connected": True}}, workspace))
                head, response_body = bytes(writer.output).split(b"\r\n\r\n", 1)
                status = int(head.split(b"\r\n", 1)[0].split()[1])
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(response_body)))
                self.end_headers()
                self.wfile.write(response_body)

        from firmware import connection as connection_module
        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        config = {"host": "127.0.0.1", "port": server.server_address[1],
                  "token": token}
        try:
            with tempfile.TemporaryDirectory(prefix="coffee-display-http-") as temp:
                output = Path(temp) / "display.png"
                with WorkspaceConnection(config, timeout=2) as connection:
                    discovery = connection.hello
                    self.assertTrue(discovery["display_capture"]["authenticated"])
                    self.assertIn("display", discovery["framework"]["area_names"])
                    export_screenshot(connection, discovery["runtime_id"], output,
                                      capture_id=CAPTURE_ID)
                dimensions, pixels = decode_png(output)
                self.assertEqual(dimensions, (WIDTH, HEIGHT))
                self.assertEqual(pixels, driver.frame)
            self.assertEqual(driver.calls[0], "request")
            self.assertEqual(driver.calls[-1], "release")
            self.assertEqual(driver.calls.count("read"),
                             (BYTE_COUNT + 4095) // 4096)
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)


def decode_png(path):
    content = Path(path).read_bytes()
    if not content.startswith(b"\x89PNG\r\n\x1a\n"):
        raise AssertionError("missing PNG signature")
    offset = 8
    idat = bytearray()
    dimensions = None
    while offset < len(content):
        length = struct.unpack(">I", content[offset:offset + 4])[0]
        kind = content[offset + 4:offset + 8]
        data = content[offset + 8:offset + 8 + length]
        checksum = struct.unpack(">I", content[offset + 8 + length:offset + 12 + length])[0]
        expected = zlib.crc32(kind)
        expected = zlib.crc32(data, expected) & 0xffffffff
        if checksum != expected:
            raise AssertionError("invalid PNG CRC")
        if kind == b"IHDR":
            dimensions = struct.unpack(">IIBBBBB", data)
        elif kind == b"IDAT":
            idat.extend(data)
        elif kind == b"IEND":
            break
        offset += 12 + length
    width, height, depth, color_type, compression, filtering, interlace = dimensions
    if (depth, color_type, compression, filtering, interlace) != (8, 2, 0, 0, 0):
        raise AssertionError("unexpected PNG format")
    raw = zlib.decompress(idat)
    stride = width * 3
    pixels = bytearray()
    for row in range(height):
        start = row * (stride + 1)
        if raw[start] != 0:
            raise AssertionError("unexpected PNG scanline filter")
        pixels.extend(raw[start + 1:start + 1 + stride])
    return (width, height), bytes(pixels)


class ScreenshotExporterTests(unittest.TestCase):
    def test_export_is_exact_rgb_png_and_all_chunks_use_frozen_frame(self):
        connection = ScreenshotConnection()
        original = connection.live_frame
        with tempfile.TemporaryDirectory(prefix="coffee-display-png-") as temp:
            output = Path(temp) / "capture.png"
            metadata = export_screenshot(connection, RUNTIME_ID, output,
                                         capture_id=CAPTURE_ID)
            dimensions, pixels = decode_png(output)
            self.assertEqual(dimensions, (WIDTH, HEIGHT))
            self.assertEqual(pixels, original)
            self.assertEqual(metadata["presented_generation"], 77)
            self.assertFalse(metadata["display_awake"])
            self.assertEqual(connection.range_count,
                             (BYTE_COUNT + 4095) // 4096)
            self.assertEqual(connection.live_frame, b"\xee" * BYTE_COUNT)
            self.assertEqual(sum(method == "POST" and path == CAPTURE_PATH
                                 for method, path, _ in connection.calls), 1)
            self.assertEqual(connection.calls[-1][0], "POST")
            self.assertTrue(connection.calls[-1][1].endswith("/release"))

    def test_export_uses_the_captured_portrait_geometry_and_generation(self):
        connection = ScreenshotConnection(rotation=0)
        original = connection.live_frame
        with tempfile.TemporaryDirectory(prefix="coffee-display-portrait-png-") as temp:
            output = Path(temp) / "portrait.png"
            metadata = export_screenshot(connection, RUNTIME_ID, output,
                                         capture_id=CAPTURE_ID)
            dimensions, pixels = decode_png(output)
            self.assertEqual(dimensions, (240, 320))
            self.assertEqual(pixels, original)
            self.assertEqual(metadata["rotation"], 0)
            self.assertEqual(metadata["display_geometry_generation"], 3)

    def test_unknown_submission_keeps_recovery_identity_without_replay_or_release(self):
        connection = ScreenshotConnection(unknown_submission=True)
        with tempfile.TemporaryDirectory(prefix="coffee-display-unknown-") as temp:
            with self.assertRaises(ScreenshotError) as caught:
                export_screenshot(connection, RUNTIME_ID, Path(temp) / "capture.png",
                                  capture_id=CAPTURE_ID)
            self.assertEqual(caught.exception.code, "unknown_outcome")
            self.assertEqual(caught.exception.capture_id, CAPTURE_ID)
            self.assertEqual(caught.exception.runtime_id, RUNTIME_ID)
            self.assertFalse(caught.exception.acknowledged)
            self.assertEqual(len(connection.calls), 1)
            self.assertEqual(connection.calls[0][0:2], ("POST", CAPTURE_PATH))

    def test_post_ack_status_failure_reports_successful_cleanup_without_stale_recovery(self):
        connection = ScreenshotConnection(status_failure=True)
        with tempfile.TemporaryDirectory(prefix="coffee-display-status-failure-") as temp:
            with self.assertRaises(ScreenshotError) as caught:
                export_screenshot(connection, RUNTIME_ID, Path(temp) / "capture.png",
                                  capture_id=CAPTURE_ID)
            error = caught.exception
            self.assertEqual(error.code, "capture_status_failed")
            self.assertTrue(error.acknowledged)
            self.assertTrue(error.slot_released)
            self.assertEqual((error.capture_id, error.runtime_id),
                             (CAPTURE_ID, RUNTIME_ID))
            self.assertIn("capture slot was released during cleanup", str(error))
            self.assertNotIn("inspect capture_id", str(error))
            self.assertEqual(sum(method == "POST" and path == CAPTURE_PATH
                                 for method, path, _ in connection.calls), 1)
            self.assertTrue(connection.calls[-1][1].endswith("/release"))

    def test_bad_chunk_does_not_write_partial_png_and_preserves_primary_failure(self):
        connection = ScreenshotConnection(fail_second_read=True, fail_release=True)
        with tempfile.TemporaryDirectory(prefix="coffee-display-invalid-") as temp:
            output = Path(temp) / "capture.png"
            with self.assertRaises(ScreenshotError) as caught:
                export_screenshot(connection, RUNTIME_ID, output,
                                  capture_id=CAPTURE_ID)
            self.assertEqual(caught.exception.code, "invalid_response")
            self.assertFalse(caught.exception.slot_released)
            self.assertEqual((caught.exception.capture_id,
                              caught.exception.runtime_id), (CAPTURE_ID, RUNTIME_ID))
            self.assertIn("cleanup release was not confirmed", str(caught.exception))
            self.assertFalse(output.exists())
            self.assertTrue(connection.calls[-1][1].endswith("/release"))


if __name__ == "__main__":
    unittest.main()
