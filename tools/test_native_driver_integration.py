"""Exercise the production coffee_uart adapter through its workspace consumers."""

import ast
import json
from firmware import flow_learning
from tools.test_flow_learning import summary as flow_summary
from pathlib import Path
import shutil
import subprocess
import threading
import tempfile
import time
import unittest
from tools.native_source import read_native_source
from unittest import mock

from firmware.coffee_control import (ControlError, ControlService,
    default_target_flow_learning_state)
from firmware.brew_temperature import (BrewTemperatureService,
                                       BrewTemperatureError,
                                       BrewTemperatureStorageError,
                                       DEFAULT_TARGET_FLOW_SETTINGS,
                                       GRAPH_MASK_KEY, NVSConfigStorage)
from firmware.native_transport import NativeTransport, NativeTransportError
from firmware.shot_output import OutputStopPolicy
from firmware.workspace import Workspace


ROOT = Path(__file__).resolve().parents[1]


class MemoryNVS:
    def __init__(self, state):
        self.state = state

    def get_i32(self, key):
        value = self.state.get(key)
        if isinstance(value, int) and not isinstance(value, bool):
            return value
        raise OSError("NVS key is absent or has another type")

    def get_blob(self, key, buffer):
        value = self.state.get(key)
        if not isinstance(value, bytes) or len(value) > len(buffer):
            raise OSError("NVS blob is absent or invalid")
        buffer[:len(value)] = value
        return len(value)

    def set_blob(self, key, value):
        self.state[key] = bytes(value)
        if key == "stop_cfg_blob":
            self.state["stop_write_count"] = \
                self.state.get("stop_write_count", 0) + 1

    def set_i32(self, key, value):
        self.state[key] = int(value)

    def commit(self):
        return None


class TargetFlowMemoryNVS(MemoryNVS):
    """Model the pinned MicroPython NVS wrapper's ESP-IDF error values."""
    def get_i32(self, key):
        if key not in self.state:
            raise OSError(-0x1102, "ESP_ERR_NVS_NOT_FOUND")
        value = self.state[key]
        if not isinstance(value, int) or isinstance(value, bool):
            raise OSError(-0x1103, "ESP_ERR_NVS_TYPE_MISMATCH")
        return value

    def get_blob(self, key, buffer):
        if key not in self.state:
            raise OSError(-0x1102, "ESP_ERR_NVS_NOT_FOUND")
        value = self.state[key]
        if not isinstance(value, bytes):
            raise OSError(-0x1103, "ESP_ERR_NVS_TYPE_MISMATCH")
        if len(value) > len(buffer):
            raise OSError(-0x110c, "ESP_ERR_NVS_INVALID_LENGTH")
        buffer[:len(value)] = value
        return len(value)


def production_native_driver_builder():
    """Load the board-independent adapter function from firmware/main.py."""
    source = (ROOT / "firmware" / "main.py").read_text(encoding="utf-8")
    tree = ast.parse(source, filename="firmware/main.py")
    function = next(node for node in tree.body
                    if isinstance(node, ast.FunctionDef) and
                    node.name == "_native_driver")
    module = ast.Module(body=[function], type_ignores=[])
    namespace = {}
    exec(compile(module, "firmware/main.py", "exec"), namespace)
    return namespace["_native_driver"]


def stop_input_projection(target_g=40.0, **overrides):
    projection = {
        "run_generation": 3, "lifecycle_epoch": 5,
        "publication_generation": 9, "telemetry_gap_generation": 2,
        "admission_us": 900000, "read_us": 1000000, "ready": True,
        "gicar_known": True, "steam_mode_known": True,
        "steam_mode": False, "lcc_known": True, "timer_known": True,
        "timer_state": 3, "brew_button": False,
        "steam_button": False, "steam_button_rx_us": 998000,
        "hot_water_button": False, "hot_water_button_rx_us": 998000,
        "shot_completed_sequence": 0,
        "brew_button_rx_us": 999000, "brew_rise_rx_us": 0,
        "last_gicar_rx_us": 998000, "last_lcc_rx_us": 997000,
        "shot_phase": 1, "shot_id": "pinoro-shot",
        "shot_start_us": 950000, "shot_scale_eligible": True,
        "shot_has_delta": True, "shot_delta_cg": 3999,
        "shot_scale_quality_flags": 0, "target_valid": True,
        "shot_completed_sequence": 0,
        "shot_recipe_identity_hash": 0x12345678,
        "shot_recipe_revision": 1,
        "target_output_g": target_g, "scale_sample_valid": True,
        "scale_address_type": 1, "scale_address": bytes.fromhex(
            "655443322110"), "scale_generation": 1,
        "scale_sequence": 7, "scale_received_us": 999500,
    }
    if "now_us" in overrides:
        projection["read_us"] = overrides.pop("now_us")
    projection.update(overrides)
    return projection


class CoffeeUartStub:
    def __init__(self):
        self.calls = []
        self.brew_live_status = {}
        self.flow_enabled = True
        self.flow_delay_ms = 2750
        self.flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        self.flow_learning_state = default_target_flow_learning_state(
            self.flow_settings)
        self.flow_learning_completed_shot_id = None
        self.flow_learning_completed_revision = None
        self.flow_summaries = {}
        self.flow_model_flow_valid = False
        self.flow_model_pressure_valid = False
        self.flow_revision = 0
        self.flow_shot_active = False
        self.flow_shot_id = None
        self.flow_shot_revision = 0
        self.flow_shot_settings = None
        self.flow_state = "waiting_for_shot"
        self.flow_pressure_inhibited = False
        self.job_ids = {
            "recipe_page": 101,
            "recipe_detail": 102,
            "recipe_create": 103,
            "recipe_revise": 104,
            "recipe_archive": 105,
            "recipe_select": 106,
            "shot_page": 201,
            "shot_detail": 202,
            "shot_samples": 203,
            "shot_scale_events": 204,
            "recording_samples": 205,
            "recording_scale_events": 206,
            "stop_learning_update": 301,
            "stop_learning_reset": 302,
            "temperature_learning_reset": 401,
        }
        self.stop_input = stop_input_projection()

    def __getattr__(self, name):
        def invoke(*args):
            self.calls.append((name, args))
            if name == "panic_snapshot":
                return bytes(1024)
            if name == "recipe_selected":
                return json.dumps({"recipe_id": "espresso-a", "revision": 2})
            if name == "pump_strength_status":
                learning_state = dict(self.flow_learning_state)
                learning_state["mean_drive_exponent"] = \
                    self.flow_settings["drive_exponent"]
                learning_state["mean_pressure_coefficient_per_bar"] = \
                    self.flow_settings["pressure_coefficient_per_bar"]
                learning_state["delay_ms"] = self.flow_delay_ms
                return {"idle_generation": 7, "readiness": "waiting",
                        "selected_percent": 100,
                        "frequency_valid": True, "frequency_hz": 49,
                        "calibration_ready": True, "desired_valid": True,
                        "desired_percent": 100,
                        "shot_active": self.flow_shot_active,
                        "shot_id": self.flow_shot_id,
                        "flow_enabled": self.flow_enabled,
                        "flow_delay_ms": self.flow_delay_ms,
                        "flow_settings": dict(self.flow_settings),
                        "flow_learning_state": learning_state,
                        "flow_learning_completed_shot_id":
                            self.flow_learning_completed_shot_id,
                        "flow_learning_completed_revision":
                            self.flow_learning_completed_revision,
                        "flow_model_flow_valid": self.flow_model_flow_valid,
                        "flow_model_pressure_valid":
                            self.flow_model_pressure_valid,
                        "flow_model_revision": self.flow_revision,
                        "flow_shot_revision": self.flow_shot_revision,
                        "flow_shot_settings": dict(self.flow_shot_settings)
                            if self.flow_shot_settings is not None else None,
                        "flow_pressure_inhibited":
                            self.flow_pressure_inhibited,
                        "flow_revision": self.flow_revision,
                        "flow_shot_enabled": self.flow_shot_active,
                        "flow_shot_delay_ms": 2750,
                        "flow_change_pending": False,
                        "flow_state": self.flow_state,
                        "flow_reason": "waiting_for_shot" if self.flow_enabled else "disabled",
                        "flow_target_valid": False,
                        "flow_target_output_g": None,
                        "flow_target_time_s": None,
                        "flow_target_g_s": None,
                        "flow_observed_valid": False,
                        "flow_observed_g_s": None,
                        "flow_prediction_valid": False,
                        "flow_predicted_g_s": None,
                        "flow_target_drive_percent": None,
                        "flow_sample_received_us": None,
                        "flow_effective_percent": 100.0,
                        "acknowledged_valid": True,
                        "acknowledged_percent": 100,
                        "flow_at_limit": False}
            if name == "pump_flow_shot_fit":
                shot_id, revision = args
                if shot_id != self.flow_learning_completed_shot_id or revision != self.flow_revision:
                    return None
                return self.flow_summaries.get(shot_id, bytes(508))
            if name == "pump_flow_learning_commit":
                shot_id, revision, values = args
                if self.flow_shot_active or revision != self.flow_revision or shot_id != self.flow_learning_completed_shot_id:
                    return False
                names = ("valid", "independent_observations", "delay_observations",
                    "completed_shots", "delay_ms", "mean_drive_exponent",
                    "mean_pressure_coefficient_per_bar", "covariance_nn",
                    "covariance_nk", "covariance_kk")
                self.flow_learning_state = dict(zip(names, values[:10]))
                self.flow_learning_state["valid"] = True
                self.flow_learning_state["delay_log_evidence"] = list(values[10:])
                self.flow_delay_ms = values[4]
                self.flow_settings.update(delay_ms=values[4], drive_exponent=values[5],
                    pressure_coefficient_per_bar=values[6])
                return True
            if name == "pump_flow_configure":
                (enabled, delay_ms, exponent, pressure_coefficient,
                 delay_rate, noise_sd, process_noise, max_pressure,
                 handoff_pressure,
                 flow_curve, pressure_curve, expected_revision,
                 native_learning) = args
                if expected_revision != self.flow_revision:
                    raise ValueError("stale_revision")
                self.flow_enabled = enabled
                self.flow_delay_ms = delay_ms
                self.flow_settings = {
                    "enabled": enabled, "delay_ms": delay_ms,
                    "drive_exponent": exponent,
                    "pressure_coefficient_per_bar": pressure_coefficient,
                    "delay_learning_rate": delay_rate,
                    "log_flow_observation_noise_sd": noise_sd,
                    "learning_window_shots": process_noise,
                    "max_pressure_mbar": max_pressure,
                    "handoff_pressure_mbar": handoff_pressure,
                }
                if native_learning is None:
                    previous = self.flow_learning_state
                    if exponent != previous["mean_drive_exponent"] or \
                            pressure_coefficient != previous[
                                "mean_pressure_coefficient_per_bar"]:
                        normalized = dict(DEFAULT_TARGET_FLOW_SETTINGS,
                            **self.flow_settings)
                        self.flow_learning_state = \
                            default_target_flow_learning_state(normalized)
                    else:
                        self.flow_learning_state = dict(previous)
                        if delay_ms != previous["delay_ms"]:
                            self.flow_learning_state["delay_log_evidence"] = [0.0] * 21
                            self.flow_learning_state["delay_observations"] = 0
                        self.flow_learning_state.update({
                            "delay_ms": delay_ms,
                            "mean_drive_exponent": exponent,
                            "mean_pressure_coefficient_per_bar": pressure_coefficient})
                else:
                    self.flow_learning_state = {
                        "valid": bool(native_learning[0]),
                        "independent_observations": native_learning[1],
                        "delay_observations": native_learning[2],
                        "completed_shots": native_learning[3],
                        "delay_ms": native_learning[4],
                        "mean_drive_exponent": native_learning[5],
                        "mean_pressure_coefficient_per_bar": native_learning[6],
                        "covariance_nn": native_learning[7],
                        "covariance_nk": native_learning[8],
                        "covariance_kk": native_learning[9],
                        "delay_log_evidence": list(native_learning[10:])}
                self.flow_revision += 1
                self.flow_model_flow_valid = len(flow_curve) == 10
                self.flow_model_pressure_valid = len(pressure_curve) == 10
                self.flow_model_revision = self.flow_revision
                return True
            if name in ("brew_weight_stop", "brew_output_stop"):
                return {"command_result": 0, "reason": "accepted"}
            if name == "brew_status":
                return dict(self.brew_live_status)
            if name in ("pump_strength_override", "pump_strength_reset",
                        "pump_interface_select"):
                return True
            if name == "stop_learning_status":
                return {"loaded": True, "pending": False,
                        "available": False, "revision": 0,
                        "correction_cg": 0, "profile_key": None,
                        "last_trained_shot_id": None, "error": None}
            if name in self.job_ids:
                return self.job_ids[name]
            if name == "job":
                job_id = args[0]
                kind = "recipe" if job_id < 200 else "shot"
                return {"id": job_id, "kind": kind, "state": "completed",
                        "bytes": b'{"value":"decoded"}'}
            if name == "data_status":
                return {
                    "shot_store_state": "ready", "shot_store_error": None,
                    "shot_queue_depth": 0, "shot_queue_high_water": 2,
                    "shot_queue_dropped": 0, "shot_loss_generation": 1,
                }
            if name == "job_payload":
                return b'{"items":[{"sample_index":0}]}'
            if name == "ota_candidate_restore":
                return {"state": "queued", "job_id": 301}
            if name == "profile_snapshot":
                return {
                    "ok": True, "busy": False, "runtime_id": "boot-a",
                    "capacity": 64, "task_list_generation": 1,
                    "task_list_generation_bits": 32, "task_id_bits": 32,
                    "counter_bits": 64, "clock": "esp_timer_since_boot_us",
                    "counter_hz": 1000000, "core_count": 2,
                    "counter_valid": True, "snapshot_us": 10,
                    "native_total_us": 12, "sampled_at_us": 1000,
                    "task_count": 1,
                    "tasks": [{"id": 1, "name": "IDLE0", "state": "running",
                               "priority": 0, "runtime_us": 900, "core": 0,
                               "role": None}],
                }
            if name in ("profile_role", "data_start", "startup_confirmed"):
                return None
            return {}
        return invoke

    def shot_live_recipe(self):
        self.calls.append(("shot_live_recipe", ()))
        return json.dumps({
            "id": "pinoro", "revision": 1, "name": "Pinoro",
            "target_output_g": 40.0, "is_unspecified": False,
            "archived": False})

    def stop_input_snapshot(self):
        self.calls.append(("stop_input_snapshot", ()))
        return self.stop_input


class NativeDriverIntegrationTests(unittest.TestCase):
    def test_control_owner_wait_and_wake_reach_native_driver_bindings(self):
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "owner-wake-runtime",
            production_native_driver_builder()(uart))
        transport._control_owner_wake()
        transport._control_owner_wait(125)
        transport._control_owner_wait(None)
        transport._wake_asyncio_main_task()
        self.assertEqual(uart.calls[-4:], [
            ("control_owner_wake", ()),
            ("control_owner_wait", (125,)),
            ("control_owner_wait", (None,)),
            ("asyncio_wake_main_task", ()),
        ])

    def test_flow_calibration_sweep_replaces_only_complete_table(self):
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "calibration-runtime",
            production_native_driver_builder()(uart))
        control = ControlService(transport)
        settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        settings["flow_curve_cg_s"] = [100 + index * 10 for index in range(10)]
        settings["pressure_curve_mbar"] = [900 + index * 100 for index in range(10)]
        control.pump_flow._pump_flow_initial_settings = dict(settings)
        pump = {"idle_generation": 7, "desired_percent": 75,
            "desired_valid": True, "shot_active": False,
            "flow_revision": 0, "flow_enabled": True, "flow_delay_ms": 2750,
            "flow_settings": {name: settings[name] for name in (
                "enabled", "delay_ms", "drive_exponent",
                "pressure_coefficient_per_bar",
                "delay_learning_rate", "log_flow_observation_noise_sd",
                "learning_window_shots",
                "max_pressure_mbar", "handoff_pressure_mbar")},
            "flow_learning_state": default_target_flow_learning_state(settings),
            "flow_model_flow_valid": True, "flow_model_pressure_valid": True,
            "flow_model_revision": 0, "flow_shot_revision": 0,
            "acknowledged_valid": True, "acknowledged_percent": 75,
            "dimmer_level_valid": False, "flow_state": "waiting_for_shot",
            "flow_reason": "waiting_for_shot", "flow_prediction_valid": False,
            "flow_observed_valid": False, "flow_target_valid": False,
            "flow_pressure_inhibited": False, "flow_pressure_limited": False,
            "flow_ramp_complete": False, "flow_at_limit": False,
            }
        transport.pump_strength_status = lambda: dict(pump)
        native_override = transport.pump_strength_override
        def override(percent, expected_shot_id=None,
                     expected_idle_generation=None):
            native_override(percent, expected_shot_id, expected_idle_generation)
            pump["idle_generation"] += 1
            pump["desired_percent"] = percent
            pump["desired_valid"] = True
            pump["acknowledged_percent"] = percent
            pump["acknowledged_valid"] = True
            return True
        transport.pump_strength_override = override
        clock = [0]
        def scale_status():
            return {"connected": True, "sample_fresh": True,
                "sample_generation": 1,
                "sample_received_us": clock[0] * 1000,
                "filtered_weight_cg": clock[0] * 2}
        control.bind_flow_calibration_scale_provider(scale_status)
        manual_calls = []
        control.manual_control._manual_command_direct = lambda *args: (
            manual_calls.append(args) or {"accepted": True})
        control.manual_control._manual_renew_client = lambda client_id: True
        replacements = []
        def record_save(runtime_id, client_id, request_id,
                        expected_revision, candidate):
            replacements.append(dict(candidate))
            control.pump_flow._pump_flow_initial_settings = dict(candidate)
            return {"result": {"state": "pending"}}
        control.pump_flow._pump_flow_update_direct = record_save

        with mock.patch("firmware.coffee_control_runtime._ticks_ms",
                        lambda: clock[0]):
            result = control.pump_flow._pump_flow_calibration_start_direct(
                "calibration-runtime", "browser-a", "cal-flow-1", "flow")
            self.assertEqual(result["calibration"]["state"], "running")
            self.assertEqual([call[3] for call in manual_calls[:2]], [
                {"action": "set", "signal": "brew_path_valve", "value": "on"},
                {"action": "set", "signal": "brew_path_pump", "value": "on"}])
            for _ in range(64):
                session = control.pump_flow._pump_flow_calibration
                if session["state"] != "running": break
                clock[0] = session["next_ms"]
                control.pump_flow._pump_flow_calibration_step()
            self.assertEqual(control.pump_flow._pump_flow_calibration["state"], "complete")
            self.assertEqual(len(replacements), 1)
            self.assertEqual(replacements[0]["flow_curve_cg_s"], [2000] * 10)
            self.assertEqual(replacements[0]["pressure_curve_mbar"],
                             settings["pressure_curve_mbar"])
            self.assertTrue(any(call[3] == {"action": "release"}
                                for call in manual_calls))

            pressure_sequence = [0]
            def pressure_status():
                pressure_sequence[0] += 1
                return {"connected": True, "sample_fresh": True,
                    "sample_sequence": pressure_sequence[0],
                    "sample_received_us": clock[0] * 1000,
                    "filtered_pressure_millibar":
                        pump["desired_percent"] * 100}
            transport.pressure_status = pressure_status
            clock[0] += 100
            pressure_started = control.pump_flow._pump_flow_calibration_start_direct(
                "calibration-runtime", "browser-a", "cal-pressure-1",
                "pressure")
            self.assertEqual(pressure_started["calibration"]["state"],
                             "running")
            for _ in range(256):
                session = control.pump_flow._pump_flow_calibration
                if session["state"] != "running": break
                clock[0] = session["next_ms"]
                control.pump_flow._pump_flow_calibration_step()
            self.assertEqual(control.pump_flow._pump_flow_calibration["state"], "complete")
            self.assertEqual(len(replacements), 2)
            self.assertEqual(replacements[1]["flow_curve_cg_s"], [2000] * 10)
            self.assertEqual(replacements[1]["pressure_curve_mbar"],
                             [1000 * (index + 1) for index in range(10)])

            clock[0] += 100
            scale_status = lambda: {"connected": True, "sample_fresh": True,
                "sample_generation": 1,
                "sample_received_us": clock[0] * 1000,
                "filtered_weight_cg": clock[0] * 2}
            control.bind_flow_calibration_scale_provider(scale_status)
            control.pump_flow._pump_flow_calibration_start_direct(
                "calibration-runtime", "browser-a", "cal-flow-2", "flow")
            session = control.pump_flow._pump_flow_calibration
            clock[0] = session["next_ms"]
            def stale_scale():
                value = scale_status()
                value["sample_fresh"] = False
                return value
            control.bind_flow_calibration_scale_provider(stale_scale)
            control.pump_flow._pump_flow_calibration_step()
            self.assertEqual(control.pump_flow._pump_flow_calibration["state"], "failed")
            self.assertEqual(len(replacements), 2,
                             "failed sweeps do not replace prior measurements")

    def test_power_snapshot_preserves_fresh_steam_water_signals(self):
        coffee_uart = CoffeeUartStub()
        coffee_uart.stop_input.update({
            "steam_mode": True,
            "steam_button": True,
            "hot_water_button": False,
            "steam_button_rx_us": 999500,
            "hot_water_button_rx_us": 999500,
        })
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-power", driver)

        snapshot = transport.stop_input_snapshot()

        self.assertTrue(snapshot["steam_mode_known"])
        self.assertTrue(snapshot["steam_mode"])
        self.assertTrue(snapshot["steam_button"])
        self.assertFalse(snapshot["hot_water_button"])
        self.assertEqual(snapshot["steam_button_rx_us"], 999500)
        self.assertEqual(snapshot["hot_water_button_rx_us"], 999500)

        coffee_uart.stop_input.pop("hot_water_button_rx_us")
        with self.assertRaises(NativeTransportError):
            transport.stop_input_snapshot()

    def test_normal_owner_request_drain_skips_output_stop_completion_lock(self):
        uart = CoffeeUartStub()
        driver = production_native_driver_builder()(uart)
        transport = NativeTransport({}, "a" * 64, "boot-owner-lock", driver)
        service = ControlService(transport)
        service.owner_started()

        class CountingLock:
            def __init__(self, delegate):
                self.delegate = delegate
                self.acquisitions = 0

            def acquire(self, *args):
                self.acquisitions += 1
                return self.delegate.acquire(*args)

            def release(self):
                return self.delegate.release()

            def locked(self):
                return self.delegate.locked()

        counted = CountingLock(service._owner_lock)
        service._owner_lock = counted
        self.assertFalse(service.process_owner_request())
        self.assertEqual(counted.acquisitions, 0,
                         "normal owner cycles do not acquire a completion-check lock")

    def test_recorder_make_start_extracted_callback_preserves_fields_and_notify(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        data_source = read_native_source("data_plane.cpp")
        factory_start = data_source.index(
            "bool recorder_make_start(void *, uint64_t at_us,")
        factory_end = data_source.index("\n}\n", factory_start) + 2
        production_factory = data_source[factory_start:factory_end]
        emit_start = data_source.index(
            "bool recorder_emit_event(void *, coffee_shot_event_t *event,")
        emit_end = data_source.index("\n}\n", emit_start) + 2
        production_emitter = data_source[emit_start:emit_end]
        callback_prefix = r'''
#include "data_plane.h"
#include "pump_strength_state.hpp"
#include "shot_recorder.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <sys/time.h>
typedef void *QueueHandle_t;
int s_lock = 0;
static bool lock_held = false;
static unsigned lock_enters = 0;
static unsigned lock_exits = 0;
static unsigned notifications = 0;
static uint64_t fake_now_us = 2000000;
coffee_shot_recipe_t s_selected_recipe = {};
coffee_shot_recipe_t s_native_request_recipe = {};
coffee_shot_recipe_t s_live_recipe = {};
char s_native_request_shot_id[COFFEE_SHOT_ID_BYTES] = {};
bool s_native_request_recipe_valid = false;
uint64_t s_native_request_us = 0;
coffee_profile_program_t s_native_request_recipe_program = {};
coffee_profile_program_t s_live_recipe_program = {};
float s_request_profile_yield_g = 0.0f;
float s_live_profile_yield_g = 0.0f;
coffee_pump_strength_state_t s_pump_strength = {};
coffee_pressure_status_t s_pressure_status = {};
struct PumpAutoStopHandoff {
    uint8_t pending;
    uint32_t run_generation;
    uint32_t lifecycle_epoch;
    uint64_t admitted_us;
};
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
bool s_live_recipe_valid = false;
char s_runtime_id[65] = {};
char s_firmware_revision[128] = {};
char s_profile_revision[65] = {};
static int queue_token = 0;
QueueHandle_t s_shot_event_queue = &queue_token;
bool s_shot_loss_pending = false;
struct TestShotLoss { uint32_t generation; } s_shot_loss = {};
uint64_t s_display_stop_start_us = 0;
char s_display_stop_reason[COFFEE_SHOT_STOP_REASON_BYTES] = {};
uint32_t s_shot_event_queue_high_water = 0;
uint32_t s_shot_events_dropped = 0;
coffee_data_plane_status_t s_status = {};
coffee_shot_event_t queued_event = {};
static unsigned queued_events = 0;
#define pdTRUE 1
static void test_enter_critical(void *lock) {
    assert(lock == &s_lock && !lock_held);
    lock_held = true;
    ++lock_enters;
}
static void test_exit_critical(void *lock) {
    assert(lock == &s_lock && lock_held);
    lock_held = false;
    ++lock_exits;
}
#define portENTER_CRITICAL(lock) test_enter_critical((void *)(lock))
#define portEXIT_CRITICAL(lock) test_exit_critical((void *)(lock))
void esp_fill_random(void *buffer, size_t length) {
    uint8_t *bytes = static_cast<uint8_t *>(buffer);
    for (size_t i = 0; i < length; ++i) bytes[i] = static_cast<uint8_t>(i);
}
uint64_t now_us() { return fake_now_us; }
void pump_strength_notify_worker() {
    assert(!lock_held);
    ++notifications;
}
extern "C" bool coffee_uart_preinfusion_update(
        const char *, uint32_t, bool, bool) { return true; }
extern "C" bool coffee_uart_preinfusion_stop_request(
        const char *, uint32_t) { return true; }
extern "C" void coffee_data_plane_preinfusion_stop_failed(
        const char *, uint32_t) {}
uint32_t latch_shot_loss(const coffee_shot_event_t *, uint32_t, bool) {
    return 0;
}
int xQueueSend(QueueHandle_t queue, coffee_shot_event_t *event, int) {
    assert(queue == s_shot_event_queue && event != nullptr);
    queued_event = *event;
    ++queued_events;
    return pdTRUE;
}
uint32_t uxQueueMessagesWaiting(QueueHandle_t) { return queued_events; }
uint32_t uxQueueSpacesAvailable(QueueHandle_t) { return 16U - queued_events; }
int64_t coffee_shot_start_utc_for_capture(int64_t wall_utc_us,
    uint64_t monotonic_at_wall_us, uint64_t event_at_us) {
    return wall_utc_us - static_cast<int64_t>(monotonic_at_wall_us) +
        static_cast<int64_t>(event_at_us);
}
static void fill_boundary(char *destination, size_t capacity, char value) {
    assert(capacity > 0);
    memset(destination, value, capacity - 1);
    destination[capacity - 1] = '\0';
}
static void set_short_metadata() {
    memcpy(s_runtime_id, "runtime-short", sizeof("runtime-short"));
    memcpy(s_firmware_revision, "firmware-short", sizeof("firmware-short"));
    memcpy(s_profile_revision, "profile-short", sizeof("profile-short"));
}
static void reset_fixture() {
    memset(&s_selected_recipe, 0, sizeof(s_selected_recipe));
    memset(&s_native_request_recipe, 0, sizeof(s_native_request_recipe));
    memset(s_native_request_shot_id, 0, sizeof(s_native_request_shot_id));
    memset(&s_live_recipe, 0, sizeof(s_live_recipe));
    s_native_request_recipe_valid = false;
    s_native_request_us = 0;
    s_native_request_recipe_program = {};
    s_live_recipe_program = {};
    s_request_profile_yield_g = s_live_profile_yield_g = 0.0f;
    memset(s_runtime_id, 0, sizeof(s_runtime_id));
    memset(s_firmware_revision, 0, sizeof(s_firmware_revision));
    memset(s_profile_revision, 0, sizeof(s_profile_revision));
    coffee_pump_strength_init(&s_pump_strength);
    s_pressure_status = {};
    coffee_pump_strength_worker_available(&s_pump_strength, true, nullptr);
    s_pump_auto_stop_handoff = {};
    s_live_recipe_valid = false;
    lock_held = false;
    lock_enters = 0;
    lock_exits = 0;
    notifications = 0;
    memset(&queued_event, 0, sizeof(queued_event));
    queued_events = 0;
    s_shot_loss_pending = false;
    s_shot_loss.generation = 0;
    s_shot_event_queue_high_water = 0;
    s_shot_events_dropped = 0;
    s_status = {};
}
'''
        callback_suffix = r'''
static coffee_shot_event_t record_sample(const coffee_shot_start_t &shot_start,
                                         uint16_t sample_index) {
    coffee_shot_event_t event = {};
    event.type = COFFEE_SHOT_EVENT_SAMPLE;
    event.sequence = sample_index + 2;
    event.sample_index = sample_index;
    event.start = shot_start;
    uint32_t loss_generation = 99;
    assert(recorder_emit_event(nullptr, &event, &loss_generation));
    assert(loss_generation == 0);
    return queued_event;
}
int main() {
    reset_fixture();
    fill_boundary(s_selected_recipe.id, sizeof(s_selected_recipe.id), 'R');
    s_selected_recipe.revision = 7;
    memcpy(s_selected_recipe.name, "Selected", sizeof("Selected"));
    s_selected_recipe.pump_strength_percent = 75;
    s_selected_recipe.target_output_g = 40.0f;
    s_selected_recipe.target_time_s = 30.0f;
    assert(coffee_pump_strength_select_recipe(&s_pump_strength,
        s_selected_recipe.id, s_selected_recipe.revision,
        s_selected_recipe.pump_strength_percent));
    coffee_pump_strength_startup_calibration_update(&s_pump_strength,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    assert(coffee_pump_strength_override(&s_pump_strength, 43, nullptr,
        s_pump_strength.idle_generation));
    assert(s_pump_strength.desired_percent == 43 &&
           !s_pump_strength.shot_active);
    s_native_request_recipe = s_selected_recipe;
    s_native_request_us = 1234000;
    s_native_request_recipe_valid = true;
    memcpy(s_selected_recipe.id, "edited-after-request",
           sizeof("edited-after-request"));
    s_selected_recipe.revision = 8;
    fill_boundary(s_runtime_id, sizeof(s_runtime_id), 'r');
    fill_boundary(s_firmware_revision, sizeof(s_firmware_revision), 'f');
    fill_boundary(s_profile_revision, sizeof(s_profile_revision), 'p');
    coffee_shot_start_t selected = {};
    assert(recorder_make_start(nullptr, 1234567, &selected));
    assert(strcmp(selected.id,
        "000102030405060708090a0b0c0d0e0f") == 0);
    assert(strlen(selected.recipe_id) == COFFEE_SHOT_ID_BYTES - 1 &&
           selected.recipe_id[COFFEE_SHOT_ID_BYTES - 1] == '\0' &&
           selected.recipe_revision == 7);
    assert(strlen(selected.runtime_id) == COFFEE_SHOT_RUNTIME_BYTES - 1 &&
           selected.runtime_id[COFFEE_SHOT_RUNTIME_BYTES - 1] == '\0');
    assert(strlen(selected.firmware_revision) == COFFEE_SHOT_FIRMWARE_BYTES - 2 &&
           selected.firmware_revision[COFFEE_SHOT_FIRMWARE_BYTES - 2] == '\0' &&
           selected.firmware_revision[COFFEE_SHOT_FIRMWARE_BYTES - 1] == '\0');
    assert(strlen(selected.profile_revision) == COFFEE_SHOT_PROFILE_BYTES - 1 &&
           selected.profile_revision[COFFEE_SHOT_PROFILE_BYTES - 1] == '\0');
    assert(selected.requested_monotonic_us == 1234000 &&
           !s_native_request_recipe_valid && s_native_request_us == 0);
    assert(s_live_recipe_valid && strcmp(s_live_recipe.id, selected.recipe_id) == 0 &&
           strcmp(s_live_recipe.name, "Selected") == 0 &&
           s_live_recipe.revision == 7 && s_live_recipe.pump_strength_percent == 75 &&
           s_live_recipe.target_output_g == 40.0f &&
           s_live_recipe.target_time_s == 30.0f);
    // Recorder creation freezes metadata; the brew loop starts pump control.
    assert(!s_pump_strength.shot_active &&
           s_pump_strength.desired_percent == 43);
    assert(selected.start_monotonic_us == 1234567 &&
           selected.metric_definition_revision == 1);
    assert(!lock_held && lock_enters == 2 && lock_exits == 2 && notifications == 0);

    coffee_shot_event_t sample_first = record_sample(selected, 0);
    assert(!sample_first.pump_strength_percent_valid);
    assert(coffee_pump_strength_begin_shot(&s_pump_strength, selected.id,
        selected.recipe_id, selected.recipe_revision,
        s_live_recipe.pump_strength_percent, s_live_recipe.target_output_g,
        s_live_recipe.target_time_s));
    assert(coffee_pump_strength_override(&s_pump_strength, 43,
        selected.id, 0));
    coffee_shot_event_t sample_43 = record_sample(selected, 1);
    assert(sample_43.pump_strength_percent_valid &&
           sample_43.pump_strength_percent == 43);
    assert(coffee_pump_strength_override(&s_pump_strength, 0,
        selected.id, 0));
    coffee_shot_event_t sample_zero = record_sample(selected, 2);
    assert(sample_zero.pump_strength_percent_valid &&
           sample_zero.pump_strength_percent == 0);
    assert(coffee_pump_strength_override(&s_pump_strength, 100,
        selected.id, 0));
    coffee_shot_event_t sample_full = record_sample(selected, 3);
    assert(sample_full.pump_strength_percent_valid &&
           sample_full.pump_strength_percent == 100);
    assert(coffee_pump_strength_end_shot(&s_pump_strength, selected.id) &&
           s_pump_strength.desired_percent == 100 &&
           !s_pump_strength.shot_active);
    coffee_shot_event_t late_partial = record_sample(selected, 4);
    assert(!late_partial.pump_strength_percent_valid &&
           late_partial.pump_strength_percent == 0);

    reset_fixture();
    set_short_metadata();
    coffee_shot_start_t fallback = {};
    assert(recorder_make_start(nullptr, 2345678, &fallback));
    assert(strcmp(fallback.recipe_id, "unspecified") == 0 &&
           fallback.recipe_revision == 1);
    assert(s_live_recipe_valid && strcmp(s_live_recipe.id, "unspecified") == 0 &&
           strcmp(s_live_recipe.name, "Unspecified") == 0 &&
           s_live_recipe.revision == 1 &&
           s_live_recipe.pump_strength_percent ==
               COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT &&
           s_live_recipe.is_unspecified);
    assert(!s_pump_strength.shot_active && notifications == 0 &&
           !lock_held && lock_enters == lock_exits);

    reset_fixture();
    set_short_metadata();
    memcpy(s_selected_recipe.id, "stage-plan", sizeof("stage-plan"));
    s_selected_recipe.revision = 4;
    s_selected_recipe.profile_kind = COFFEE_RECIPE_STAGES;
    coffee_shot_start_t stock = {};
    assert(recorder_make_start(nullptr, 2345678, &stock));
    assert(strcmp(stock.recipe_id, "unspecified") == 0 &&
           s_live_recipe.is_unspecified && s_live_recipe_program.version == 0);
    assert(strcmp(s_selected_recipe.id, "stage-plan") == 0);
    s_native_request_recipe = s_selected_recipe;
    s_native_request_recipe_program.version = COFFEE_RECIPE_PROFILE_VERSION;
    s_request_profile_yield_g = 36.0f;
    s_native_request_recipe_valid = true;
    s_native_request_us = 2345679;
    s_selected_recipe.revision = 5;
    coffee_shot_start_t staged = {};
    assert(recorder_make_start(nullptr, 2345680, &staged));
    assert(strcmp(staged.recipe_id, "stage-plan") == 0 && staged.recipe_revision == 4);
    assert(s_live_recipe_program.version == COFFEE_RECIPE_PROFILE_VERSION &&
           s_live_profile_yield_g == 36.0f);

    reset_fixture();
    set_short_metadata();
    memcpy(s_selected_recipe.id, "invalid", sizeof("invalid"));
    s_selected_recipe.revision = 0;
    coffee_shot_start_t failed_begin = {};
    assert(recorder_make_start(nullptr, 3456789, &failed_begin));
    assert(!s_pump_strength.shot_active && notifications == 0 &&
           !lock_held && lock_enters == 2 && lock_exits == 2);

    reset_fixture();
    set_short_metadata();
    coffee_shot_start_t untouched = {};
    memset(&untouched, 0xa5, sizeof(untouched));
    assert(!recorder_make_start(nullptr, 1, nullptr));
    assert(!recorder_make_start(nullptr, 0, &untouched));
    assert(static_cast<unsigned char>(untouched.id[0]) == 0xa5 &&
           lock_enters == 0 && lock_exits == 0 && notifications == 0);
    return 0;
}
'''
        witness = callback_prefix + production_factory + "\n" + \
            production_emitter + callback_suffix
        with tempfile.TemporaryDirectory(prefix="coffee-recorder-start-factory-") as directory:
            source = Path(directory) / "recorder_make_start.cpp"
            binary = Path(directory) / "recorder_make_start"
            pressure_object = Path(directory) / "pressure_sensor.o"
            c_compiler = shutil.which("cc") or shutil.which("clang") or \
                shutil.which("gcc")
            self.assertIsNotNone(c_compiler)
            built_pressure = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"), "-c",
                str(ROOT / "firmware/native_transport/pressure_sensor.c"),
                "-o", str(pressure_object)], text=True, capture_output=True)
            self.assertEqual(built_pressure.returncode, 0,
                             built_pressure.stdout + built_pressure.stderr)
            source.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(source), str(pressure_object), "-o", str(binary)],
                text=True, capture_output=True)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], text=True, capture_output=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_native_flow_configuration_and_persisted_learning_admission(self):
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "boot", production_native_driver_builder()(uart))
        settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        learning = default_target_flow_learning_state(settings)
        with self.assertRaises(NativeTransportError) as invalid:
            transport.pump_flow_configure(dict(settings, enabled=1), 0)
        self.assertEqual(invalid.exception.code, "invalid_enabled")
        annotated = dict(learning, note="saved with calibration")
        with self.assertRaises(NativeTransportError) as invalid:
            transport.pump_flow_configure(settings, 0, annotated)
        self.assertEqual(invalid.exception.code, "invalid_target_flow_learning_state")
        nvs = {}
        storage = NVSConfigStorage(lambda: TargetFlowMemoryNVS(nvs))
        storage.save_target_flow_settings(settings, annotated)
        self.assertEqual(storage.load_target_flow_settings()["learning_state"], learning)
        small_diagonal = dict(learning, covariance_nn=1e-7)
        self.assertTrue(transport.pump_flow_configure(settings, 0, small_diagonal))
        with self.assertRaises(ValueError):
            storage.save_target_flow_settings(settings, small_diagonal)

    def test_target_flow_settings_use_native_revision_and_bounded_journal(self):
        class CountingNVS(TargetFlowMemoryNVS):
            def __init__(self, state):
                super().__init__(state)
                self.flow_write = False

            def set_blob(self, key, value):
                super().set_blob(key, value)
                if key == "flow_cfg_blob":
                    self.flow_write = True

            def set_i32(self, key, value):
                super().set_i32(key, value)
                if key == "flow_cfg_ver":
                    self.flow_write = True

            def commit(self):
                if self.flow_write:
                    self.state["flow_write_count"] = \
                        self.state.get("flow_write_count", 0) + 1

        nvs_state = {}

        def make_services(runtime_id):
            coffee_uart = CoffeeUartStub()
            transport = NativeTransport({}, "a" * 64, runtime_id,
                production_native_driver_builder()(coffee_uart))
            control = ControlService(transport)
            storage = NVSConfigStorage(
                lambda: CountingNVS(nvs_state))
            persistence = BrewTemperatureService(control, transport,
                storage=storage, start_worker=False)
            return coffee_uart, transport, control, persistence

        coffee_uart, transport, service, persistence = make_services("boot-a")
        self.assertFalse(service.restore_target_flow_settings(),
                         "native seeded defaults already match absent storage")
        initial = service.pump_flow_snapshot()
        self.assertTrue(initial["available"])
        self.assertTrue(initial["enabled"])
        self.assertEqual(initial["delay_ms"], 2750)
        self.assertEqual(initial["settings"], DEFAULT_TARGET_FLOW_SETTINGS)
        self.assertEqual(initial["revision"], 0)
        self.assertEqual(initial["settings_persistence"],
                         "stored across restarts; defaults used when no record exists")
        self.assertEqual(initial["settings_persistence_state"], "default")
        self.assertEqual(nvs_state.get("flow_write_count", 0), 0,
                         "startup restore does not write default settings")

        coffee_uart.flow_shot_active = True
        coffee_uart.flow_shot_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        coffee_uart.flow_state = "tracking"
        coffee_uart.flow_pressure_inhibited = False
        live_status = service.pump_flow_snapshot()
        self.assertEqual(live_status["phase"], "tracking")
        self.assertEqual(live_status["shot_settings"],
                         DEFAULT_TARGET_FLOW_SETTINGS)
        self.assertFalse(live_status["pressure_inhibited"])
        coffee_uart.flow_shot_active = False
        coffee_uart.flow_shot_settings = None
        coffee_uart.flow_state = "waiting_for_shot"
        coffee_uart.flow_pressure_inhibited = False

        invalid_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS,
                                drive_exponent=10.1)
        with self.assertRaises(ControlError) as invalid:
            service.pump_flow._pump_flow_update_direct(
                "boot-a", "browser-a", "flow-invalid", 0, invalid_settings)
        self.assertEqual(invalid.exception.code,
                         "invalid_target_flow_settings")
        self.assertEqual(transport.pump_strength_status()["flow_revision"], 0)
        invalid_handoff = dict(DEFAULT_TARGET_FLOW_SETTINGS,
                               handoff_pressure_mbar=499)
        with self.assertRaises(ControlError) as invalid:
            service.pump_flow._pump_flow_update_direct(
                "boot-a", "browser-a", "flow-invalid-handoff", 0,
                invalid_handoff)
        self.assertEqual(invalid.exception.code,
                         "invalid_target_flow_settings")

        first_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        first_settings.update({"enabled": False, "delay_ms": 750,
            "drive_exponent": 1.4,
            "pressure_coefficient_per_bar": 0.4,
            "flow_curve_cg_s": list(range(100, 1100, 100)),
            "pressure_curve_mbar": list(range(1000, 11000, 1000))})
        first_args = ("boot-a", "browser-a", "flow-1", 0, first_settings)
        first = service.pump_flow._pump_flow_update_direct(*first_args)
        self.assertFalse(first["enabled"])
        self.assertEqual(first["delay_ms"], 750)
        self.assertEqual(first["revision"], 1)
        self.assertEqual(first["result"]["state"], "pending")
        self.assertEqual(first["result"]["native_state"], "accepted")
        calls_after_first = [call for call in coffee_uart.calls
                             if call[0] == "pump_flow_configure"]
        self.assertEqual(calls_after_first[0][1][:12], (
            False, 750, 1.4, 0.4, 0.1, 0.08, 10, 9000, 4000,
            first_settings["flow_curve_cg_s"],
            first_settings["pressure_curve_mbar"], 0))
        self.assertEqual(nvs_state.get("flow_write_count", 0), 0,
                         "HTTP/control acceptance queues storage off-owner")
        self.assertTrue(persistence.preferences.process_target_flow_pending())
        saved_first = service.pump_flow_snapshot()
        self.assertEqual(saved_first["requests"][0]["state"], "saved")
        self.assertEqual(saved_first["settings_persistence_state"], "valid")
        self.assertEqual(nvs_state["flow_write_count"], 1)

        duplicate = service.pump_flow._pump_flow_update_direct(*first_args)
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(duplicate["revision"], 1)
        self.assertEqual(duplicate["result"]["state"], "saved")
        self.assertEqual(len([call for call in coffee_uart.calls
                              if call[0] == "pump_flow_configure"]), 1)
        self.assertEqual(nvs_state["flow_write_count"], 1,
                         "idempotent replay does not write NVS again")
        with self.assertRaisesRegex(Exception, "another target-flow update"):
            conflict_settings = dict(first_settings, enabled=True)
            service.pump_flow._pump_flow_update_direct(
                "boot-a", "browser-a", "flow-1", 0, conflict_settings)
        with self.assertRaisesRegex(Exception, "target-flow settings changed"):
            stale_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
            service.pump_flow._pump_flow_update_direct(
                "boot-a", "browser-a", "flow-stale", 0, stale_settings)
        self.assertEqual(nvs_state["flow_write_count"], 1,
                         "stale revisions cannot mutate storage")

        fresh_uart, fresh_transport, restarted_control, restarted_store = \
            make_services("boot-b")
        self.assertTrue(restarted_control.restore_target_flow_settings())
        restarted = restarted_control.pump_flow_snapshot()
        self.assertFalse(restarted["enabled"])
        self.assertEqual(restarted["delay_ms"], 750)
        self.assertEqual(restarted["settings"], first_settings)
        self.assertEqual(restarted["revision"], 1)
        self.assertEqual(nvs_state["flow_write_count"], 1,
                         "boot restore applies values without another flash write")
        updated_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        updated_settings.update({"enabled": True, "delay_ms": 2250,
            "drive_exponent": 1.1,
            "pressure_coefficient_per_bar": 0.8})
        updated = restarted_control.pump_flow._pump_flow_update_direct(
            "boot-b", "browser-a", "flow-boot-b", 1, updated_settings)
        self.assertTrue(updated["enabled"])
        self.assertEqual(updated["delay_ms"], 2250)
        self.assertEqual(updated["settings"], updated_settings)
        self.assertTrue(restarted_store.preferences.process_target_flow_pending())
        self.assertEqual(nvs_state["flow_write_count"], 2)

        third_uart, third_transport, third_control, third_store = \
            make_services("boot-c")
        self.assertTrue(third_control.restore_target_flow_settings())
        restored_on = third_control.pump_flow_snapshot()
        self.assertTrue(restored_on["enabled"])
        self.assertEqual(restored_on["delay_ms"], 2250)
        self.assertEqual(restored_on["settings"], updated_settings)
        self.assertEqual(nvs_state["flow_write_count"], 2)

        queued_uart = CoffeeUartStub()
        queued_transport = NativeTransport(
            {}, "a" * 64, "boot-d", production_native_driver_builder()(queued_uart))
        queued_service = ControlService(queued_transport)
        queued_service.owner_started()
        queued_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        queued_settings.update({"enabled": True, "delay_ms": 900, "flow_curve_cg_s": []})
        queued = queued_service.submit_pump_flow_update(
            "boot-d", "browser-a", "flow-queued", 0, queued_settings)
        queued_settings["delay_ms"] = 450
        queued_settings["flow_curve_cg_s"].append(1)
        self.assertEqual(queued_service.owner_request_status(queued)[0], "queued")
        self.assertEqual(queued_service.process_owner_request(), "pump_flow_update")
        state, result, error = queued_service.owner_request_status(queued)
        self.assertEqual(state, "complete")
        self.assertIsNone(error)
        self.assertTrue(result["enabled"])
        self.assertEqual(result["delay_ms"], 900)
        self.assertEqual(result["result"]["state"], "failed")
        self.assertEqual(result["result"]["native_state"], "accepted")
        self.assertEqual(result["settings_persistence_state"], "unavailable")
        call = next(args for name, args in queued_uart.calls if name == "pump_flow_configure")
        self.assertEqual(call[1], 900)
        self.assertEqual(call[9], [])

    def test_target_flow_v6_upgrade_defaults_handoff_and_keeps_learning(self):
        nvs_state = {}
        storage = NVSConfigStorage(lambda: TargetFlowMemoryNVS(nvs_state))
        settings = dict(DEFAULT_TARGET_FLOW_SETTINGS,
            flow_curve_cg_s=list(range(100, 1100, 100)),
            pressure_curve_mbar=list(range(1000, 11000, 1000)))
        learning = default_target_flow_learning_state(settings)
        learning["independent_observations"] = 7
        learning["completed_shots"] = 2
        storage.save_target_flow_settings(settings, learning)
        record = json.loads(nvs_state["flow_cfg_blob"].decode("utf-8"))
        record["version"] = 6
        record.pop("handoff_pressure_mbar")
        nvs_state["flow_cfg_blob"] = json.dumps(record).encode("utf-8")
        nvs_state["flow_cfg_ver"] = 6

        loaded = storage.load_target_flow_settings()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["settings"]["handoff_pressure_mbar"], 4000)
        self.assertEqual(loaded["settings"]["flow_curve_cg_s"],
                         settings["flow_curve_cg_s"])
        self.assertEqual(loaded["settings"]["pressure_curve_mbar"],
                         settings["pressure_curve_mbar"])
        self.assertEqual(loaded["learning_state"], learning)
        self.assertEqual(loaded["learning_archive"],
                         nvs_state["flow_win_blob"])
        self.assertTrue(loaded["legacy"])

    def test_target_flow_storage_failure_and_unknown_receipts_are_not_replayed(self):
        for mode, expected_state in (("failed", "failed"),
                                     ("unknown", "unknown")):
            with self.subTest(mode=mode):
                class FaultStorage(NVSConfigStorage):
                    def __init__(self):
                        super().__init__(lambda: TargetFlowMemoryNVS({}))
                        self.save_calls = 0

                    def save_target_flow_settings(self, settings,
                                                  learning_state=None, learning_archive=None):
                        self.save_calls += 1
                        uncertain = mode == "unknown"
                        raise BrewTemperatureStorageError(
                            "target_flow_settings_%s" % mode,
                            "injected %s flow settings write" % mode,
                            uncertain)

                uart = CoffeeUartStub()
                transport = NativeTransport({}, "a" * 64,
                    "boot-flow-%s" % mode,
                    production_native_driver_builder()(uart))
                control = ControlService(transport)
                storage = FaultStorage()
                persistence = BrewTemperatureService(control, transport,
                    storage=storage, start_worker=False)
                fault_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                fault_settings.update({"enabled": False, "delay_ms": 750})
                args = (transport.runtime_id, "browser-a", "flow-fault", 0,
                        fault_settings)
                pending = control.pump_flow._pump_flow_update_direct(*args)
                self.assertEqual(pending["result"]["state"], "pending")
                self.assertTrue(persistence.preferences.process_target_flow_pending())
                status = control.pump_flow_snapshot()
                self.assertEqual(status["requests"][0]["state"], expected_state)
                self.assertEqual(status["settings_persistence_state"],
                                 expected_state)
                self.assertEqual(storage.save_calls, 1)

                duplicate = control.pump_flow._pump_flow_update_direct(*args)
                self.assertTrue(duplicate["duplicate"])
                self.assertEqual(duplicate["result"]["state"], expected_state)
                self.assertEqual(storage.save_calls, 1,
                                 "unknown and failed outcomes are never replayed")

    def test_target_flow_jobs_run_on_the_existing_storage_worker(self):
        nvs_state = {}
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "boot-flow-worker",
            production_native_driver_builder()(uart))
        control = ControlService(transport)
        persistence = BrewTemperatureService(control, transport,
            storage=NVSConfigStorage(lambda: TargetFlowMemoryNVS(nvs_state)),
            start_worker=False)
        control.restore_target_flow_settings()
        flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        flow_settings.update({"enabled": False, "delay_ms": 825})
        accepted = control.pump_flow._pump_flow_update_direct(
            "boot-flow-worker", "browser-a", "flow-worker", 0,
            flow_settings)
        self.assertEqual(accepted["result"]["state"], "pending")

        class StopWorker(Exception):
            pass

        def stop_after_one_cycle():
            raise StopWorker()

        persistence._wait_for_storage_work = stop_after_one_cycle
        with self.assertRaises(StopWorker):
            persistence._storage_worker()
        saved = control.pump_flow_snapshot()
        self.assertEqual(saved["requests"][0]["state"], "saved")
        self.assertEqual(nvs_state["flow_cfg_ver"], 7)
        self.assertEqual(persistence.storage.load_target_flow_settings()[
            "settings"], flow_settings)

    def test_post_shot_joint_learning_persists_window_and_restarts(self):
        nvs_state = {}
        settings = dict(DEFAULT_TARGET_FLOW_SETTINGS,
            drive_exponent=1.2, pressure_coefficient_per_bar=0.4,
            flow_curve_cg_s=list(range(100, 1100, 100)),
            pressure_curve_mbar=list(range(1000, 11000, 1000)))
        storage = NVSConfigStorage(lambda: TargetFlowMemoryNVS(nvs_state))
        storage.save_target_flow_settings(settings)

        class OwnerWaitSignal:
            def __init__(self):
                self.wake_pending = False
                self.flow_pending = False

            def wake(self):
                self.wake_pending = True

            def wait(self, _timeout_ms=None):
                woke = self.wake_pending
                self.wake_pending = False
                flow_pending = self.flow_pending
                self.flow_pending = False
                return woke and flow_pending

        owner_signal = OwnerWaitSignal()

        def services(runtime, signal=None):
            uart = CoffeeUartStub()
            if signal is not None:
                uart.control_owner_wake = signal.wake
                uart.control_owner_wait = signal.wait
            transport = NativeTransport({}, "a" * 64, runtime,
                production_native_driver_builder()(uart))
            control = ControlService(transport)
            persistence = BrewTemperatureService(control, transport,
                storage=storage, start_worker=False)
            control.restore_target_flow_settings()
            return uart, transport, control, persistence

        uart, transport, control, persistence = services("rolling-a",
                                                         owner_signal)
        control.owner_started()
        for index in range(3):
            shot_id = "rolling-%d" % index
            uart.flow_shot_active = True
            uart.flow_shot_id = shot_id
            uart.flow_shot_revision = uart.flow_revision
            uart.flow_summaries[shot_id] = flow_summary(point=index)
            before = dict(uart.flow_settings)
            reads_before = sum(name == "pump_strength_status"
                               for name, _args in uart.calls)
            owner_signal.wake_pending = True
            self.assertTrue(control._wait_for_owner_work())
            control.step(16)
            self.assertEqual(sum(name == "pump_strength_status"
                                 for name, _args in uart.calls), reads_before,
                             "unrelated wakes must not poll flow learning")
            self.assertEqual(uart.flow_settings, before)
            self.assertEqual(persistence.preferences._target_flow_pending_jobs, [])
            uart.flow_shot_active = False
            uart.flow_shot_id = None
            uart.flow_learning_completed_shot_id = shot_id
            uart.flow_learning_completed_revision = uart.flow_revision
            owner_signal.flow_pending = True
            owner_signal.wake_pending = True
            self.assertTrue(control._wait_for_owner_work())
            self.assertTrue(control.pump_flow._pump_flow_learning_pending)
            control.step(16)
            self.assertEqual(sum(name == "pump_strength_status"
                                 for name, _args in uart.calls), reads_before + 1,
                             "native completion must read and persist learned flow")
            self.assertEqual(len(persistence.preferences._target_flow_pending_jobs), 1)
            self.assertTrue(persistence.preferences.process_target_flow_pending())
            control.pump_flow._persist_learned_flow_after_shot(
                transport.pump_strength_status(),
                control.pump_flow._pump_flow_initial_settings)
            self.assertEqual(persistence.preferences._target_flow_pending_jobs, [])
        stored = storage.load_target_flow_settings()
        self.assertEqual(stored["learning_state"]["delay_ms"], 1500)
        self.assertAlmostEqual(stored["settings"]["drive_exponent"], 1.9, delta=0.01)
        self.assertAlmostEqual(stored["settings"]["pressure_coefficient_per_bar"],
                               0.19, delta=0.002)
        self.assertEqual(len(flow_learning.decode(stored["learning_archive"],
            stored["settings"])["shots"]), 3)
        self.assertNotIn("learning_archive", persistence.target_flow_settings_snapshot())
        restored_uart, _, restored, restored_store = services("rolling-b")
        self.assertEqual(restored_uart.flow_learning_state, stored["learning_state"])
        self.assertEqual(flow_learning.encode(restored.pump_flow._pump_flow_archive),
                         stored["learning_archive"])
        import struct
        smaller = dict(stored["settings"], learning_window_shots=1)
        for name in ("drive_exponent", "pressure_coefficient_per_bar"):
            smaller[name] = struct.unpack("<f", struct.pack("<f", smaller[name]))[0]
        restored.pump_flow._pump_flow_update_direct("rolling-b", "test", "window",
            restored_uart.flow_revision, smaller)
        self.assertTrue(restored_store.preferences.process_target_flow_pending())
        self.assertEqual(restored_uart.flow_learning_state["completed_shots"], 1)
        self.assertEqual(len(restored.pump_flow._pump_flow_archive["shots"]), 3)
        edited = dict(restored.pump_flow._pump_flow_initial_settings, drive_exponent=2.3)
        restored.pump_flow._pump_flow_update_direct("rolling-b", "test", "manual",
            restored_uart.flow_revision, edited)
        self.assertTrue(restored_store.preferences.process_target_flow_pending())
        self.assertEqual(restored.pump_flow._pump_flow_archive["shots"], [])
        self.assertEqual(restored.pump_flow._pump_flow_archive["prior"][0], 2.3)

    def test_late_learning_handoff_retries_idle_fence_and_rejects_stale_revision(self):
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "late-learning",
            production_native_driver_builder()(uart))
        control = ControlService(transport)
        persistence = BrewTemperatureService(control, transport,
            storage=NVSConfigStorage(lambda: TargetFlowMemoryNVS({})),
            start_worker=False)
        control.restore_target_flow_settings()
        uart.flow_shot_revision = uart.flow_revision
        # No terminal handoff yet: no persistence or invented evidence.
        control.pump_flow._persist_learned_flow_after_shot(
            transport.pump_strength_status(),
            control.pump_flow._pump_flow_initial_settings)
        self.assertEqual(persistence.preferences._target_flow_pending_jobs, [])
        uart.flow_learning_completed_shot_id = "late"
        uart.flow_learning_completed_revision = uart.flow_revision
        uart.flow_summaries["late"] = flow_summary()
        original = transport.pump_flow_learning_commit
        def start_during_fit(*args):
            uart.flow_shot_active = True
            return original(*args)
        with mock.patch.object(transport, "pump_flow_learning_commit", start_during_fit):
            control.pump_flow._persist_learned_flow_after_shot(
                transport.pump_strength_status(),
                control.pump_flow._pump_flow_initial_settings)
        self.assertEqual(control.pump_flow._pump_flow_archive["shots"], [])
        self.assertEqual(persistence.preferences._target_flow_pending_jobs, [])
        uart.flow_shot_active = False
        control.pump_flow._persist_learned_flow_after_shot(
            transport.pump_strength_status(),
            control.pump_flow._pump_flow_initial_settings)
        self.assertEqual(len(persistence.preferences._target_flow_pending_jobs), 1)
        self.assertTrue(persistence.preferences.process_target_flow_pending())
        uart.flow_learning_completed_shot_id = "stale"
        uart.flow_learning_completed_revision = uart.flow_revision
        uart.flow_summaries["stale"] = flow_summary()
        uart.flow_revision += 1
        control.pump_flow._persist_learned_flow_after_shot(
            transport.pump_strength_status(),
            control.pump_flow._pump_flow_initial_settings)
        self.assertEqual(len(control.pump_flow._pump_flow_archive["shots"]), 1)
        self.assertEqual(persistence.preferences._target_flow_pending_jobs, [])

    def test_no_learning_completion_consumes_edge_without_repeated_save(self):
        nvs_state = {}
        uart = CoffeeUartStub()
        flow_events = []
        uart.control_owner_wake = lambda: None
        uart.control_owner_wait = lambda _timeout: (
            flow_events.pop(0) if flow_events else False)
        transport = NativeTransport({}, "a" * 64, "empty-learning",
            production_native_driver_builder()(uart))
        control = ControlService(transport)
        persistence = BrewTemperatureService(control, transport,
            storage=NVSConfigStorage(
                lambda: TargetFlowMemoryNVS(nvs_state)), start_worker=False)
        control.restore_target_flow_settings()
        control.machine_data.dispatch = lambda limit: {"delivered": 0}
        control._ensure_output_stop = lambda: None
        control.owner_started()
        uart.flow_shot_active = True
        uart.flow_shot_id = "no-learning-shot"
        uart.flow_shot_revision = uart.flow_revision
        status_reads_before_step = sum(
            name == "pump_strength_status" for name, _args in uart.calls)
        control.step(16)
        status_reads = sum(name == "pump_strength_status"
                           for name, _args in uart.calls)
        self.assertEqual(control.pump_flow._pump_flow_last_learned_save_shot_id, None)
        self.assertEqual(status_reads, status_reads_before_step)
        uart.flow_shot_active = False
        uart.flow_shot_id = None
        uart.flow_learning_completed_shot_id = "no-learning-shot"
        uart.flow_learning_completed_revision = uart.flow_revision
        flow_events.append(True)  # completed-fit flag returned by native wait
        self.assertTrue(control._wait_for_owner_work())
        control.step(16)
        self.assertEqual(sum(name == "pump_strength_status"
                             for name, _args in uart.calls), status_reads + 1)
        self.assertEqual(control.pump_flow._pump_flow_last_learned_save_shot_id,
                         "no-learning-shot")
        control.step(16)  # no repeated monitor after the completion was consumed
        self.assertEqual(sum(name == "pump_strength_status"
                             for name, _args in uart.calls), status_reads + 1)
        self.assertEqual(persistence.preferences._target_flow_pending_jobs, [])
        self.assertNotIn("flow_cfg_ver", nvs_state)
        self.assertNotIn("flow_pst_ver", nvs_state)

    def test_target_flow_corrupt_storage_is_reported_and_preserved(self):
        nvs_state = {"flow_cfg_ver": 9, "flow_cfg_blob": b'{"version":9}'}
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "boot-corrupt-flow",
            production_native_driver_builder()(uart))
        control = ControlService(transport)
        storage = NVSConfigStorage(lambda: TargetFlowMemoryNVS(nvs_state))
        persistence = BrewTemperatureService(control, transport,
            storage=storage, start_worker=False)
        initial = control.pump_flow_snapshot()
        self.assertEqual(initial["settings_persistence_state"], "corrupt")
        before = dict(nvs_state)

        flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        flow_settings.update({"enabled": False, "delay_ms": 700})
        updated = control.pump_flow._pump_flow_update_direct(
            "boot-corrupt-flow", "browser-a", "flow-corrupt", 0,
            flow_settings)
        self.assertFalse(updated["enabled"])
        self.assertEqual(updated["result"]["state"], "failed")
        self.assertEqual(updated["settings_persistence_state"], "corrupt")
        self.assertEqual(nvs_state, before)
        self.assertFalse(persistence.preferences.process_target_flow_pending())

    def test_target_flow_unavailable_storage_is_reported_without_write(self):
        class UnavailableReadNVS(TargetFlowMemoryNVS):
            def get_i32(self, key):
                raise OSError(5, "injected EIO")

            def get_blob(self, key, buffer):
                raise OSError(5, "injected EIO")

        nvs_state = {"flow_cfg_ver": 1,
                     "flow_cfg_blob":
                         b'{"version":1,"enabled":false,"delay_ms":900}'}
        uart = CoffeeUartStub()
        transport = NativeTransport({}, "a" * 64, "boot-unavailable-flow",
            production_native_driver_builder()(uart))
        control = ControlService(transport)
        storage = NVSConfigStorage(lambda: UnavailableReadNVS(nvs_state))
        persistence = BrewTemperatureService(control, transport,
            storage=storage, start_worker=False)
        self.assertEqual(control.pump_flow_snapshot()[
            "settings_persistence_state"], "unavailable")
        before = dict(nvs_state)
        flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        flow_settings.update({"enabled": False, "delay_ms": 650})
        result = control.pump_flow._pump_flow_update_direct(
            "boot-unavailable-flow", "browser-a", "flow-unavailable", 0,
            flow_settings)
        self.assertEqual(result["result"]["state"], "failed")
        self.assertEqual(result["settings_persistence_state"], "unavailable")
        self.assertEqual(nvs_state, before,
                         "an unreadable saved Off preference cannot be overwritten")
        self.assertFalse(persistence.preferences.process_target_flow_pending())

    def test_graph_mask_is_committed_by_the_existing_storage_worker(self):
        class CountingNVS(MemoryNVS):
            def set_i32(self, key, value):
                super().set_i32(key, value)
                if key == GRAPH_MASK_KEY:
                    self.state["graph_mask_write_count"] = \
                        self.state.get("graph_mask_write_count", 0) + 1

        nvs_state = {}
        storage = NVSConfigStorage(lambda: CountingNVS(nvs_state))

        def make_settings(runtime_id, selected_storage=storage):
            uart = CoffeeUartStub()
            driver = production_native_driver_builder()(uart)
            transport = NativeTransport({}, "a" * 64, runtime_id, driver)
            control = ControlService(transport)
            settings = BrewTemperatureService(control, transport,
                storage=selected_storage, runtime_id=runtime_id,
                start_worker=False)
            return settings

        settings = make_settings("graph-runtime-a")
        initial = settings.graph_settings_snapshot()
        self.assertEqual((initial["mask"], initial["revision"], initial["state"]),
                         (31, 0, "absent"))
        receipt = settings.submit_graph_mask_update(
            "graph-request-a", 0, 0, "graph-runtime-a")
        self.assertEqual(receipt["state"], "queued")
        pending = settings.graph_settings_snapshot()
        self.assertEqual((pending["mask"], pending["state"]), (31, "pending"))
        self.assertTrue(settings.preferences.process_graph_mask_pending())
        committed = settings.graph_settings_snapshot()
        self.assertEqual((committed["mask"], committed["revision"],
                          committed["state"]), (0, 1, "valid"))
        self.assertEqual(nvs_state["graph_mask_write_count"], 1)
        duplicate = settings.submit_graph_mask_update(
            "graph-request-a", 0, 0, "graph-runtime-a")
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(nvs_state["graph_mask_write_count"], 1)

        no_op = settings.submit_graph_mask_update(
            "graph-request-b", 0, 1, "graph-runtime-a")
        self.assertEqual(no_op["state"], "completed")
        self.assertEqual(nvs_state["graph_mask_write_count"], 1,
                         "an unchanged mask does not write NVS")
        with self.assertRaises(BrewTemperatureError) as stale:
            settings.submit_graph_mask_update(
                "graph-request-stale", 31, 0, "graph-runtime-a")
        self.assertEqual(stale.exception.code, "stale_graph_settings_revision")

        restarted = make_settings("graph-runtime-b")
        self.assertEqual(restarted.graph_settings_snapshot()["mask"], 0)
        nvs_state[GRAPH_MASK_KEY] = 32
        corrupt = make_settings("graph-runtime-c").graph_settings_snapshot()
        self.assertEqual((corrupt["mask"], corrupt["state"]), (31, "corrupt"))

        class UnknownStorage(NVSConfigStorage):
            def save_graph_mask(self, _mask):
                return {"state": "unknown", "error": "injected lost readback",
                        "readback": {"state": "unavailable", "mask": 31,
                                     "error": "readback unavailable"}}

        unknown = make_settings("graph-runtime-u",
            UnknownStorage(lambda: MemoryNVS({})))
        unknown.submit_graph_mask_update(
            "graph-request-unknown", 4, 0, "graph-runtime-u")
        self.assertTrue(unknown.preferences.process_graph_mask_pending())
        snapshot = unknown.graph_settings_snapshot()
        self.assertEqual((snapshot["mask"], snapshot["state"],
                          snapshot["job"]["state"]), (31, "unknown", "unknown"))

    def test_output_stop_settings_persist_across_fresh_owners(self):
        nvs_state = {}
        storage = NVSConfigStorage(lambda: MemoryNVS(nvs_state))

        def make_owner(runtime_id, selected_scale=None):
            uart = CoffeeUartStub()
            driver = production_native_driver_builder()(uart)
            transport = NativeTransport({}, "a" * 64, runtime_id, driver)
            control = ControlService(transport)
            settings = BrewTemperatureService(control, transport,
                storage=storage, runtime_id=runtime_id, start_worker=False)
            control.owner_started()
            reads = [0]

            def scale_status():
                reads[0] += 1
                return selected_scale() if callable(selected_scale) else {}

            self.assertTrue(control.bind_output_stop_scale_provider(scale_status))
            return control, settings, reads

        service, settings, scale_reads = make_owner("boot-a")
        initial = service.output_stop_snapshot()
        self.assertTrue(initial["enabled"])
        self.assertEqual(initial["runout_g"], 0.0)
        self.assertEqual(initial["delay_ms"], 500)
        self.assertEqual(initial["settings_persistence_state"], "default")

        first_args = ("boot-a", "browser-a", "settings-1", 0, True, 6.0, 750)
        queued = service.output_stop_update(*first_args)
        self.assertEqual(queued["result"]["state"], "pending")
        self.assertEqual(queued["runout_g"], 0.0,
                         "live settings wait for the off-owner save")
        pending_reads = scale_reads[0]
        service.step(16)
        self.assertGreater(scale_reads[0], pending_reads,
                         "the policy owner continues stepping while NVS work is queued")
        self.assertEqual(service.output_stop_snapshot()["requests"][0]["state"],
                         "pending")

        self.assertTrue(settings.preferences.process_output_stop_pending())
        self.assertEqual(service.process_owner_request(),
                         "output_stop_persist_completion")
        first = service.output_stop_snapshot()
        self.assertEqual(first["requests"][0]["state"], "accepted")
        self.assertTrue(first["enabled"])
        self.assertEqual(first["runout_g"], 6.0)
        self.assertEqual(first["delay_ms"], 750)
        first_write_count = nvs_state["stop_write_count"]
        duplicate = service.output_stop_update(*first_args)
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(nvs_state["stop_write_count"], first_write_count,
                         "duplicate request does not replay the durable mutation")

        restarted, restarted_settings, _reads = make_owner("boot-b")
        restored = restarted.output_stop_snapshot()
        self.assertTrue(restored["enabled"])
        self.assertEqual((restored["runout_g"], restored["delay_ms"]),
                         (6.0, 750))
        restored_policy = restarted._ensure_output_stop()
        self.assertEqual((restored_policy.enabled, restored_policy.runout_cg,
                          restored_policy.delay_ms), (True, 600, 750))
        active_candidate = {"shot_id": "active-shot"}
        restored_policy._candidate = active_candidate
        second_args = ("boot-b", "browser-a", "settings-2", 0,
                       False, 7.0, 250)
        pending_disable = restarted.output_stop_update(*second_args)
        self.assertEqual(pending_disable["result"]["state"], "pending")
        self.assertTrue(restored_policy.enabled)
        self.assertIs(restored_policy._candidate, active_candidate,
                      "disable takes effect after durable save completes")
        self.assertTrue(restarted_settings.preferences.process_output_stop_pending())
        restarted.process_owner_request()
        self.assertFalse(restored_policy.enabled)
        self.assertIsNone(restored_policy._candidate,
                          "disable clears the active stop candidate immediately")
        self.assertEqual(restarted.output_stop_snapshot()["requests"][0]["state"],
                         "accepted")

        after_disable, _settings, _reads = make_owner("boot-c")
        disabled = after_disable.output_stop_snapshot()
        self.assertFalse(disabled["enabled"])
        self.assertEqual((disabled["runout_g"], disabled["delay_ms"]),
                         (7.0, 250))

    def test_output_stop_save_failure_and_unknown_are_observable_and_not_replayed(self):
        class FaultingStorage:
            def __init__(self, base, uncertain):
                self.base = base
                self.uncertain = uncertain
                self.writes = 0

            def __getattr__(self, name):
                return getattr(self.base, name)

            def save_output_stop_settings(self, _settings):
                self.writes += 1
                raise BrewTemperatureStorageError(
                    "output_stop_settings_outcome_unknown" if self.uncertain else
                    "output_stop_settings_write_failed", "injected save failure",
                    self.uncertain)

        for uncertain in (False, True):
            with self.subTest(uncertain=uncertain):
                nvs_state = {}
                storage = FaultingStorage(
                    NVSConfigStorage(lambda: MemoryNVS(nvs_state)), uncertain)
                uart = CoffeeUartStub()
                driver = production_native_driver_builder()(uart)
                transport = NativeTransport({}, "a" * 64, "boot-fail", driver)
                service = ControlService(transport)
                settings = BrewTemperatureService(service, transport,
                    storage=storage, runtime_id="boot-fail", start_worker=False)
                service.owner_started()
                service.bind_output_stop_scale_provider(lambda: {})
                args = ("boot-fail", "browser-a", "settings-fail", 0,
                        False, 4.0, 1000)
                service.output_stop_update(*args)
                settings.preferences.process_output_stop_pending()
                service.process_owner_request()
                current = service.output_stop_snapshot()
                self.assertTrue(current["enabled"],
                                "rejected persistence leaves live settings unchanged")
                self.assertEqual((current["runout_g"], current["delay_ms"]),
                                 (0.0, 500))
                self.assertEqual(current["requests"][0]["state"],
                                 "unknown" if uncertain else "failed")
                if uncertain:
                    self.assertEqual(current["settings_persistence_state"],
                                     "unknown")
                duplicate = service.output_stop_update(*args)
                self.assertTrue(duplicate["duplicate"])
                self.assertEqual(storage.writes, 1,
                                 "failed or unknown request ids are not replayed")

    def test_output_stop_revision_exhaustion_is_rejected_before_storage_queue(self):
        nvs_state = {}
        storage = NVSConfigStorage(lambda: MemoryNVS(nvs_state))
        uart = CoffeeUartStub()
        driver = production_native_driver_builder()(uart)
        transport = NativeTransport({}, "a" * 64, "boot-exhausted", driver)
        service = ControlService(transport)
        settings = BrewTemperatureService(service, transport, storage=storage,
            runtime_id="boot-exhausted", start_worker=False)
        service.owner_started()
        service.bind_output_stop_scale_provider(lambda: {})
        policy = service._ensure_output_stop()
        policy.revision = 0x7ffffffe
        with self.assertRaises(ControlError) as exhausted:
            service.output_stop_update("boot-exhausted", "browser-a",
                "settings-exhausted", policy.revision, True, 2.0, 750)
        self.assertEqual(exhausted.exception.code,
                         "output_stop_revision_exhausted")
        self.assertIsNone(settings.preferences._output_stop_pending)
        self.assertEqual(nvs_state.get("stop_write_count", 0), 0,
                         "revision fencing happens before the NVS queue")

    def test_control_owner_steps_while_output_stop_nvs_write_is_blocked(self):
        class BlockingStorage:
            def __init__(self, base):
                self.base = base
                self.started = threading.Event()
                self.release = threading.Event()
                self.write_thread = None

            def __getattr__(self, name):
                return getattr(self.base, name)

            def save_output_stop_settings(self, values):
                self.write_thread = threading.get_ident()
                self.started.set()
                if not self.release.wait(2):
                    raise BrewTemperatureStorageError(
                        "output_stop_settings_write_failed",
                        "test write was not released")
                return self.base.save_output_stop_settings(values)

        nvs_state = {}
        storage = BlockingStorage(
            NVSConfigStorage(lambda: MemoryNVS(nvs_state)))
        uart = CoffeeUartStub()
        driver = production_native_driver_builder()(uart)
        transport = NativeTransport({}, "a" * 64, "boot-blocked", driver)
        service = ControlService(transport)
        # CPython rejects the MCU's 8 KiB request. Emulate only that platform
        # setting; keep a real host worker and the blocked NVS write below.
        with mock.patch("firmware.brew_temperature_runtime._thread.stack_size",
                        return_value=0):
            settings = BrewTemperatureService(service, transport, storage=storage,
                runtime_id="boot-blocked", start_worker=True)
        self.assertTrue(settings.storage_worker_state.started,
                        settings.storage_worker_state.error)
        service.owner_started()
        scale_reads = [0]

        def scale_status():
            scale_reads[0] += 1
            return {}

        service.bind_output_stop_scale_provider(scale_status)
        submit = settings.submit_output_stop_settings

        def checked_submit(*args):
            self.assertEqual(service._control_api_depth, 0,
                             "the control serialization lock is released before queueing storage work")
            return submit(*args)

        settings.submit_output_stop_settings = checked_submit
        args = ("boot-blocked", "browser-a", "settings-blocked", 0,
                True, 3.0, 800)
        try:
            receipt = service.output_stop_update(*args)
            self.assertEqual(receipt["result"]["state"], "pending")
            self.assertTrue(storage.started.wait(1),
                            "the existing storage worker reached the NVS write")
            before = scale_reads[0]
            service.step(16)
            self.assertGreater(scale_reads[0], before,
                               "the production policy owner steps during the blocked NVS write")
            self.assertEqual(service.output_stop_snapshot()["requests"][0]["state"],
                             "pending")
            self.assertNotEqual(storage.write_thread, service._owner_thread_id,
                                "NVS mutation runs on the existing settings worker")
        finally:
            storage.release.set()
        deadline = time.monotonic() + 1
        while time.monotonic() < deadline:
            service.process_owner_request()
            if service.output_stop_snapshot()["requests"][0]["state"] == "accepted":
                break
            time.sleep(0.001)
        self.assertEqual(service.output_stop_snapshot()["requests"][0]["state"],
                         "accepted")

    def test_fast_storage_completion_keeps_control_request_pending_until_finalize(self):
        class ImmediateStorage:
            def __init__(self, base, fail):
                self.base = base
                self.fail = fail

            def __getattr__(self, name):
                return getattr(self.base, name)

            def save_output_stop_settings(self, values):
                if self.fail:
                    raise BrewTemperatureStorageError(
                        "output_stop_settings_write_failed",
                        "injected immediate save failure")
                return self.base.save_output_stop_settings(values)

        for fail in (False, True):
            with self.subTest(fail=fail):
                nvs_state = {}
                storage = ImmediateStorage(
                    NVSConfigStorage(lambda: MemoryNVS(nvs_state)), fail)
                uart = CoffeeUartStub()
                driver = production_native_driver_builder()(uart)
                transport = NativeTransport({}, "a" * 64,
                    "boot-fast-fail" if fail else "boot-fast-save", driver)
                service = ControlService(transport)
                settings = BrewTemperatureService(service, transport,
                    storage=storage, runtime_id=transport.runtime_id,
                    start_worker=False)
                service.owner_started()
                service.bind_output_stop_scale_provider(lambda: {})
                settings.storage_worker_state.waiting = True
                worker_state = settings.storage_worker_state
                release = worker_state.release_token

                def complete_on_wake(token):
                    release(token)
                    if token:
                        self.assertTrue(settings.preferences.process_output_stop_pending())

                worker_state.release_token = complete_on_wake
                args = (transport.runtime_id, "browser-a", "settings-fast",
                        0, True, 2.0, 700)
                receipt = service.output_stop_update(*args)
                self.assertEqual(receipt["result"]["state"], "pending")
                self.assertEqual(receipt["requests"][0]["state"], "pending",
                    "storage completion before submit returns stays pending until owner finalization")
                self.assertIsNotNone(service._output_stop_pending)
                job = settings.output_stop_settings_snapshot()["job"]
                self.assertEqual(job["state"], "failed" if fail else "saved")

                self.assertEqual(service.process_owner_request(),
                                 "output_stop_persist_completion")
                finalized = service.output_stop_snapshot()
                self.assertEqual(finalized["requests"][0]["state"],
                                 "failed" if fail else "accepted")
                self.assertEqual(finalized["runout_g"], 0.0 if fail else 2.0)

    def test_output_stop_corrupt_and_unavailable_storage_are_visible(self):
        def unavailable_nvs():
            raise RuntimeError("NVS unavailable")

        corrupt_state = {
            "stop_cfg_ver": 1,
            "stop_cfg_blob": b"not a valid settings record",
        }
        for runtime_id, storage, expected_state in (
                ("boot-corrupt",
                 NVSConfigStorage(lambda: MemoryNVS(corrupt_state)), "corrupt"),
                ("boot-unavailable", NVSConfigStorage(unavailable_nvs),
                 "unavailable")):
            with self.subTest(state=expected_state):
                uart = CoffeeUartStub()
                driver = production_native_driver_builder()(uart)
                transport = NativeTransport({}, "a" * 64, runtime_id, driver)
                control = ControlService(transport)
                BrewTemperatureService(control, transport, storage=storage,
                    runtime_id=runtime_id, start_worker=False)
                control.bind_output_stop_scale_provider(lambda: {})
                status = control.output_stop_snapshot()
                self.assertEqual(status["settings_persistence_state"],
                                 expected_state)
                self.assertTrue(status["settings_persistence_error"])
                self.assertTrue(status["enabled"])
                self.assertEqual((status["runout_g"], status["delay_ms"]),
                                 (0.0, 500))

    def test_saved_settings_wait_for_restart_if_control_owner_fails_before_apply(self):
        nvs_state = {}
        storage = NVSConfigStorage(lambda: MemoryNVS(nvs_state))
        uart = CoffeeUartStub()
        driver = production_native_driver_builder()(uart)
        transport = NativeTransport({}, "a" * 64, "boot-before-apply", driver)
        service = ControlService(transport)
        settings = BrewTemperatureService(service, transport, storage=storage,
            runtime_id="boot-before-apply", start_worker=False)
        service.owner_started()
        service.bind_output_stop_scale_provider(lambda: {})
        args = ("boot-before-apply", "browser-a", "settings-before-apply",
                0, False, 5.0, 900)
        service.output_stop_update(*args)
        settings.preferences.process_output_stop_pending()
        service.owner_failed(RuntimeError("control owner stopped"))

        interrupted = service.output_stop_snapshot()
        self.assertEqual(interrupted["settings_persistence_state"],
                         "saved_pending")
        self.assertEqual(interrupted["requests"][0]["state"], "saved_pending")
        self.assertTrue(interrupted["enabled"],
                        "unapplied settings do not claim a live state change")
        self.assertEqual((interrupted["runout_g"], interrupted["delay_ms"]),
                         (0.0, 500))

        fresh_uart = CoffeeUartStub()
        fresh_driver = production_native_driver_builder()(fresh_uart)
        fresh_transport = NativeTransport({}, "a" * 64, "boot-after-apply", fresh_driver)
        fresh = ControlService(fresh_transport)
        BrewTemperatureService(fresh, fresh_transport, storage=storage,
            runtime_id="boot-after-apply", start_worker=False)
        fresh.bind_output_stop_scale_provider(lambda: {})
        restored = fresh.output_stop_snapshot()
        self.assertFalse(restored["enabled"])
        self.assertEqual((restored["runout_g"], restored["delay_ms"]),
                         (5.0, 900))

    def test_output_stop_reads_target_through_production_driver_builder(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        service = ControlService(transport)
        self.assertTrue(service.bind_output_stop_scale_provider(lambda: {}))
        policy = service._ensure_output_stop()
        self.assertIsInstance(policy, OutputStopPolicy)

        policy._candidate_for(
            {"shot_id": "pinoro-shot", "start_us": 10,
             "eligible": True, "has_delta": True, "delta_cg": 1200},
            {"identity": ("10:21:32:43:54:65", 1),
             "sample_generation": 1, "connection_generation": 1},
            stop_input_projection())

        self.assertIsNotNone(policy._candidate)
        self.assertEqual(policy._candidate["target_cg"], 4000)
        self.assertEqual(policy.snapshot()["target_g"], 40.0)
        self.assertNotIn(("shot_live_recipe", ()), coffee_uart.calls)

    def test_weight_stop_policy_admits_settings_and_observes_native_result(self):
        coffee_uart = CoffeeUartStub()
        submitted = []

        def brew_output_stop(*args):
            coffee_uart.calls.append(("brew_output_stop", args))
            submitted.append(args)
            return {"command_result": 0, "reason": "accepted"}

        coffee_uart.brew_output_stop = brew_output_stop
        transport = NativeTransport({}, "a" * 64, "boot-weight-stop",
            production_native_driver_builder()(coffee_uart))
        service = ControlService(transport)
        service.manual_control._native_brew_hold = {
            "session_id": "native-brew-session",
            "owner_id": 0x42525701,
        }
        scale = {
            "connected": True, "sample_valid": True, "sample_fresh": True,
            "selected_device": {"address": "10:21:32:43:54:65",
                                "address_type": 1},
            "sample_age_ms": 0, "sample_received_us": 999500,
            "sample_sequence": 7, "sample_generation": 1,
            "connection_generation": 1, "tare": {"request_id": 0},
        }
        coffee_uart.stop_input = stop_input_projection(
            now_us=1000000, shot_id="native-weight-shot",
            shot_start_us=950000, shot_delta_cg=4000,
            timer_state=3, target_g=40.0)
        policy = OutputStopPolicy(transport, lambda: scale,
            publish_snapshot=service._publish_output_stop)
        machine, data, projection, normalized_scale = policy._read_stop_inputs()
        self.assertIsNotNone(machine)
        shot = policy._shot_values(data)
        policy._candidate_for(shot, normalized_scale, projection)
        self.assertEqual(policy._candidate["run_generation"], 3)
        self.assertEqual(policy._candidate["lifecycle_epoch"], 5)

        self.assertEqual(submitted, [(
            True, "native-weight-shot", 3, 5, 0, 500, 0, 1, 1, 4000, 5000)],
            "state=%r candidate=%r calls=%r" %
            (policy.snapshot(), policy._candidate, coffee_uart.calls))
        coffee_uart.brew_live_status = {
            "output_stop_shot_id": "native-weight-shot", "output_stop_state": 2,
            "output_stop_decision_us": 1000000, "output_stop_output_cg": 4000,
            "output_stop_predicted_mcg": None, "output_stop_flow_cg_s": 0,
            "output_stop_scale_generation": 1, "output_stop_scale_sequence": 7,
            "output_stop_scale_received_us": 999500}
        policy._observe_native()
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "requested")
        self.assertEqual(
            [name for name, _args in coffee_uart.calls
             if name in ("brew_weight_stop", "brew_output_stop", "control_service")],
            ["brew_output_stop"])

    def test_stop_policy_reads_scale_before_real_native_driver_projection(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        service = ControlService(transport)
        calls = []
        scale = {
            "connected": True, "sample_valid": True, "sample_fresh": True,
            "selected_device": {"address": "10:21:32:43:54:65",
                                "address_type": 1},
            "sample_age_ms": 0, "sample_received_us": 999700,
            "sample_sequence": 8, "sample_generation": 1,
            "connection_generation": 1, "tare": {"request_id": 0},
        }
        self.assertTrue(service.bind_output_stop_scale_provider(
            lambda: (calls.append("scale"), scale)[1]))
        policy = service._ensure_output_stop()
        self.assertIsInstance(policy, OutputStopPolicy)
        machine, data, projection, normalized_scale = policy._read_stop_inputs()
        self.assertEqual(calls, ["scale"])
        self.assertEqual(coffee_uart.calls[-1], ("stop_input_snapshot", ()))
        self.assertEqual(projection["target_output_g"], 40.0)
        self.assertEqual(normalized_scale["sample_sequence"], 8)
        self.assertEqual(normalized_scale["native_sample_sequence"], 7)
        self.assertEqual(machine["timer_state"], "shot")
        self.assertEqual(data["shot_live_id"], "pinoro-shot")
        self.assertFalse(any(name in ("machine_events", "snapshot", "data_status")
                             for name, _args in coffee_uart.calls))

    def test_auto_stop_admission_precedes_frame_selection_and_rejection_cancels(self):
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(c_compiler)
        source = read_native_source((ROOT / "firmware/native_transport/coffee_uart.c"))
        start = source.index("static bool control_auto_stop_program_valid(")
        end = source.index(
            "static coffee_uart_control_native_error_t "
            "coffee_uart_control_service_native(", start)
        admission_helpers = source[start:end]
        handler_end = source.index(
            "\nstatic coffee_uart_control_native_error_t "
            "coffee_uart_control_inject_native(", end)
        handler = source[end:handler_end]
        cancel_start = source.index(
            "bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id) {")
        cancel_end = source.index("\nbool coffee_uart_preinfusion_update(", cancel_start)
        cancel = source[cancel_start:cancel_end]
        types_end = source.index("typedef void (*coffee_uart_control_revoke_fn)")
        types_start = source.rindex("typedef enum {", 0, types_end)
        handler_types = source[types_start:types_end]
        receipt_start = source.index("static coffee_control_request_result_t control_receipt_begin(")
        receipt = source[receipt_start:source.index("\n}", receipt_start) + 2]
        harness = r'''
#include "control_core.h"
#include "builtin_protocol.h"
#include "brew_runtime.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static coffee_control_core_t s_core;
#define COFFEE_CONTROL_CORE s_core
typedef void *SemaphoreHandle_t;
typedef int BaseType_t;
static const BaseType_t pdTRUE = 1;
static const uint32_t portMAX_DELAY = UINT32_MAX;
static bool s_control_lock_held;
struct FakeCoffeeUart {
    SemaphoreHandle_t control_lock;
    coffee_control_core_t *control_core;
    coffee_control_request_ledger_t control_ledger;
} coffee_uart = {};
BaseType_t xSemaphoreTake(SemaphoreHandle_t lock, uint32_t timeout) {
    assert(lock == coffee_uart.control_lock && timeout == portMAX_DELAY);
    assert(!s_control_lock_held);
    s_control_lock_held = true;
    return 1;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t lock) {
    assert(lock == coffee_uart.control_lock && s_control_lock_held);
    s_control_lock_held = false;
    return 1;
}
void control_sync_owned_mask_locked(void) {
    assert(s_control_lock_held);
}
static bool s_admit_result;
static uint32_t s_admit_calls;
static uint64_t s_now_us = 2000;
uint64_t esp_timer_get_time(void) { return s_now_us; }
bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us);
static bool control_session_matches_locked(const char *id) {
    assert(s_control_lock_held);
    return strcmp(id, "service-session") == 0;
}
static bool control_claim_pending_begin(uint8_t mask) { return mask != 0; }
static bool control_claim_pending_end(uint8_t mask) { return mask != 0; }
static bool settle_frames(uint8_t mask) { return mask != 0 && !s_control_lock_held; }
static bool control_request_fingerprint(uint8_t op, const uint8_t *meta, size_t meta_len,
        const uint8_t *payload, size_t bytes, uint8_t digest[32]) {
    assert(meta == NULL && meta_len == 0 && bytes == 1);
    memset(digest, 0, 32);
    digest[0] = op;
    digest[1] = payload[0];
    return true;
}
static void coffee_data_plane_pump_strength_startup_notify(void) {}
''' + "\n".join((handler_types, receipt, admission_helpers, cancel, handler)) + r'''

bool coffee_data_plane_pump_strength_auto_stop_admit(
    const char *shot_id, uint32_t owner_id, uint32_t run_generation,
    uint32_t lifecycle_epoch, uint64_t admitted_us) {
    assert(s_control_lock_held);
    ++s_admit_calls;
    return s_admit_result && strcmp(shot_id, "shot-a") == 0 &&
        owner_id == 3 && run_generation == 17 && lifecycle_epoch == 5 &&
        admitted_us >= 1500;
}

static void fill_control_descriptor(coffee_control_descriptor_t *out) {
    const coffee_builtin_frame_descriptor_t *frame =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    memset(out, 0, sizeof(*out));
    out->length = frame->length;
    out->header = frame->header;
    out->checksum_start = frame->checksum_start;
    out->checksum_end = frame->checksum_end;
    out->checksum_offset = frame->checksum_offset;
    out->checksum_mask = frame->checksum_mask;
    out->hold_us = frame->hold_us;
    memcpy(out->editable_mask, frame->editable_mask, frame->length);
}

static void make_request(coffee_control_service_request_t *request) {
    const coffee_builtin_signal_descriptor_t *button =
        coffee_builtin_signal_descriptor(COFFEE_BUILTIN_SIGNAL_BREW_BUTTON);
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {};
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES] = {};
    bool enabled[COFFEE_TRANSPORT_PORTS] = {};
    fill_control_descriptor(&descriptors[COFFEE_DIR_GICAR_TO_LCC]);
    masks[COFFEE_DIR_GICAR_TO_LCC][button->offset] = button->mask;
    enabled[COFFEE_DIR_GICAR_TO_LCC] = true;
    assert(coffee_control_service_claim(&COFFEE_CONTROL_CORE, "service-session",
        3, enabled, descriptors, masks, 1100, 1000) == COFFEE_CONTROL_OK);

    memset(request, 0, sizeof(*request));
    request->operation = COFFEE_CONTROL_SERVICE_PROGRAM;
    request->owner_id = 3;
    request->direction = COFFEE_DIR_GICAR_TO_LCC;
    request->enabled[request->direction] = true;
    request->descriptors[request->direction] = descriptors[request->direction];
    request->step_count = 1;
    request->steps[0].duration_frames = 1;
    request->steps[0].values[button->offset] = button->mask;
    request->auto_stop = true;
    request->auto_stop_run_generation = 17;
    request->auto_stop_lifecycle_epoch = 5;
    memcpy(request->auto_stop_shot_id, "shot-a", sizeof("shot-a"));
}

static bool feed_gicar(coffee_control_core_t *core, uint64_t *clock,
                       bool expect_pulse, uint32_t expected_owner) {
    const coffee_builtin_frame_descriptor_t *descriptor =
        coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
    uint8_t frame[COFFEE_BUILTIN_FRAME_GICAR_REPLY_LENGTH] = {};
    frame[0] = descriptor->header;
    frame[descriptor->checksum_offset] = 0x01;
    coffee_control_event_t event = {};
    bool consumed = false;
    for (unsigned i = 0; i < sizeof(frame); ++i) {
        const bool ready = coffee_control_feed_byte(core,
            COFFEE_DIR_GICAR_TO_LCC, frame[i], (*clock)++, &event,
            &consumed);
        if (i + 1U < sizeof(frame)) {
            if (ready || !consumed) return false;
        } else if (!ready || !consumed) {
            return false;
        }
    }
    const coffee_builtin_signal_descriptor_t *button =
        coffee_builtin_signal_descriptor(COFFEE_BUILTIN_SIGNAL_BREW_BUTTON);
    if (expect_pulse) {
        if (!event.service_action || event.service_owner_count != 1 ||
            event.service_owner_ids[0] != expected_owner ||
            (event.output[button->offset] & button->mask) != button->mask ||
            !coffee_control_authorize_event(core, &event, *clock)) return false;
        coffee_control_complete_event(core, &event);
        return true;
    }
    return !event.service_action && event.service_owner_count == 0 &&
        (event.output[button->offset] & button->mask) == 0;
}

static void init_core(void) {
    coffee_control_core_init(&COFFEE_CONTROL_CORE);
    assert(coffee_control_request_ledger_reset(&coffee_uart.control_ledger, "service-session"));
    coffee_uart.control_lock = (SemaphoreHandle_t)(uintptr_t)1;
    coffee_uart.control_core = &s_core;
    assert(coffee_control_open_with_role(&COFFEE_CONTROL_CORE,
        "service-session", "runtime-a", "profile-a", 1, 1000, 60000,
        true) == COFFEE_CONTROL_OK);
}

static coffee_control_request_receipt_t submit(const coffee_control_service_request_t *request) {
    const uint8_t payload[] = {7};
    coffee_control_request_receipt_t receipt = {};
    assert(coffee_uart_control_service_native("service-session", 1, request, payload,
        sizeof(payload), settle_frames, &receipt) == COFFEE_UART_CONTROL_NATIVE_OK);
    assert(!s_control_lock_held);
    return receipt;
}

int main(void) {
    coffee_control_service_request_t request = {};
    uint64_t clock = 1500;
    init_core();
    make_request(&request);
    s_admit_result = true;
    s_admit_calls = 0;
    s_now_us = clock;
    assert(submit(&request).control_result == COFFEE_CONTROL_OK);
    assert(s_admit_calls == 1);
    assert(feed_gicar(&COFFEE_CONTROL_CORE, &clock, true, 3));
    assert(feed_gicar(&COFFEE_CONTROL_CORE, &clock, false, 0));

    init_core();
    make_request(&request);
    s_admit_result = true;
    s_admit_calls = 0;
    assert(submit(&request).control_result == COFFEE_CONTROL_OK);
    assert(s_admit_calls == 1);
    s_now_us = 1600;
    assert(coffee_uart_control_auto_stop_cancel(3));
    assert(!s_control_lock_held);
    clock = 1700;
    assert(feed_gicar(&COFFEE_CONTROL_CORE, &clock, false, 0));

    init_core();
    make_request(&request);
    s_admit_result = false;
    s_admit_calls = 0;
    assert(submit(&request).control_result == COFFEE_CONTROL_ERR_INVALID);
    assert(s_admit_calls == 1);
    clock = 1700;
    assert(feed_gicar(&COFFEE_CONTROL_CORE, &clock, false, 0));

    init_core();
    make_request(&request);
    s_admit_result = true;
    s_admit_calls = 0;
    const coffee_control_request_receipt_t first = submit(&request);
    const coffee_control_request_receipt_t duplicate = submit(&request);
    assert(first.control_result == COFFEE_CONTROL_OK && duplicate.duplicate);
    assert(s_admit_calls == 1 && duplicate.generation == first.generation);
    puts("PASS native auto-stop admission, rejection cancellation, and duplicate receipt");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-auto-stop-admission-") as work:
            work = Path(work)
            harness_path = work / "auto-stop-admission.c"
            executable = work / "auto-stop-admission"
            harness_path.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                c_compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(harness_path),
                str(ROOT / "firmware/native_transport/control_core.c"),
                "-o", str(executable)], cwd=ROOT, text=True,
                capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                text=True, capture_output=True, timeout=30)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            self.assertIn("PASS native auto-stop admission", completed.stdout)

    def test_not_ready_diagnostic_waits_for_a_current_observation(self):
        coffee_uart = CoffeeUartStub()
        coffee_uart.stop_input = {
            "ready": False, "run_generation": 3, "lifecycle_epoch": 5,
            "publication_generation": 10, "telemetry_gap_generation": 3,
            "admission_us": 900000, "read_us": 1000100,
        }
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        service = ControlService(transport)
        scale = {
            "connected": True, "sample_valid": True, "sample_fresh": True,
            "selected_device": {"address": "10:21:32:43:54:65",
                                "address_type": 1},
            "sample_age_ms": 0, "sample_received_us": 999700,
            "sample_sequence": 8, "sample_generation": 1,
            "connection_generation": 1, "tare": {"request_id": 0},
        }
        service.bind_output_stop_scale_provider(lambda: scale)
        policy = service._ensure_output_stop()
        policy.wait_for_idle = False
        policy._candidate = {
            "shot_id": "shot-with-gap", "run_generation": 3,
            "lifecycle_epoch": 5, "telemetry_gap_generation": 2,
        }
        claims = []
        service.claim = lambda *_args, **_kwargs: claims.append(True)
        machine, data, diagnostic, normalized_scale = policy._read_stop_inputs()
        self.assertIsNone(machine)
        self.assertIsNone(data)
        self.assertIsNone(normalized_scale)
        self.assertEqual(set(diagnostic), {
            "ready", "run_generation", "lifecycle_epoch",
            "publication_generation", "telemetry_gap_generation",
            "admission_us", "read_us"})
        policy._evaluate()
        self.assertEqual(policy.snapshot()["state"], "waiting_for_fresh_machine")
        self.assertEqual(policy._candidate["shot_id"], "shot-with-gap")
        self.assertEqual(claims, [])

        # The same native admission continues across a delayed publication.
        coffee_uart.stop_input = stop_input_projection()
        coffee_uart.stop_input["shot_id"] = "shot-with-gap"
        policy._evaluate()
        self.assertEqual(policy._candidate["shot_id"], "shot-with-gap")
        self.assertEqual(claims, [])

    def test_missed_run_change_requires_new_idle_through_production_adapter(self):
        coffee_uart = CoffeeUartStub()
        coffee_uart.stop_input = stop_input_projection(
            now_us=1000000, timer_state=2, shot_phase=0, shot_id="",
            shot_start_us=0, shot_has_delta=False, shot_delta_cg=0)
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        service = ControlService(transport)
        now_us = 1000000
        scale = {
            "connected": True, "sample_valid": True, "sample_fresh": True,
            "selected_device": {"address": "10:21:32:43:54:65",
                                "address_type": 1},
            "sample_age_ms": 0, "sample_received_us": now_us - 300,
            "sample_sequence": 8, "sample_generation": 1,
            "connection_generation": 1, "tare": {"request_id": 0},
        }
        service.bind_output_stop_scale_provider(lambda: scale)
        owner_session = service._native_brew_session_for_arm(0x42525701)
        policy = service._ensure_output_stop()

        def weight_stop_calls():
            return [args for name, args in coffee_uart.calls
                    if name == "brew_output_stop" and args[0]]

        policy._evaluate()
        self.assertFalse(policy.wait_for_idle)

        # Run 3 stopped and run 4 started entirely between reads. The first
        # run-4 projection already contains a live shot below the target.
        coffee_uart.stop_input = stop_input_projection(
            now_us=2000000, admission_us=1900000, run_generation=4,
            lifecycle_epoch=6, publication_generation=1,
            shot_phase=1, shot_id="missed-run-shot", shot_start_us=1950000,
            timer_state=3, last_gicar_rx_us=1999000,
            last_lcc_rx_us=1998000, brew_button_rx_us=1999000,
            shot_has_delta=True, shot_delta_cg=3999,
            scale_received_us=1999500)
        scale["sample_received_us"] = 1999700
        scale["sample_sequence"] = 9
        policy._evaluate()
        self.assertTrue(policy.wait_for_idle)
        self.assertIsNone(policy._candidate)
        self.assertEqual(policy.snapshot()["state"], "waiting_for_idle")
        self.assertEqual(weight_stop_calls(), [])

        coffee_uart.stop_input.update({
            "read_us": 2100000, "shot_delta_cg": 4000,
            "shot_has_delta": True, "scale_received_us": 2099500,
            "publication_generation": 2,
        })
        scale["sample_received_us"] = 2099700
        scale["sample_sequence"] = 10
        policy._evaluate()
        self.assertTrue(policy.wait_for_idle)
        self.assertIsNone(policy._candidate)
        self.assertEqual(weight_stop_calls(), [])

        coffee_uart.stop_input = stop_input_projection(
            now_us=2200000, admission_us=1900000, run_generation=4,
            lifecycle_epoch=6, publication_generation=3,
            timer_state=2, shot_phase=0, shot_id="", shot_start_us=0,
            last_gicar_rx_us=2199000, last_lcc_rx_us=2198000,
            brew_button_rx_us=2199000, shot_has_delta=False,
            shot_delta_cg=0, scale_received_us=2199500)
        scale["sample_received_us"] = 2199700
        scale["sample_sequence"] = 11
        policy._evaluate()
        self.assertFalse(policy.wait_for_idle)

        # A distinct run-4 shot is eligible only after that fresh idle read.
        coffee_uart.stop_input = stop_input_projection(
            now_us=2300000, admission_us=1900000, run_generation=4,
            lifecycle_epoch=6, publication_generation=4,
            shot_phase=1, shot_id="new-run-shot", shot_start_us=2250000,
            timer_state=3, last_gicar_rx_us=2299000,
            last_lcc_rx_us=2298000, brew_button_rx_us=2299000,
            shot_has_delta=False, shot_delta_cg=0,
            scale_received_us=2299500)
        scale["sample_received_us"] = 2299700
        scale["sample_sequence"] = 12
        policy._evaluate()
        self.assertIsNotNone(policy._candidate)
        self.assertEqual(policy._candidate["shot_id"], "new-run-shot")
        self.assertEqual(weight_stop_calls(), [(
            True, "new-run-shot", 4, 6, 0, 500, 0, 1, 1, 4000, 5000)])

        coffee_uart.stop_input.update({
            "read_us": 2400000, "publication_generation": 5,
            "last_gicar_rx_us": 2399000, "last_lcc_rx_us": 2398000,
            "brew_button_rx_us": 2399000, "shot_has_delta": True,
            "shot_delta_cg": 4000, "scale_received_us": 2399500,
            "scale_sequence": 13,
        })
        scale["sample_received_us"] = 2399700
        scale["sample_sequence"] = 14
        policy._evaluate()
        self.assertEqual(weight_stop_calls(), [(
            True, "new-run-shot", 4, 6, 0, 500, 0, 1, 1, 4000, 5000)])

    def test_real_ble_scale_delta_flows_through_publisher_adapter_and_policy(self):
        from tools import test_shot_output as output_fixture
        output_fixture.setUpModule()
        self.addCleanup(output_fixture.tearDownModule)
        native = ROOT / "firmware" / "native_transport"
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(c_compiler)
        data_source = read_native_source("data_plane.cpp")
        telemetry_start = data_source.index("struct TelemetryState {")
        telemetry_end = data_source.index("\n};", telemetry_start) + len("\n};")
        telemetry_state = data_source[telemetry_start:telemetry_end]
        timer_start = data_source.index(
            "static void telemetry_reset_native_shot_timer(")
        timer_end = data_source.index(
            "\nstatic bool telemetry_machine_stop_observed(", timer_start)
        timer_code = data_source[timer_start:timer_end]
        stop_start = data_source.index(
            "static bool telemetry_machine_stop_observed(")
        stop_end = data_source.index(
            "\nstatic void __attribute__((unused)) flow_debug_snapshot_fill(",
            stop_start)
        stop_code = data_source[stop_start:stop_end]
        cleaning_window_start = data_source.index(
            "constexpr uint64_t kCleaningChordWindowUs =")
        cleaning_window_end = data_source.index(";", cleaning_window_start) + 1
        cleaning_start = data_source.index("void telemetry_expire_cleaning_edges(")
        cleaning_end = data_source.index("\nvoid telemetry_cleaning_lcc_gap(",
                                         cleaning_start)
        # The real telemetry owner advances qualification before publishing;
        # the publisher no longer expires cleaning edges itself.
        telemetry_state = data_source[cleaning_window_start:cleaning_window_end] + \
            "\n" + telemetry_state + "\n" + data_source[cleaning_start:cleaning_end]
        publish_start = data_source.index("void publish_shot_live_status(")
        publish_end = data_source.index(
            "\nconstexpr int kPumpStrengthTaskStackBytes", publish_start)
        publish_code = data_source[publish_start:publish_end]
        read_start = data_source.index(
            'extern "C" bool coffee_data_plane_stop_input_snapshot(')
        read_end = data_source.index(
            '\nextern "C" bool coffee_data_plane_machine_events(', read_start)
        read_code = data_source[read_start:read_end]
        ble_source = read_native_source((native / "coffee_ble.c"))
        format_start = ble_source.index("static void format_address(")
        format_end = ble_source.index("\n}", format_start) + 2
        format_code = ble_source[format_start:format_end]
        witness = r'''
#include "bookoo_scale.h"
#include "bookoo_scale_timer.h"
#include "coffee_ble.h"
#include "data_plane.h"
#include "gicar_egress_parser.hpp"
#include "brew_observations.hpp"
#include "brew_runtime.h"
#include "brew_safety.h"
#include "pump_strength_state.hpp"
#include "shot_recorder.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
struct BrewPumpDecisionScratch;
int s_lock = 0;
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
coffee_pump_strength_state_t s_pump_strength = {};
coffee_pump_flow_model_t s_pump_flow_model = {};
coffee_pump_flow_learning_state_t s_pump_flow_learning_state = {};
uint32_t control_owner_wake_calls = 0;
extern "C" void coffee_data_plane_control_owner_wake(void) {
    ++control_owner_wake_calls;
}
char s_pump_flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
uint32_t s_pump_flow_learning_completed_revision = UINT32_MAX;
coffee_pump_flow_shot_fit_t s_pump_flow_completed_fit = {};
uint32_t s_pump_flow_model_revision = 0;
coffee_pressure_status_t s_pressure_status = {};
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
coffee_shot_recipe_t s_live_recipe = {};
coffee_brew_request_snapshot_t s_native_request_snapshot = {};
float s_request_profile_yield_g = 0.0f;
bool s_live_recipe_valid = false;
float s_live_profile_yield_g = 0.0f;
float s_selected_profile_yield_g = 0.0f;
uint64_t current_now_us = 0;
uint64_t now_us() { return current_now_us; }
unsigned pump_notifications = 0;
uint32_t cancelled_auto_stop_owner = 0;
coffee_bookoo_timer_event_queue_t timer_handoff = {};
unsigned timer_handoff_calls = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
void pump_strength_notify_worker() { ++pump_notifications; }
bool coffee_ble_brew_timer_event(const coffee_bookoo_timer_event_t *event) {
    ++timer_handoff_calls;
    return coffee_bookoo_timer_event_queue_push(&timer_handoff, event);
}
extern "C" bool coffee_uart_preinfusion_update(
        const char *, uint32_t, bool, bool) { return true; }
extern "C" bool coffee_uart_preinfusion_stop_request(
        const char *, uint32_t) { return true; }
extern "C" void coffee_data_plane_preinfusion_stop_failed(
        const char *, uint32_t) {}
bool coffee_uart_control_auto_stop_cancel(uint32_t owner_id) {
    cancelled_auto_stop_owner = owner_id;
    return true;
}
''' + telemetry_state + '\n' + timer_code + '\n' + stop_code + r'''
''' + publish_code + '\n' + read_code + '\n' + \
            format_code + r'''
static bool make_start(void *, uint64_t at_us, coffee_shot_start_t *start) {
    memset(start, 0, sizeof(*start));
    snprintf(start->id, sizeof(start->id), "ble-derived-shot");
    snprintf(start->recipe_id, sizeof(start->recipe_id), "pinoro");
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-a");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "fw");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile");
    start->recipe_revision = 1;
    start->start_monotonic_us = at_us;
    return true;
}
static void captured_scale_frame(uint8_t frame[COFFEE_SCALE_FRAME_BYTES],
                                 int32_t weight_cg, uint8_t tag) {
    memset(frame, 0, COFFEE_SCALE_FRAME_BYTES);
    frame[0] = 0x03;
    frame[1] = 0x0b;
    frame[2] = 0x01;
    frame[3] = 0x02;
    frame[4] = 0x03;
    frame[5] = 1;
    frame[6] = '+';
    frame[7] = (uint8_t)((uint32_t)weight_cg >> 16);
    frame[8] = (uint8_t)((uint32_t)weight_cg >> 8);
    frame[9] = (uint8_t)weight_cg;
    frame[10] = '+';
    frame[13] = 70;
    frame[17] = 1;
    frame[18] = tag;
    for (size_t i = 0; i + 1 < COFFEE_SCALE_FRAME_BYTES; ++i)
        frame[COFFEE_SCALE_FRAME_BYTES - 1] ^= frame[i];
}
static void feed_scale(TelemetryState *state,
                       coffee_scale_processor_t *processor,
                       const uint8_t address[6], uint64_t at_us,
                       int32_t weight_cg, uint8_t tag) {
    coffee_scale_raw_frame_t raw = {};
    captured_scale_frame(raw.bytes, weight_cg, tag);
    raw.length = COFFEE_SCALE_FRAME_BYTES;
    raw.address_type = 1;
    memcpy(raw.address, address, sizeof(raw.address));
    raw.received_us = at_us;
    raw.generation = 1;
    coffee_scale_snapshot_t sample = {};
    assert(coffee_scale_processor_process_one(processor, &raw, 0, &sample) ==
           COFFEE_SCALE_PROCESS_VALID);
    coffee_shot_scale_event_t event = {};
    assert(coffee_scale_record_event_from_frame(
        &raw, COFFEE_SCALE_PROCESS_VALID, &sample, &event));
    state->shot_recorder.scale_event(event);
    state->shot_recorder.advance_scale_watermark(at_us);
}
static void scale_quality(TelemetryState *state, const uint8_t address[6],
                          uint8_t reason, uint64_t at_us) {
    coffee_shot_scale_event_t event = {};
    event.kind = COFFEE_SHOT_SCALE_QUALITY;
    event.reason = reason;
    event.address_type = 1;
    memcpy(event.address, address, sizeof(event.address));
    event.generation = 1;
    event.count = 1;
    event.received_us = at_us;
    state->shot_recorder.scale_event(event);
    state->shot_recorder.advance_scale_watermark(at_us);
}
static void publish_row(TelemetryState *state, const uint8_t address[6]) {
    telemetry_cleaning_qualification_advance(state, current_now_us, true);
    publish_shot_live_status(state);
    coffee_stop_input_snapshot_t snapshot = {};
    assert(coffee_data_plane_stop_input_snapshot(17, &snapshot));
    assert(snapshot.ready && snapshot.target_valid &&
           snapshot.shot_live.has_last_weight_delta &&
           snapshot.scale_sample_valid);
    char display[18];
    char raw[13];
    format_address(address, display);
    assert(memcmp(snapshot.scale_address, address,
                  sizeof(snapshot.scale_address)) == 0);
    for (size_t i = 0; i < 6; ++i)
        snprintf(raw + i * 2, sizeof(raw) - i * 2, "%02X",
                 snapshot.scale_address[i]);
    printf("{\"display\":\"%s\",\"raw\":\"%s\","
           "\"ready\":%u,\"target_g\":%.1f,\"phase\":%u,"
           "\"shot_id\":\"%s\",\"start_us\":%llu,"
           "\"eligible\":%u,\"has_delta\":%u,\"delta_cg\":%d,"
           "\"quality\":%u,\"scale_valid\":%u,\"scale_type\":%u,"
           "\"scale_generation\":%u,\"scale_sequence\":%u,"
           "\"scale_received_us\":%llu,\"read_us\":%llu}\n",
           display, raw, snapshot.ready, snapshot.target_output_g,
           snapshot.shot_live.phase, snapshot.shot_live.shot_id,
           (unsigned long long)snapshot.shot_live.start_monotonic_us,
           snapshot.shot_live.scale_eligible,
           snapshot.shot_live.has_last_weight_delta,
           snapshot.shot_live.last_weight_delta_cg,
           snapshot.shot_live.scale_quality_flags,
           snapshot.scale_sample_valid, snapshot.scale_address_type,
           snapshot.scale_generation, snapshot.scale_sequence,
           (unsigned long long)snapshot.scale_received_us,
           (unsigned long long)snapshot.read_us);
}
int main() {
    TelemetryState reset_probe = {};
    reset_probe.shot_started_us = 1;
    reset_probe.last_shot_ms = 1;
    reset_probe.native_shot_start_us = 1;
    reset_probe.native_shot_stop_us = 2;
    reset_probe.native_shot_timer_owned = true;
    reset_probe.suppress_egress_brew_edges = true;
    telemetry_reset_native_shot_timer(&reset_probe);
    assert(reset_probe.shot_started_us == 0 && reset_probe.last_shot_ms == 0 &&
           reset_probe.native_shot_start_us == 0 &&
           reset_probe.native_shot_stop_us == 0 &&
           !reset_probe.native_shot_timer_owned &&
           !reset_probe.suppress_egress_brew_edges);
    constexpr uint64_t start_us = 10000000;
    const uint8_t address[6] = {0x65, 0x54, 0x43, 0x32, 0x21, 0x10};
    coffee_bookoo_timer_event_queue_init(&timer_handoff);
    TelemetryState state = {};
    state.shot_recorder.configure(nullptr, nullptr, make_start, nullptr);
    state.shot_recorder.qualified_cycle(start_us - 800000, 94.0f, 0.0f, false);
    coffee_scale_processor_t processor = {};
    coffee_scale_processor_init(&processor);
    assert(coffee_scale_processor_new_generation(&processor) == 1);
    scale_quality(&state, address, COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION,
                  start_us - 700000);
    scale_quality(&state, address, COFFEE_SHOT_SCALE_REASON_STREAM_READY,
                  start_us - 600000);
    uint8_t tag = 0;
    for (uint64_t at_us = start_us - 600000;
         at_us <= start_us - 100000; at_us += 100000)
        feed_scale(&state, &processor, address, at_us, 0, tag++);
    state.shot_recorder.qualified_cycle(start_us, 94.0f, 0.0f, true);
    for (uint64_t at_us = start_us + 100000;
         at_us <= start_us + 500000; at_us += 100000) {
        state.shot_recorder.qualified_cycle(at_us, 94.0f, 0.0f, true);
        feed_scale(&state, &processor, address, at_us,
                   at_us < start_us + 300000 ? 0 : 3999, tag++);
    }
    coffee_shot_live_summary_t live = {};
    state.shot_recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_MACHINE && live.scale_eligible &&
           live.has_last_weight_delta && live.last_weight_delta_cg == 3999 &&
           live.scale_quality_flags == 0);
    s_brew_observations.begin_stop_input_run_locked(
        17, start_us - 1000000, 1);
    state.stop_input_run_active = true;
    state.stop_input_run_generation = 17;
    state.stop_input_lifecycle_epoch =
        s_brew_observations.stop_input_run_locked().lifecycle_epoch;
    state.stop_input_admission_us = start_us - 1000000;
    state.brew_input.gicar_known = 1;
    state.brew_input.lcc_known = 1;
    state.brew_input.timer_known = 1;
    state.brew_input.timer_state = 3;
    state.brew_input.telemetry_gap_generation = 4;
    state.brew_input.last_gicar_rx_us = start_us + 540000;
    state.brew_input.last_lcc_rx_us = start_us + 530000;
    state.brew_input.brew_button_rx_us = start_us + 540000;
    s_live_recipe_valid = true;
    snprintf(s_live_recipe.id, sizeof(s_live_recipe.id), "pinoro");
    s_live_recipe.revision = 1;
    s_live_recipe.target_output_g = 40.0f;
    coffee_pump_strength_init(&s_pump_strength);
    coffee_pump_strength_worker_available(&s_pump_strength, true, nullptr);
    assert(coffee_pump_strength_select_recipe(&s_pump_strength,
        "pinoro", 1, 75));
    assert(coffee_pump_strength_flow_configure(&s_pump_strength, true, 0, 0));
    coffee_pump_strength_startup_calibration_update(&s_pump_strength,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    assert(coffee_pump_strength_begin_shot(&s_pump_strength,
        "ble-derived-shot", "pinoro", 1, 75, 40.0f, 30.0f));
    s_pump_strength.set_ack_uncertain = 1;
    s_pump_strength.recovery_pending = 1;
    s_pump_strength.readiness = COFFEE_PUMP_STRENGTH_ERROR;
    coffee_pump_strength_set_error(&s_pump_strength, "set_no_ack");
    state.cleaning.brew_rise_us = start_us;
    current_now_us = start_us + 550000;
    publish_row(&state, address);
    coffee_bookoo_timer_event_t timer_event = {};
    assert(!coffee_bookoo_timer_event_queue_pop(&timer_handoff, &timer_event));
    assert(s_pump_strength.set_ack_uncertain && s_pump_strength.recovery_pending &&
           s_pump_strength.shot_active &&
           s_status.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE &&
           s_pump_strength.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
           strcmp(s_pump_strength.error, "set_no_ack") == 0 &&
           pump_notifications == 0);

    for (uint64_t at_us = start_us + 600000;
         at_us <= start_us + 800000; at_us += 100000) {
        state.shot_recorder.qualified_cycle(at_us, 94.0f, 0.0f, true);
        feed_scale(&state, &processor, address, at_us, 4000, tag++);
    }
    state.brew_input.last_gicar_rx_us = start_us + 840000;
    state.brew_input.last_lcc_rx_us = start_us + 830000;
    state.brew_input.brew_button_rx_us = start_us + 840000;
    current_now_us = start_us + 850000;
    live = {};
    state.shot_recorder.live_summary(&live);
    assert(live.last_weight_delta_cg == 4000 && live.scale_quality_flags == 0);
    publish_row(&state, address);
    assert(!coffee_bookoo_timer_event_queue_pop(&timer_handoff, &timer_event));
    assert(s_pump_strength.set_ack_uncertain && s_pump_strength.recovery_pending &&
           s_pump_strength.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
           strcmp(s_pump_strength.error, "set_no_ack") == 0 &&
           pump_notifications == 0);
    current_now_us = start_us + 1100000;
    telemetry_cleaning_qualification_advance(&state, current_now_us, true);
    publish_shot_live_status(&state);
    assert(coffee_bookoo_timer_event_queue_pop(&timer_handoff, &timer_event));
    assert(timer_event.phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
           (timer_event.flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 &&
           timer_event.phase_at_us == current_now_us &&
           timer_event.phase_boundary_us == start_us &&
           timer_event.lifecycle_epoch == 1 &&
           strcmp(timer_event.shot_id, "ble-derived-shot") == 0);
    state.shot_recorder.qualified_cycle(start_us + 1200000, 94.0f, 0.0f, false);
    current_now_us = start_us + 1200000;
    telemetry_cleaning_qualification_advance(&state, current_now_us, true);
    publish_shot_live_status(&state);
    live = {};
    state.shot_recorder.live_summary(&live);
    assert(live.phase == COFFEE_SHOT_LIVE_TAIL && live.has_machine_end &&
           live.tail_deadline_us > live.machine_end_us);
    assert(coffee_bookoo_timer_event_queue_pop(&timer_handoff, &timer_event));
    assert(timer_event.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
           timer_event.phase_at_us == live.machine_end_us &&
           timer_event.shot_start_us == start_us);
    assert(!coffee_bookoo_timer_event_queue_pop(&timer_handoff, &timer_event));
    assert(timer_handoff_calls == 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-stop-scale-chain-") as directory:
            work = Path(directory)
            scale_object = work / "bookoo_scale.o"
            timer_object = work / "bookoo_scale_timer.o"
            pressure_object = work / "pressure_sensor.o"
            witness_path = work / "stop_scale_chain.cpp"
            binary = work / "stop_scale_chain"
            witness_path.write_text(witness)
            built_scale = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(native), "-c", str(native / "bookoo_scale.c"),
                "-o", str(scale_object)], text=True, capture_output=True)
            self.assertEqual(built_scale.returncode, 0,
                             built_scale.stdout + built_scale.stderr)
            built_timer = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(native), "-c",
                str(native / "bookoo_scale_timer.c"), "-o", str(timer_object)],
                text=True, capture_output=True)
            self.assertEqual(built_timer.returncode, 0,
                             built_timer.stdout + built_timer.stderr)
            built_pressure = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(native), "-c",
                str(native / "pressure_sensor.c"), "-o", str(pressure_object)],
                text=True, capture_output=True)
            self.assertEqual(built_pressure.returncode, 0,
                             built_pressure.stdout + built_pressure.stderr)
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(native), str(witness_path),
                str(native / "shot_recorder.cpp"), str(scale_object),
                str(timer_object),
                str(pressure_object),
                "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            rows = [json.loads(line) for line in completed.stdout.splitlines()]

        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["display"], "10:21:32:43:54:65")
        self.assertEqual(rows[0]["raw"], "655443322110")
        self.assertEqual([row["delta_cg"] for row in rows], [3999, 4000])
        self.assertTrue(all(row["ready"] and row["target_g"] == 40.0 and
                            row["phase"] == 1 and row["eligible"] and
                            row["has_delta"] and row["quality"] == 0 and
                            row["scale_valid"] and
                            row["scale_generation"] == 1
                            for row in rows))
        self.assertGreater(rows[1]["scale_sequence"], rows[0]["scale_sequence"])

        def projection(row, publication_generation):
            read_us = row["read_us"]
            return stop_input_projection(**{
                "run_generation": 17, "lifecycle_epoch": 1,
                "publication_generation": publication_generation,
                "telemetry_gap_generation": 4,
                "admission_us": 9000000, "read_us": read_us, "ready": True,
                "gicar_known": True, "lcc_known": True, "timer_known": True,
                "timer_state": 3, "brew_button": False,
                "brew_button_rx_us": read_us - 10000,
                "steam_button_rx_us": read_us - 10000,
                "hot_water_button_rx_us": read_us - 10000,
                "brew_rise_rx_us": 0,
                "last_gicar_rx_us": read_us - 10000,
                "last_lcc_rx_us": read_us - 20000,
                "shot_phase": row["phase"], "shot_id": row["shot_id"],
                "shot_completed_sequence": 0,
                "shot_recipe_identity_hash": 0x12345678,
                "shot_recipe_revision": 1,
                "shot_start_us": row["start_us"],
                "shot_scale_eligible": row["eligible"],
                "shot_has_delta": row["has_delta"],
                "shot_delta_cg": row["delta_cg"],
                "shot_scale_quality_flags": row["quality"],
                "target_valid": True, "target_output_g": row["target_g"],
                "scale_sample_valid": row["scale_valid"],
                "scale_address_type": row["scale_type"],
                "scale_address": bytes.fromhex(row["raw"]),
                "scale_generation": row["scale_generation"],
                "scale_sequence": row["scale_sequence"],
                "scale_received_us": row["scale_received_us"],
            })

        def run_policy(mismatch=False):
            coffee_uart = CoffeeUartStub()
            coffee_uart.stop_input = projection(rows[0], 1)
            native_stop = output_fixture.NativeStopDriver()
            native_stop.stop_input_snapshot = lambda: coffee_uart.stop_input
            coffee_uart.brew_status = native_stop.brew_status
            def admit(*args):
                coffee_uart.calls.append(("brew_output_stop", args))
                return native_stop.brew_output_stop(*args)
            coffee_uart.brew_output_stop = admit
            driver = production_native_driver_builder()(coffee_uart)
            transport = NativeTransport({}, "a" * 64, "boot-a", driver)
            service = ControlService(transport)
            owner_session = service._native_brew_session_for_arm(0x42525701)
            scale = {
                "connected": True, "sample_valid": True, "sample_fresh": True,
                "selected_device": {"address": rows[0]["display"],
                                    "address_type": rows[0]["scale_type"]},
                "sample_age_ms": 0,
                "sample_received_us": rows[0]["scale_received_us"] + 10000,
                "sample_sequence": rows[0]["scale_sequence"] + 1,
                "sample_generation": rows[0]["scale_generation"],
                "connection_generation": 1, "tare": {"request_id": 0},
            }
            if mismatch:
                scale["selected_device"] = {
                    "address": "AA:BB:CC:DD:EE:FF", "address_type": 1}
            native_stop.scale_provider = lambda: scale
            coffee_uart.native_stop = native_stop
            service.bind_output_stop_scale_provider(lambda: scale)
            policy = service._ensure_output_stop()
            idle = dict(projection(rows[0], 1))
            idle.update({"shot_phase": 0, "shot_id": "", "shot_start_us": 0,
                         "timer_state": 2, "shot_has_delta": False,
                         "shot_delta_cg": 0})
            coffee_uart.stop_input = idle
            policy._evaluate()
            self.assertFalse(policy.wait_for_idle)
            coffee_uart.stop_input = projection(rows[0], 2)
            policy._evaluate()
            return coffee_uart, scale, policy, owner_session

        coffee_uart, scale, policy, owner_session = run_policy()
        self.assertIsNotNone(policy._candidate)
        self.assertEqual(coffee_uart.native_stop.seen_attempts, set())
        coffee_uart.stop_input = projection(rows[1], 3)
        scale["sample_received_us"] = rows[1]["scale_received_us"] + 10000
        scale["sample_sequence"] = rows[1]["scale_sequence"] + 1
        policy._evaluate()
        self.assertEqual(coffee_uart.native_stop.seen_attempts, {rows[1]["shot_id"]})
        policy._evaluate()
        self.assertEqual(coffee_uart.native_stop.seen_attempts, {rows[1]["shot_id"]})
        self.assertEqual(len([args for name, args in coffee_uart.calls
                              if name == "brew_output_stop"]), 1)
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "requested")
        self.assertEqual(policy.snapshot()["target_g"], 40.0)

        mismatch_uart, _scale, mismatch_policy, _owner_session = run_policy(True)
        self.assertIsNone(mismatch_policy._candidate)
        self.assertEqual(mismatch_policy.snapshot()["state"], "armed")
        self.assertEqual([args for name, args in mismatch_uart.calls
                          if name == "brew_output_stop"], [])

    def test_live_status_bindings_are_exposed_by_production_native_driver_builder(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        self.assertTrue(callable(driver.live_status))
        self.assertTrue(callable(driver.live_data_status))
        driver.live_status()
        driver.live_data_status()
        self.assertIn(("live_status", ()), coffee_uart.calls)
        self.assertIn(("live_data_status", ()), coffee_uart.calls)

    def test_display_model_json_and_context_round_trip_through_production_driver(self):
        coffee_uart = CoffeeUartStub()
        recipe = {"id": "shot-recipe", "revision": 4,
                  "name": "Shot snapshot", "target_time_s": 30.0}
        native_model = {"view": "result", "recipe_name": "Shot snapshot",
            "recipe_json": json.dumps(recipe),
            "values": {"machine_on": 1, "total_time": 7.0},
            "trace": bytes(76 * 4), "pump_trace": bytes(76),
            "pressure_trace": bytes(76), "trace_revision": 9}
        context_calls = []

        def display_model():
            coffee_uart.calls.append(("display_model", ()))
            return dict(native_model)

        def display_context(context):
            context_calls.append(context)
            coffee_uart.calls.append(("display_context", (context,)))
            return True

        coffee_uart.display_model = display_model
        coffee_uart.display_context = display_context
        transport = NativeTransport({}, "a" * 64, "display-runtime",
            production_native_driver_builder()(coffee_uart))

        projected = transport.display_model()
        self.assertEqual(projected["recipe"], recipe)
        self.assertNotIn("recipe_json", projected)
        self.assertEqual(projected["view"], "result")
        self.assertEqual(projected["trace_revision"], 9)
        self.assertEqual(coffee_uart.calls[-1], ("display_model", ()))

        context = {"view": "history", "recipe_name": "Recorded shot",
            "timestamp": "14.11.2023 22:13 UTC",
            "values": {"dose": 18.0, "total_time": 5.0},
            "trace": bytes(76 * 4), "pressure_trace": bytes(76)}
        self.assertTrue(transport.display_context(context))
        self.assertEqual(context_calls, [context])
        self.assertEqual(coffee_uart.calls[-1], ("display_context", (context,)))

    def test_brew_arm_accepts_the_native_owner_with_esp32_integer_width(self):
        native = ROOT / "firmware/native_transport"
        source = read_native_source(native / "coffee_uart.c")
        # Skip forward declarations when extracting the two compiled functions.
        functions = []
        for signature in ("static mp_uint_t control_integer(", "static mp_obj_t coffee_uart_brew_arm("):
            start = source.rindex(signature)
            functions.append(source[start:source.index("\n}", start) + 2])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "binding.inc").write_text("\n".join(functions))
            executable = root / "arm"
            subprocess.run(["cc", "-std=c99", "-I", str(native), "-I", str(root),
                            str(ROOT / "tools/fixtures/brew_arm_binding.c"), "-o", str(executable)],
                           check=True)
            subprocess.run([str(executable)], check=True)

    def test_brew_management_bindings_are_exposed_by_native_driver_builder(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        names = (
            "brew_replace", "brew_configure", "brew_steam_configure",
            "brew_preheat_configure",
            "brew_arm", "brew_disarm",
            "brew_unload", "brew_update_begin", "brew_update_end",
            "brew_asset_prepare", "brew_asset_begin", "brew_asset_write",
            "brew_asset_commit", "brew_asset_abort", "brew_revoke",
            "brew_status")
        for name in names:
            self.assertTrue(callable(getattr(driver, name)))
        driver.brew_status()
        self.assertIn(("brew_status", ()), coffee_uart.calls)
        # Exercise the actual settings consumer's admission list as well: a
        # missing adapter method disables both native temperature overrides.
        transport = NativeTransport({}, "a" * 64, "steam-adapter", driver)
        service = BrewTemperatureService(ControlService(transport), transport,
            storage=NVSConfigStorage(lambda: MemoryNVS({})),
            runtime_id="steam-adapter", start_worker=False, native_required=True)
        self.assertIs(service._native_driver, driver)
        self.assertIsNone(service._native_error)
        driver.brew_steam_configure(b"config", True, False, 5000)
        self.assertIn(("brew_steam_configure", (b"config", True, False, 5000)),
                      coffee_uart.calls)
        driver.brew_preheat_configure(b"config", True, 5000)
        self.assertIn(("brew_preheat_configure", (b"config", True, 5000)),
                      coffee_uart.calls)

    def test_filtered_machine_events_are_exposed_by_native_driver_builder(self):
        coffee_uart = CoffeeUartStub()
        expected = {"records": [], "cursor": 0, "lost": 0,
                    "newest_sequence": 0, "baseline": b""}

        def filtered(*args):
            coffee_uart.calls.append(("machine_events_filtered", args))
            return expected

        coffee_uart.machine_events_filtered = filtered
        driver = production_native_driver_builder()(coffee_uart)
        result = driver.machine_events_filtered(3, 2, 3, 0x7ff, 0x1f, 2, None)
        self.assertIs(result, expected)
        self.assertIn(("machine_events_filtered",
                       (3, 2, 3, 0x7ff, 0x1f, 2, None)), coffee_uart.calls)

    def test_recording_native_operations_reach_production_driver_adapter(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)

        sample_job = transport.shot_recording_samples("shot-a", 0, 80)
        scale_job = transport.shot_recording_scale_events("shot-a", 0, 80)
        columns_sample_job = transport.shot_recording_samples(
            "shot-a", 0, 256, columns=True)
        columns_scale_job = transport.shot_recording_scale_events(
            "shot-a", 0, 256, columns=True)
        thermal_sample_job = transport.shot_recording_samples(
            "shot-a", 0, 256, columns=True, thermal=True)
        payload = transport.shot_recording_job_payload(205, 0)

        self.assertEqual(sample_job, {"job_id": 205, "state": "queued"})
        self.assertEqual(scale_job, {"job_id": 206, "state": "queued"})
        self.assertEqual(columns_sample_job,
                         {"job_id": 205, "state": "queued"})
        self.assertEqual(columns_scale_job,
                         {"job_id": 206, "state": "queued"})
        self.assertEqual(thermal_sample_job,
                         {"job_id": 205, "state": "queued"})
        self.assertEqual(payload, b'{"items":[{"sample_index":0}]}')
        self.assertEqual(coffee_uart.calls, [
            ("recording_samples", ("shot-a", 0, 80)),
            ("recording_scale_events", ("shot-a", 0, 80)),
            ("recording_samples", ("shot-a", 0, 256, True)),
            ("recording_scale_events", ("shot-a", 0, 256, True)),
            ("recording_samples", ("shot-a", 0, 256, True, True)),
            ("job_payload", (205, 0)),
        ])
        before_invalid_limit = len(coffee_uart.calls)
        with self.assertRaises(NativeTransportError):
            transport.shot_recording_samples("shot-a", 0, 257, columns=True)
        self.assertEqual(len(coffee_uart.calls), before_invalid_limit)

    def test_staged_recipe_save_and_chunked_revision_read_reach_startup_adapter(self):
        coffee_uart = CoffeeUartStub()
        profile = {
            "definition": {"version": 1, "stages": [{
                "name": "Fill", "pump": {"target": "water_flow", "end": 4},
                "exits": [{"axis": "pressure", "op": "gt", "value": 7.3,
                           "action": "advance"}],
            }], "finish": []},
            "original": "A long source profile with Unicode · " + "x" * 5000,
        }
        save_args = []

        def save(*args):
            save_args.append(args)
            return 122

        detail = {"id": "staged", "revision": 3, "profile": profile}
        document = json.dumps(detail, ensure_ascii=False).encode("utf-8")
        detail_requests = []
        chunk_reads = []

        def recipe_detail(*args):
            detail_requests.append(args)
            return 123

        def job_payload(job_id, offset):
            chunk_reads.append((job_id, offset))
            return document[offset:offset + 4096]

        coffee_uart.recipe_profile_save = save
        coffee_uart.recipe_detail = recipe_detail
        coffee_uart.job = lambda job_id: {
            "id": job_id, "kind": "recipe", "state": "completed",
            "length": len(document), "bytes": b"",
        }
        coffee_uart.job_payload = job_payload
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)

        self.assertEqual(transport.recipe_profile_save("staged", 2, "Staged",
            18, 36, None, 93, profile), {"job_id": 122, "state": "queued"})
        self.assertEqual(len(save_args), 1)
        self.assertEqual(save_args[0][:8], ("staged", 2, "Staged", 18.0, 36.0, None, 93.0, 1))
        self.assertEqual(len(save_args[0][8]), 2788)
        self.assertEqual(json.loads(save_args[0][9]), profile)
        self.assertEqual(transport.recipe_page(0, 8, include_drafts=True),
                         {"job_id": 101, "state": "queued"})
        self.assertIn(("recipe_page", (0, 8, False, True)), coffee_uart.calls)
        self.assertEqual(transport.recipe_detail("staged", 3),
                         {"job_id": 123, "state": "queued"})
        self.assertEqual(detail_requests, [("staged", 3)])
        self.assertEqual(transport.shot_job(123)["value"], detail)
        self.assertEqual(chunk_reads, [(123, 0), (123, 4096)])

    def test_workspace_recipe_shot_and_profile_calls_reach_coffee_uart_exports(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        class DirectControlService(ControlService):
            def pump_flow_update(self, *args):
                return self.pump_flow._pump_flow_update_direct(*args)

        control = DirectControlService(transport)
        flow_nvs = {}
        persistence = BrewTemperatureService(control, transport,
            storage=NVSConfigStorage(lambda: TargetFlowMemoryNVS(flow_nvs)),
            start_worker=False)
        control.restore_target_flow_settings()
        workspace = Workspace("boot-a", transport, lambda: {}, {}, "a" * 64,
                              control_service=control)
        recipes = workspace.framework.area("recipes")
        pump = workspace.framework.area("pump")
        shots = workspace.framework.area("shots")
        health = workspace.framework.area("health")

        self.assertEqual(recipes.selected(),
                         {"recipe_id": "espresso-a", "revision": 2})
        self.assertEqual(recipes.page(0, 3, True)["job_id"], 101)
        self.assertEqual(recipes.detail("espresso-a", 2)["job_id"], 102)
        self.assertEqual(recipes.create("espresso-b", "Morning", "espresso",
            "House blend", 18, 9, "E", 28, 36)["job_id"], 103)
        self.assertEqual(recipes.revise("espresso-b", 1, "Morning",
            "espresso", "House blend", 18, 9, "E", 28, 36)["job_id"], 104)
        self.assertEqual(recipes.archive("espresso-b", 1)["job_id"], 105)
        self.assertEqual(recipes.select("espresso-b", 2)["job_id"], 106)
        self.assertEqual(recipes.job(103)["value"], {"value": "decoded"})
        self.assertEqual(pump.status()["readiness"], "waiting")
        self.assertTrue(pump.select_interface("i2c", expected_idle_generation=7))
        self.assertIn(("pump_interface_select", ("i2c", 7)),
                      coffee_uart.calls)
        flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        flow_settings.update({"enabled": True, "delay_ms": 750})
        flow_receipt = pump.configure_flow(flow_settings, 0)
        self.assertEqual(flow_receipt["result"]["state"], "pending")
        call = next(args for name, args in coffee_uart.calls if name == "pump_flow_configure")
        self.assertEqual(call[:12], (True, 750, 1.7822627, 0.1591696, 0.1,
            0.08, 10, 9000, 4000, [], [], 0))
        self.assertTrue(persistence.preferences.process_target_flow_pending())
        self.assertEqual(pump.status()["settings_persistence_state"], "valid")
        self.assertTrue(pump.override(0, expected_idle_generation=7))
        self.assertIn(("pump_strength_override", (0, None, 7)),
                      coffee_uart.calls)
        self.assertTrue(pump.reset(expected_shot_id="shot-live"))
        self.assertIn(("pump_strength_reset", ("shot-live", None)),
                      coffee_uart.calls)

        self.assertEqual(shots.page(0, 4)["job_id"], 201)
        self.assertEqual(shots.detail("shot-a")["job_id"], 202)
        self.assertEqual(shots.samples("shot-a", 0, 2)["job_id"], 203)
        self.assertEqual(shots.scale_events("shot-a", 0, 2)["job_id"], 204)
        self.assertEqual(shots.job(201)["value"], {"value": "decoded"})
        self.assertEqual(shots.health()["shot_store_state"], "ready")
        self.assertTrue(health.runtime_profile()["baseline_only"])
        self.assertEqual(transport.ota_candidate_restore(
            "b" * 64, 4096, "c" * 64, "d" * 64),
            {"state": "queued", "job_id": 301})
        self.assertIn(("ota_candidate_restore",
                       ("b" * 64, 4096, "c" * 64, "d" * 64)), coffee_uart.calls)

        for role in ("brew_storage", "display_ui", "workspace"):
            self.assertTrue(transport.profile_role(role))

        self.assertEqual(driver.panic_snapshot(), bytes(1024))
        driver.panic_context("d" * 64, "boot-123", "20261018120000")
        self.assertIn(("panic_context",
                       ("d" * 64, "boot-123", "20261018120000")),
                      coffee_uart.calls)

        names = [name for name, _args in coffee_uart.calls]
        for binding in (
                "recipe_selected", "recipe_page", "recipe_detail",
                "recipe_create", "recipe_revise", "recipe_archive",
                "recipe_select", "shot_page", "shot_detail", "shot_samples",
                "shot_scale_events",
                "job", "data_status", "profile_snapshot"):
            self.assertIn(binding, names)
        self.assertEqual([args[0] for name, args in coffee_uart.calls
                          if name == "profile_role"],
                         ["brew_storage", "display_ui", "workspace"])

    def test_output_stop_learning_reset_uses_existing_workspace_owner(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        service = ControlService(transport)
        self.assertTrue(service.bind_output_stop_scale_provider(
            lambda: _scale_status()))
        before = service.output_stop_snapshot()
        result = service._output_stop_update_direct(
            before["runtime_id"], "learning-client", "reset-learning-1",
            before["revision"], before["enabled"], reset_learning=True)
        self.assertEqual(result["revision"], before["revision"])
        self.assertIn(("stop_learning_reset", (None,)), coffee_uart.calls)
        self.assertIn("learning", result)

    def test_temperature_learning_reset_uses_native_storage_queue(self):
        coffee_uart = CoffeeUartStub()
        driver = production_native_driver_builder()(coffee_uart)
        transport = NativeTransport({}, "a" * 64, "boot-a", driver)
        receipt = transport.temperature_learning_reset()
        self.assertEqual(receipt["job_id"], 401)
        self.assertEqual(receipt["state"], "queued")
        self.assertIn(("temperature_learning_reset", (None,)),
                      coffee_uart.calls)
        with self.assertRaises(NativeTransportError):
            transport.temperature_learning_reset("x" * 192)


if __name__ == "__main__":
    unittest.main()
