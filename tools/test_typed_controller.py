"""HTTP witnesses for typed controller routes, identity, and request bounds."""
import asyncio
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock
from types import SimpleNamespace
from urllib.parse import quote

from firmware import connection
from firmware.connection import _application
from firmware.connection import _wait_control_owner_request
from firmware.native_transport import NativeTransportError
from firmware.task_view import TaskView, TRACE_BINS, TRACE_BYTES
from tools.workspace_connection import _decode_json

_DEFAULT_BREW_TEMPERATURE = object()


class FakeConfigurationError(Exception):
    def __init__(self, code):
        self.code = code
        super().__init__(code)


class FakeBrewTemperature:
    runtime_id = "runtime-settings"

    def __init__(self):
        self.target_updates = []
        self.updates = []
        self.learning_resets = []
    def current(self):
        return {"available": True, "enabled": False, "active": False,
                "phase": "disabled", "reason": "disabled", "revision": 3,
                "settings": {"target_temperature_c": 94.0, "kp": 0.2},
                "target_temperature_c": 94.0,
                "sensor_temperature_c": 92.5, "sample_age_ms": 20,
                "brew_reference_temperature_c": 94.0,
                "boiler_target_temperature_c": 104.0,
                "estimated_flow_ml_s": 0.0, "heater_demand": 0.0,
                "temperature_learning": {
                    "loaded": True, "pending": False,
                    "reset_pending": False, "reset_epoch": 1,
                    "revision": 3, "profile_key": "machine-thermal-v1",
                    "error": None, "thermal_model": {
                        "available": True, "heater_gain_c_s": 0.91,
                        "heater_delay_ms": 18000, "fit_reason": "accepted",
                        "fit_sample_count": 90, "fit_support_count": 50,
                        "fit_shot_id": "shot-1", "fit_recipe_id": "espresso",
                        "fit_recipe_revision": 2}},
                "active_thermal_model": {
                    "source": "learned", "heater_gain_c_s": 0.91,
                    "heater_delay_ms": 18000, "loading": False,
                    "horizon_latched": True, "horizon_us": 123456789}}

    def reset_learning(self, expected_runtime=None, profile_key=None):
        if expected_runtime != self.runtime_id:
            raise FakeConfigurationError("stale_runtime")
        self.learning_resets.append((expected_runtime, profile_key))
        return {"job_id": 12, "state": "queued", "reset_pending": True}

    def update_target_compat(self, target, wait=False):
        self.target_updates.append((target, wait))
        if target is None or target < 0:
            raise FakeConfigurationError("invalid_setting")
        return {"job_id": 7, "state": "queued", "revision": 4}

    def apply_config_request(self, settings, expected_revision, request_id,
                             runtime_id, enabled, steam_enabled=None,
                             preheat_enabled=None):
        self.updates.append((settings, expected_revision, request_id,
                             runtime_id, enabled, steam_enabled,
                             preheat_enabled))
        if expected_revision != 3:
            raise FakeConfigurationError("stale_revision")
        return {"state": "queued", "request_id": request_id,
                "revision": 3, "config_job_id": 9, "enabled": False}

    def job(self, job_id):
        return {"config_job_id": job_id, "state": "completed",
                "revision": 4, "target_job_id": 7}

    def register_job_waiter(self, job_id, _waiter):
        return self.job(job_id)

    def unregister_job_waiter(self, _job_id, _waiter):
        return None



class FakeControllerPreferences:
    runtime_id = "runtime-settings"

    def __init__(self):
        self.graph_settings = {"mask": 31, "revision": 0,
                               "state": "default", "error": None,
                               "runtime_id": self.runtime_id}
        self.graph_updates = []

    def graph_settings_snapshot(self):
        return dict(self.graph_settings)

    def submit_graph_mask_update(self, request_id, mask, expected_revision,
                                 runtime_id):
        if runtime_id != self.runtime_id:
            raise FakeConfigurationError("stale_runtime")
        if expected_revision != self.graph_settings["revision"]:
            raise FakeConfigurationError("stale_graph_settings_revision")
        self.graph_updates.append((request_id, mask, expected_revision))
        self.graph_settings.update(mask=mask, revision=expected_revision + 1,
                                   state="valid")
        return {"job_id": 1, "request_id": request_id,
                "mask": mask, "state": "completed"}

class FakeNative:
    def __init__(self):
        self.calls = []
        self.display_calls = []
        self.failure_diagnostic_calls = 0

    def snapshot(self):
        return {"target_temperature_c": 94.0, "temperature_c": 92.5,
                "sample_age_ms": 20}

    def status(self):
        return {"state": "running", "generated_command_available": True}

    def data_status(self):
        return {"storage_state": "ready", "storage_queue_depth": 0}

    def storage_failure_diagnostics(self):
        self.failure_diagnostic_calls += 1
        return {
            "first_capture_failure": {"error_number": 28},
            "first_shot_store_failure": {"result_code": 10},
        }

    def set_target(self, target):
        self.calls.append(("target", target))
        return {"job_id": 7, "state": "queued"}

    def log_files(self):
        return [{"name": "capture-20261014T100000Z.jsonl", "size_bytes": 12}]

    def request_log_range(self, filename, offset, length):
        self.calls.append(("range", filename, offset, length))
        return {"job_id": 8, "state": "queued"}

    def job(self, job_id):
        return {"id": job_id, "kind": "log_range", "state": "completed",
                "filename": "capture-20261014T100000Z.jsonl", "next_offset": 4,
                "length": 4, "eof": False, "bytes": b"data"}

    def enqueue_command(self, direction, payload):
        self.calls.append(("command", direction, payload))
        return {"id": 9, "state": "queued", "direction": direction}

    def command_status(self, command_id):
        return {"id": command_id, "state": "completed", "bytes_enqueued": 2}

    def display_capture_request(self, capture_id, expected_runtime):
        self.display_calls.append(("request", capture_id, expected_runtime))
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "state": "pending"}

    def display_capture_status(self, capture_id, expected_runtime):
        self.display_calls.append(("status", capture_id, expected_runtime))
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "state": "ready", "width": 320, "height": 240,
                "pixel_format": "rgb888", "stride_bytes": 960,
                "byte_count": 230400, "presented_generation": 7,
                "presented_at_us": 1000, "captured_at_us": 1001,
                "display_awake": False, "error": None}

    def display_capture_read(self, capture_id, expected_runtime, offset, length):
        self.display_calls.append(("read", capture_id, expected_runtime,
                                   offset, length))
        if isinstance(offset, bool) or isinstance(length, bool) or \
                not 0 <= offset < 230400 or not 1 <= length <= 4096 or \
                offset + length > 230400:
            raise NativeTransportError("invalid_display_capture_range",
                                       "display capture range is invalid")
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "state": "ready", "width": 320, "height": 240,
                "pixel_format": "rgb888", "stride_bytes": 960,
                "byte_count": 230400, "presented_generation": 7,
                "presented_at_us": 1000, "captured_at_us": 1001,
                "display_awake": False, "offset": offset,
                "length": length, "bytes": b"RGB"[:length].ljust(length, b"x")}

    def display_capture_release(self, capture_id, expected_runtime):
        self.display_calls.append(("release", capture_id, expected_runtime))
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "released": True}


class FakeStream:
    def __init__(self, body=b""):
        self.body = body

    async def readexactly(self, count):
        if count != len(self.body):
            raise OSError("unexpected body length")
        return self.body


class FakeWriter:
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


class TypedControllerHTTPTests(unittest.TestCase):
    def setUp(self):
        self.native = FakeNative()
        self.brew_temperature = FakeBrewTemperature()
        self.preferences = FakeControllerPreferences()
        self.temporary = tempfile.TemporaryDirectory()
        self.ui_root = Path(self.temporary.name)
        (self.ui_root / "index.html").write_text("<h1>Victoria</h1>", encoding="utf-8")
        (self.ui_root / "app.js").write_text("console.log('ui');", encoding="utf-8")

    def tearDown(self):
        self.temporary.cleanup()

    def invoke(self, method, path, body=None, authorized=True, workspace=None,
               brew_temperature=_DEFAULT_BREW_TEMPERATURE,
               state_provider=None, live_state_provider=None, task_view=None,
               control_service=None, scale_service=None, display_ui=None):
        body_bytes = b"" if body is None else json.dumps(body).encode()
        headers = {"authorization": "Bearer test-token"} if authorized else {}
        if body is not None:
            headers["content-length"] = str(len(body_bytes))
        request = SimpleNamespace(method=method, path=path, headers=headers)
        writer = FakeWriter()
        if state_provider is None:
            state_provider = lambda: {
                "schema": "coffee-controller-state-v1",
                "runtime_id": "runtime-test",
                "release_id": "a" * 64,
                "firmware_version": "firmware-test",
                "usb_ota_poc": {"lookup": "present", "state": "GOOD"},
                "supervision": {"last_error": None},
                "machine": self.native.snapshot(),
                "network": {"connected": True},
                "scale": {"state": "ready", "connected": True,
                          "diagnostics": {"att_mtu": 247}},
                "control_worker": {"state": "ready", "last_step_us": 4200},
                "async_loop": {"last_lag_ms": 1, "lag_overruns": 0},
            }
        asyncio.run(_application(
            request, FakeStream(body_bytes), writer, "test-token", self.native,
            state_provider,
            workspace=workspace, ui_root=str(self.ui_root),
            brew_temperature=self.brew_temperature if
                brew_temperature is _DEFAULT_BREW_TEMPERATURE else brew_temperature,
            live_state_provider=live_state_provider, task_view=task_view,
            control_service=control_service, scale_service=scale_service,
            display_ui=display_ui, preferences_service=self.preferences))
        _, payload = bytes(writer.output).split(b"\r\n\r\n", 1)
        self.last_response_bytes = len(payload)
        self.last_response_body = payload.decode("utf-8")
        status = int(bytes(writer.output).split(b"\r\n", 1)[0].split()[1])
        return status, json.loads(self.last_response_body)

    @staticmethod
    def maximum_task_view():
        """Build bounded production TaskView states at the public wire limits."""
        recipe_rows = []
        for index in range(8):
            recipe_id = "r%02d" % index + "a" * 29
            recipe_rows.append({
                "id": recipe_id, "revision": 4294967295,
                "name": '"' * 64, "coffee_kind": '"' * 32,
                "coffee_beans": "\\" * 128,
                "coffee_weight_g": 100.0, "grind_number": 31,
                "grind_letter": "I", "target_time_s": 600.0,
                "target_output_g": 2000.0,
                "target_temperature_c": 150.0,
                "is_unspecified": False, "archived": True,
            })
        selected = dict(recipe_rows[-1])
        service = SimpleNamespace(status=lambda: {
            "enabled_preference": True,
            "settings": {"target_temperature_c": 150.0},
        })
        pump_status = {
            "readiness": "ready", "interface_connected": True,
            "desired_valid": True, "desired_percent": 60,
            "acknowledged_valid": True, "acknowledged_percent": 59,
            "dimmer_level_valid": True, "dimmer_level_percent": 58,
            "reported_level_valid": True, "reported_level_percent": 58,
            "selected_percent": 74, "shot_recipe_percent": 72,
            "shot_active": True, "shot_id": "shot-active",
            "idle_generation": 17, "selected_recipe_id": selected["id"],
            "selected_recipe_revision": selected["revision"],
            "override_active": False, "flow_shot_enabled": True,
            "idle_request_valid": False, "idle_apply_pending": False,
            "set_ack_uncertain": False, "frequency_valid": True,
            "frequency_hz": 50, "startup_calibration_valid": True,
            "startup_calibration_state": "ready",
            "startup_calibration_frequency_valid": True,
            "startup_calibration_get_valid": True,
            "startup_calibration_get_percent": 0,
            "error": None, "interface_error": None,
            "flow_settings": {"gain": 1.0, "diagnostic": "retained only on demand"},
            "i2c_status_authoritative": 1,
        }
        for index in range(90):
            pump_status["diagnostic_%d" % index] = "x" * 24
        transport = SimpleNamespace(
            recipe_selected=lambda: dict(selected),
            pump_strength_status=lambda: dict(pump_status),
            display_model=lambda: {
                "view": "ready", "recipe_name": selected["name"],
                "values": {"machine_on": 1, "ready": 1, "cold": 0,
                           "temperature": 149.99999, "target": 150.0,
                           "dose": 100.0, "output": 2000.0,
                           "duration": 600.0, "recipe_temperature": 150.0},
                "monotonic_us": 1,
            },
            snapshot=lambda: {"temperature_c": 149.99999,
                              "target_temperature_c": 150.0,
                              "timer_state": "ready", "heater_percent": 100})
        task_view = TaskView(service, transport, "runtime-test")
        max_u64 = 18446744073709551615
        max_u32 = 4294967295
        task_view._view = "history"
        task_view._machine_on = True
        task_view._ready = True
        task_view._cold = False
        task_view._machine = {
            "monotonic_us": max_u64, "temperature_c": 149.99999,
            "sample_age_ms": 0, "timer_state": "ready",
            "steam_mode": False, "steam_mode_known": True,
            "heater_percent": 100.0,
        }
        task_view._scale = {"state": "ready", "connected": True}
        task_view._selected_recipe = selected
        task_view._recipes = recipe_rows
        task_view._recipe_index = 7
        task_view._history = [{
            "id": "s%02d" % index + "b" * 29,
            "recipe_id": recipe_rows[index]["id"],
            "recipe_revision": max_u32,
            "start_monotonic_us": max_u64,
            "end_monotonic_us": max_u64,
            "status": "interrupted", "quality_flags": max_u32,
        } for index in range(8)]
        task_view._history_index = 7
        task_view._history_ready = True
        task_view._history_detail = {
            "id": task_view._history[-1]["id"],
            "recipe_id": selected["id"], "recipe_revision": max_u32,
            "recipe": selected, "runtime_id": '"' * 64,
            "firmware_revision": "\\" * 128,
            "profile_revision": '"' * 64,
            "start_monotonic_us": max_u64,
            "start_utc_us": 1700000000000000,
            "end_monotonic_us": max_u64, "status": "interrupted",
            "quality_flags": max_u32,
            "metric_definition_revision": max_u32,
            "scale_quality_flags": max_u32,
            "scale_policy_revision": 65535,
            "scale_baseline_weight_cg": -2147483648,
            "scale_baseline_start_us": max_u64,
            "scale_baseline_end_us": max_u64,
            "cup_onset_us": max_u64, "scale_tail_end_us": max_u64,
            "scale_tail_reason": "machine_interrupted",
            "last_weight_delta_cg": 2147483647,
            "final_yield_cg": 2147483647,
            "cup_duration_us": max_u64,
        }
        task_view._history_metrics = {
            "total_duration_s": 600.0,
            "coffee_duration_s": 600.0,
            "average_flow_g_s": 2.5,
        }
        task_view._history_trace = bytearray([255] * TRACE_BYTES)
        task_view._active_trace = bytearray([255] * TRACE_BYTES)
        task_view._history_trace[:4] = bytes([184, 3, 70, 120])
        task_view._history_pump_trace[0] = 0
        task_view._history_pressure_trace[0] = 75
        task_view._history_weight_trace[0] = 3
        return task_view

    def test_state_health_and_preflight_are_typed_and_bounded(self):
        status, state = self.invoke("GET", "/v1/state", authorized=False)
        self.assertEqual(status, 200)
        self.assertEqual(self.native.failure_diagnostic_calls, 0)
        self.assertEqual(state["machine"]["target_temperature_c"], 94.0)
        self.assertTrue(state["graphs"]["temperature"]["full"])
        self.assertTrue(state["graphs"]["flow"]["full"])
        status, config = self.invoke("GET", "/v1/config")
        self.assertEqual(status, 200)
        self.assertEqual(config["target_temperature_c"], 94.0)
        status, health = self.invoke("GET", "/v1/health", authorized=False)
        self.assertEqual(status, 200)
        self.assertEqual(health["data_plane"]["storage_state"], "ready")
        self.assertEqual(self.native.failure_diagnostic_calls, 1)
        self.assertEqual(health["data_plane"]["first_capture_failure"],
                         {"error_number": 28})
        self.assertEqual(health["data_plane"]["first_shot_store_failure"],
                         {"result_code": 10})
        self.assertEqual(health["control_worker"]["last_step_us"], 4200)
        self.assertEqual(health["async_loop"]["last_lag_ms"], 1)
        self.assertEqual(health["scale"]["diagnostics"]["att_mtu"], 247)
        self.assertEqual(health["release_id"], "a" * 64)
        self.assertEqual(health["firmware_version"], "firmware-test")
        self.assertEqual(health["usb_ota_poc"]["state"], "GOOD")
        self.assertEqual(health["supervision"]["last_error"], None)
        status, _ = self.invoke("POST", "/v1/workspace/requests", authorized=False)
        self.assertEqual(status, 401, "workspace execution requests remain authenticated")
        status, preflight = self.invoke("OPTIONS", "/v1/commands", authorized=False)
        self.assertEqual(status, 200)
        self.assertTrue(preflight["ok"])

    def test_ordinary_monitor_actions_do_not_require_workspace_credentials(self):
        for method, path in (("POST", "/v1/task-view/actions"),
                             ("GET", "/v1/wake"),
                             ("PUT", "/v1/wake"),
                             ("POST", "/v1/wake")):
            status, value = self.invoke(method, path, {}, authorized=False)
            self.assertEqual(status, 503)
            self.assertNotEqual(value.get("error", {}).get("code"), "unauthorized")

    def test_graph_settings_get_put_are_public_bounded_and_revision_checked(self):
        status, initial = self.invoke("GET", "/v1/graph-settings",
                                      authorized=False)
        self.assertEqual(status, 200)
        self.assertEqual((initial["mask"], initial["revision"]), (31, 0))

        status, receipt = self.invoke("PUT", "/v1/graph-settings", {
            "runtime_id": "runtime-settings", "request_id": "graph-1",
            "expected_revision": 0, "mask": 0,
        }, authorized=False)
        self.assertEqual(status, 200)
        self.assertEqual(receipt["mask"], 0)
        self.assertEqual(self.preferences.graph_updates,
                         [("graph-1", 0, 0)])

        status, error = self.invoke("PUT", "/v1/graph-settings", {
            "runtime_id": "runtime-settings", "request_id": "graph-stale",
            "expected_revision": 0, "mask": 15,
        }, authorized=False)
        self.assertEqual(status, 409)
        self.assertEqual(error["error"]["code"],
                         "stale_graph_settings_revision")

        status, error = self.invoke("PUT", "/v1/graph-settings", {
            "runtime_id": "stale-runtime", "request_id": "graph-2",
            "expected_revision": 1, "mask": 15,
        }, authorized=False)
        self.assertEqual(status, 409)
        self.assertEqual(error["error"]["code"], "stale_runtime")

        status, error = self.invoke("PUT", "/v1/graph-settings", {
            "runtime_id": "runtime-settings", "request_id": "graph-3",
            "expected_revision": 1, "mask": 32,
        }, authorized=False)
        self.assertEqual(status, 400)
        self.assertEqual(error["error"]["code"],
                         "invalid_graph_settings_request")

    def test_browser_graph_settings_client_request_reaches_production_route(self):
        project_root = Path(__file__).resolve().parents[1]
        script = r'''const {createGraphSettingsClient} =
  require("./tools/browser_app_loader").loadBrowserApp().exports;
let body;
const api = async (path, options = {}) => {
  if (!options.method) return {status: 200, value: {
    runtime_id: "runtime-settings", mask: 31, revision: 0, state: "default"}};
  body = options.body;
  const request = JSON.parse(body);
  return {status: 200, value: {request_id: request.request_id,
    mask: request.mask, revision: 1, state: "completed"}};
};
(async () => {
  const client = createGraphSettingsClient(api, () => 1000);
  client.observe({runtime_id: "runtime-settings", mask: 31,
    revision: 0, state: "default"});
  await client.setMask(7);
  process.stdout.write(body);
})().catch(error => { console.error(error); process.exit(1); });'''
        node = shutil.which("node")
        self.assertIsNotNone(node, "the browser client integration needs Node.js")
        result = subprocess.run([node, "-e", script], cwd=project_root,
            check=True, capture_output=True, text=True, timeout=5)
        payload = json.loads(result.stdout)
        self.assertEqual(set(payload), {
            "runtime_id", "request_id", "expected_revision", "mask"})
        status, receipt = self.invoke("PUT", "/v1/graph-settings", payload,
                                     authorized=False)
        self.assertEqual(status, 200,
                         "the actual browser request passes the typed HTTP route")
        self.assertEqual(receipt["mask"], 7)
        self.assertEqual(self.preferences.graph_updates,
                         [(payload["request_id"], 7, 0)])

    def test_state_omits_frame_bytes_without_mutating_python_views(self):
        original = b"\x80\x00\x07\r\x14"
        output = bytearray(b"\x80\x00\x01\r\x0e")
        machine = {"temperature_c": 92.5,
                   "to_gicar": {"original": original, "output": output,
                                "frame_id": 12, "owner_ids": [1]},
                   "to_lcc": {"original": b"\x81\xff", "output": b"\x81\xff"}}
        self.native.snapshot = lambda: machine
        status, state = self.invoke("GET", "/v1/state")
        self.assertEqual(status, 200)
        self.assertNotIn("to_gicar", state["machine"])
        self.assertNotIn("to_lcc", state["machine"])
        self.assertIs(machine["to_gicar"]["original"], original)
        self.assertIs(machine["to_gicar"]["output"], output)

    def test_populated_state_is_compact_and_graph_cursor_sends_only_changes(self):
        self.assertEqual((TRACE_BINS, TRACE_BYTES), (76, 304),
                         "the state projection preserves the fixed 76-bin trace schema")
        base_us = 9876543210000
        scale_status = {
            "state": "selectable", "stage": "ready", "start_requested": True,
            "connected": True, "sample_valid": True, "sample_fresh": True,
            "sample_age_ms": 250, "sample_sequence": 31,
            "sample_generation": 4, "connection_generation": 7,
            "sample_received_us": base_us - 250000, "weight_cg": 125,
            "reported_flow_cg_s": 40, "scale_timer_ms": 12000,
            "battery_percent": 70, "smoothing": 1, "scan_generation": 5,
            "selected_device": {"address": "00:11:22:33:44:55",
                                "address_type": 1, "diagnostic": "x" * 80},
            "remembered_device": {"address": "00:11:22:33:44:55",
                                  "address_type": 1, "storage_debug": "x" * 80},
            "candidates": [
                {"candidate_id": index, "scan_generation": 5,
                 "address": "00:11:22:33:44:%02d" % index,
                 "address_type": 1, "name": "BOOKOO Scale %02d" % index,
                 "rssi": -60 - index, "service_uuid": 0x0FFE,
                 "probe_diagnostic": "x" * 60}
                for index in range(8)],
            "tare": {"request_id": 3, "state": "none",
                     "acknowledged_request_id": 2, "transport_status": 0,
                     "started_us": 123, "completed_us": 456},
            "brew_timer": {
                "state": "running_unconfirmed", "command": "start",
                "reset_state": "transport_complete",
                "start_state": "transport_complete",
                "stop_state": "not_requested", "reason": "none",
                "shot_id": "shot-123", "lifecycle_epoch": 9,
                "connection_generation": 7, "request_id": 2,
                "last_transport_status": 0,
                "physical_confirmation": "unconfirmed",
                "phase_at_us": 9876543200000,
                "machine_end_us": None, "submitted_us": 9876543201000,
                "last_completed_us": 9876543202000,
                "connection_ready_at_us": 9876543100000,
                "event_queue_drops": 0, "diagnostic": "x" * 200,
            },
            "selection_storage": {"state": "ready", "error": None,
                                  "nvs_probe": "x" * 80},
            "att_rx": {"att_rx_total": 44, "att_rx_notify": 31,
                       "att_rx_last_opcode": 27, "att_rx_copy_debug": "x" * 200},
            "att_mtu": 247, "cccd_readback_status": 0,
            "cccd_readback_length": 2, "gatt_cccd_handle": 19,
            "notification_callbacks_seen": 31,
            "link_diagnostics": {"pending_termination": 0, "trace": "x" * 200},
            "resources": {"internal_free_bytes": 50000,
                          "psram_free_bytes": 1000000},
            "probe": {"last_result": "ok", "details": "x" * 200},
            "filtered_weight_cg": 125, "raw_byte_18": 44,
            "invalid_frames": 2, "last_error_code": 0,
        }
        self.assertGreaterEqual(len(json.dumps(scale_status).encode()), 3324,
                                "the realistic scale fixture includes BLE diagnostics")
        machine = {
            "temperature_c": 92.5, "sensor_temperature_c": 101.0,
            "target_temperature_c": 94.0, "effective_target_temperature_c": 95.0,
            "sample_age_ms": 250, "monotonic_us": base_us,
            "steam_mode": False, "steam_mode_known": True,
            "steam_mode_source": "assumed_brew_baseline", "heater_percent": 50,
            "timer_state": "ready", "timer_text": "READY",
            "graph_epoch": 3, "graph_sequence": 80,
            "graph_head_us": base_us - 1000,
            "temperature_graph_60s": [90.0 + index / 10 for index in range(60)],
            "heater_graph_60s": [50] * 60,
            "temperature_graph_times_us": [base_us - (59 - index) * 1000000
                                             for index in range(60)],
            "scale_flow_epoch": 2, "scale_flow_revision": 60,
            "scale_flow_graph_60s": [
                [base_us - (59 - index) * 1000000, 0.4 + index / 100,
                 index + 1, index + 1, index + 1]
                for index in range(60)],
            "to_gicar": {"original": b"x" * 2048},
            "diagnostics": "x" * 9000,
        }
        self.native.snapshot = lambda: machine
        task_view = self.maximum_task_view()
        state_provider = lambda: {
            "schema": "coffee-controller-state-v1", "runtime_id": "runtime-test",
            "machine": self.native.snapshot(),
            "network": {"connected": True, "diagnostics": "x" * 2000},
            "task_view": task_view.status(packed_traces=True),
            "transport": {"state": "running", "generated_command_available": True,
                          "rx_bytes": "x" * 2000},
            "data_plane": {"active_path": "/logs/active", "storage_state": "ready",
                           "diagnostics": "x" * 2000},
            "scale": scale_status,
        }
        status, state = self.invoke("GET", "/v1/state", state_provider=state_provider)
        self.assertEqual(status, 200)
        baseline_bytes = self.last_response_bytes
        serialized_state_body = self.last_response_body
        self.assertEqual(len(state["graphs"]["temperature"]["points"]), 60)
        self.assertEqual(len(state["graphs"]["flow"]["points"]), 60)
        self.assertEqual(state["transport"], {
            "state": "running", "generated_command_available": True})
        self.assertEqual(state["data_plane"], {"active_path": "/logs/active"})
        self.assertEqual(state["network"], {"connected": True})
        self.assertEqual(state["task_view"]["view"], "history")
        chart = state["task_view"]["chart_trace"]
        self.assertEqual(chart["schema"], "coffee-task-trace-v1")
        self.assertEqual(chart["units"], [
            "deci_c", "percent", "centi_g_s", "percent", "decibar", "half_g"])
        self.assertEqual(chart["bins"], 76)
        self.assertEqual(chart["rows"][0], [952, 70, 120, 0, 75, 3])
        self.assertEqual(chart["rows"][1], [65535, 255, 255, 254, 254, 254])
        self.assertNotIn("trace", state["task_view"])
        self.assertNotIn("pump_trace", state["task_view"])
        self.assertNotIn("weight_trace", state["task_view"])
        self.assertEqual(len(state["task_view"]["history_items"]), 8)
        self.assertEqual(len(state["task_view"]["history_detail"]["recipe"]["name"]), 64)
        pump = state["task_view"]["pump_strength"]
        self.assertEqual(pump["target_percent"], 60)
        self.assertEqual(pump["requested_percent"], 60)
        self.assertEqual(pump["accepted_percent"], 59)
        self.assertEqual(pump["reported_percent"], 58)
        self.assertEqual(pump["source"], "flow")
        self.assertTrue(pump["calibration_ready"])
        self.assertTrue(pump["connected"])
        self.assertEqual(pump["frequency_hz"], 50)
        self.assertEqual(pump["action_context"], {
            "kind": "shot", "shot_id": "shot-active",
            "recipe_id": task_view._selected_recipe["id"],
            "recipe_revision": task_view._selected_recipe["revision"]})
        self.assertNotIn("flow_settings", pump)
        self.assertFalse(any(key.startswith("diagnostic_") for key in pump))
        self.assertLess(len(json.dumps(pump)), len(json.dumps(
            task_view.transport.pump_strength_status())))
        self.assertGreater(baseline_bytes, 0)

        task_view.action = lambda action, **kwargs: True
        status, direct = self.invoke("GET", "/v1/task-view", task_view=task_view)
        self.assertEqual(status, 200)
        self.assertIn("rows", direct["chart_trace"])
        self.assertEqual(direct["pump_strength"], pump)
        status, action = self.invoke("POST", "/v1/task-view/actions",
            body={"runtime_id": "runtime-test", "action": "left"},
            task_view=task_view)
        self.assertEqual(status, 200)
        self.assertIn("rows", action["task_view"]["chart_trace"])
        self.assertEqual(action["task_view"]["pump_strength"], pump)
        self.assertEqual(state["scale"]["sample_age_ms"], 250)
        self.assertEqual(state["scale"]["tare"], {"request_id": 3, "state": "none"})
        self.assertEqual(state["scale"]["brew_timer"], {
            "state": "running_unconfirmed"})
        self.assertTrue(state["scale"]["sample_fresh"])
        self.assertEqual(state["scale"]["selected_device"], {
            "address": "00:11:22:33:44:55", "address_type": 1})
        self.assertEqual(len(state["scale"]["candidates"]), 8)
        self.assertEqual(state["scale"]["candidates"][0], {
            "candidate_id": 0, "scan_generation": 5,
            "address": "00:11:22:33:44:00", "address_type": 1,
            "name": "BOOKOO Scale 00", "rssi": -60, "service_uuid": 0x0FFE})
        retained_scale_keys = set()
        def collect_keys(value):
            if isinstance(value, dict):
                retained_scale_keys.update(value)
                for child in value.values():
                    collect_keys(child)
            elif isinstance(value, list):
                for child in value:
                    collect_keys(child)
        collect_keys(state["scale"])
        diagnostic_scale_keys = {
            "diagnostic", "storage_debug", "probe_diagnostic",
            "nvs_probe", "att_rx", "att_mtu", "cccd_readback_status",
            "cccd_readback_length", "gatt_cccd_handle", "notification_callbacks_seen",
            "link_diagnostics", "resources", "probe", "filtered_weight_cg",
            "raw_byte_18", "invalid_frames", "last_error_code",
            "acknowledged_request_id", "transport_status", "started_us", "completed_us",
        }
        self.assertFalse(retained_scale_keys & diagnostic_scale_keys)
        self.assertEqual(state["network"], {"connected": True})
        self.assertNotIn("brew_temperature", state)
        self.assertNotIn("diagnostics", state["machine"])
        self.assertNotIn("to_gicar", state["machine"])

        node = shutil.which("node")
        if node is None:
            self.skipTest("Node.js is required for the serialized Monitor consumer witness")
        state_path = self.ui_root / "controller-state.json"
        state_path.write_text(serialized_state_body, encoding="utf-8")
        node_env = dict(os.environ)
        node_env["COFFEE_MONITOR_STATE_PATH"] = str(state_path)
        browser = subprocess.run(
            [node, "tools/test_browser_app.js"], cwd=Path(__file__).resolve().parents[1],
            env=node_env, capture_output=True, text=True, timeout=30)
        self.assertEqual(browser.returncode, 0,
                         browser.stdout + "\n" + browser.stderr)
        self.assertIn("PASS serialized /v1/state Monitor integration", browser.stdout)

        task_view._view = "recipes"
        status, recipes_state = self.invoke(
            "GET", "/v1/state", authorized=False, state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertEqual(len(recipes_state["graphs"]["temperature"]["points"]), 60)
        self.assertEqual(len(recipes_state["graphs"]["flow"]["points"]), 60)
        self.assertEqual(len(recipes_state["scale"]["candidates"]), 8)
        self.assertEqual(len(recipes_state["task_view"]["recipes"]), 8)
        self.assertEqual(len(recipes_state["task_view"]["chart_trace"]["rows"]),
                         TRACE_BINS)
        task_view._view = "history"
        status, independent = self.invoke(
            "GET", "/v1/state", state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertTrue(independent["graphs"]["temperature"]["full"])

        cursor = state["graphs"]["cursor"]
        encoded_cursor = quote(cursor, safe="")
        self.assertEqual(encoded_cursor, cursor,
                         "the cursor token uses only browser-unescaped URL characters")
        self.assertEqual(connection._query("/v1/state?cursor=" + encoded_cursor),
                         ("/v1/state", {"cursor": cursor}))
        machine["graph_sequence"] = 81
        machine["graph_head_us"] = base_us
        machine["temperature_graph_60s"] = machine["temperature_graph_60s"][1:] + [96.1]
        machine["heater_graph_60s"] = machine["heater_graph_60s"][1:] + [75]
        machine["temperature_graph_times_us"] = \
            machine["temperature_graph_times_us"][1:] + [base_us]
        machine["scale_flow_revision"] = 61
        machine["scale_flow_graph_60s"][-1] = [
            base_us, 0.99, 61, 60, 61]
        status, delta = self.invoke("GET", "/v1/state?cursor=" + encoded_cursor,
                                    state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertLess(self.last_response_bytes, baseline_bytes)
        self.assertEqual(len(delta["task_view"]["chart_trace"]["rows"]),
                         TRACE_BINS)
        self.assertEqual(delta["network"], {"connected": True})
        self.assertFalse(delta["graphs"]["temperature"]["full"])
        self.assertFalse(delta["graphs"]["flow"]["full"])
        self.assertEqual(delta["graphs"]["temperature"]["points"], [[0, 96.1, 75]])
        self.assertEqual(delta["graphs"]["flow"]["points"], [[0, 0.99, 61, 60]])
        status, second_client = self.invoke(
            "GET", "/v1/state?cursor=" + encoded_cursor,
            state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertEqual(second_client["graphs"]["temperature"]["points"],
                         [[0, 96.1, 75]])

        status, unchanged = self.invoke(
            "GET", "/v1/state?cursor=" +
            quote(delta["graphs"]["cursor"], safe=""),
            state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertEqual(unchanged["graphs"]["temperature"]["points"], [])
        self.assertEqual(unchanged["graphs"]["flow"]["points"], [])

        machine["scale_flow_epoch"] = 3
        machine["scale_flow_revision"] = 1
        machine["scale_flow_graph_60s"] = [point[:4] + [0]
                                            for point in machine["scale_flow_graph_60s"]]
        status, flow_reset = self.invoke(
            "GET", "/v1/state?cursor=" +
            quote(unchanged["graphs"]["cursor"], safe=""),
            state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertTrue(flow_reset["graphs"]["flow"]["full"])
        self.assertEqual(len(flow_reset["graphs"]["flow"]["points"]), 60)

        machine["graph_epoch"] = 4
        machine["graph_sequence"] = 82
        machine["temperature_graph_60s"] = [96.2]
        machine["heater_graph_60s"] = [70]
        machine["temperature_graph_times_us"] = [base_us + 1000000]
        status, reset = self.invoke(
            "GET", "/v1/state?cursor=" +
            quote(unchanged["graphs"]["cursor"], safe=""),
            state_provider=state_provider)
        self.assertEqual(status, 200)
        self.assertTrue(reset["graphs"]["temperature"]["full"])
        self.assertEqual(reset["graphs"]["temperature"]["points"],
                         [[1000, 96.2, 70]])

        changed_runtime = lambda: {**state_provider(), "runtime_id": "runtime-next"}
        status, reconnected = self.invoke(
            "GET", "/v1/state?cursor=" + quote(reset["graphs"]["cursor"], safe=""),
            state_provider=changed_runtime)
        self.assertEqual(status, 200)
        self.assertTrue(reconnected["graphs"]["temperature"]["full"])
        self.assertTrue(reconnected["graphs"]["flow"]["full"])

        machine["graph_sequence"] = 200
        machine["temperature_graph_60s"] = [96.0] * 60
        machine["heater_graph_60s"] = [50] * 60
        machine["temperature_graph_times_us"] = [base_us + index * 1000000
                                                  for index in range(60)]
        machine["scale_flow_revision"] = 160
        machine["scale_flow_graph_60s"] = [
            [base_us + index * 1000000, 0.5, index + 100,
             index + 100, index + 100]
            for index in range(60)]
        status, expired = self.invoke(
            "GET", "/v1/state?cursor=" +
            quote(reconnected["graphs"]["cursor"], safe=""),
            state_provider=changed_runtime)
        self.assertEqual(status, 200)
        self.assertTrue(expired["graphs"]["temperature"]["full"])
        self.assertTrue(expired["graphs"]["flow"]["full"])
        status, invalid = self.invoke(
            "GET", "/v1/state?cursor=invalid", state_provider=changed_runtime)
        self.assertEqual(status, 200)
        self.assertTrue(invalid["graphs"]["temperature"]["full"])
        self.assertTrue(invalid["graphs"]["flow"]["full"])

        huge = lambda: {"runtime_id": "runtime-test", "machine": {},
                        "output_stop": {"diagnostics": "x" * 17000}}
        status, large = self.invoke("GET", "/v1/state", state_provider=huge)
        self.assertEqual(status, 200)
        self.assertEqual(large["output_stop"], huge()["output_stop"])
        self.assertEqual(_decode_json(json.dumps(huge()).encode()), huge())

    def test_state_uses_light_provider_and_health_reads_diagnostics_on_demand(self):
        calls = {"live": 0, "detail": 0}

        def live():
            calls["live"] += 1
            return {"runtime_id": "runtime-test", "machine": {},
                    "network": {"connected": True, "diagnostics": "ignored"},
                    "task_view": {"view": "ready", "recipe": {"name": "Pinoro"}},
                    "transport": {"state": "running",
                                  "generated_command_available": True},
                    "data_plane": {"shot_admission_dropped": 2}}

        def detailed():
            calls["detail"] += 1
            return {"network": {"connected": True},
                    "control_worker": {"last_step_us": 4200},
                    "async_loop": {"last_lag_ms": 1}}

        status, state = self.invoke("GET", "/v1/state",
                                    state_provider=detailed,
                                    live_state_provider=live)
        self.assertEqual(status, 200)
        self.assertEqual(calls, {"live": 1, "detail": 0})
        self.assertEqual(state["network"], {"connected": True})
        self.assertEqual(state["task_view"]["recipe"]["name"], "Pinoro")
        self.assertEqual(state["data_plane"]["shot_admission_dropped"], 2)
        status, health = self.invoke("GET", "/v1/health",
                                     state_provider=detailed,
                                     live_state_provider=live)
        self.assertEqual(status, 200)
        self.assertEqual(calls, {"live": 1, "detail": 1})
        self.assertEqual(health["async_loop"]["last_lag_ms"], 1)

    def test_config_command_and_ranged_log_receipts(self):
        status, receipt = self.invoke(
            "PUT", "/v1/config", {"target_temperature_c": 96.5})
        self.assertEqual(status, 202)
        self.assertEqual(receipt["job_id"], 7)
        self.assertEqual(self.brew_temperature.target_updates[-1], (96.5, False))
        self.assertFalse(any(call[0] == "target" for call in self.native.calls),
                         "legacy target changes must use the shared settings owner")
        status, files = self.invoke("GET", "/v1/logs")
        self.assertEqual(status, 200)
        filename = files["files"][0]["name"]
        status, receipt = self.invoke("POST", "/v1/logs/range",
                                      {"filename": filename, "offset": 0,
                                       "length": 4})
        self.assertEqual((status, receipt["job_id"]), (202, 8))
        status, page = self.invoke("GET", "/v1/jobs/8")
        self.assertEqual(status, 200)
        self.assertEqual(page["data_base64"], "ZGF0YQ==")
        status, command = self.invoke(
            "POST", "/v1/commands",
            {"direction": "gicar_to_lcc", "payload_hex": "8110"})
        self.assertEqual((status, command["id"], command["state"]),
                         (202, 9, "queued"))
        status, receipt = self.invoke("GET", "/v1/commands/9")
        self.assertEqual((status, receipt["state"]), (200, "completed"))
        self.assertIn(("command", "gicar_to_lcc", b"\x81\x10"), self.native.calls)

    def test_config_settings_share_revision_owner_and_preserve_async_receipts(self):
        settings = {"target_temperature_c": 95.0, "kp": 0.21}
        body = {"runtime_id": "runtime-settings", "expected_revision": 3,
                "request_id": "browser-save-1", "settings": settings,
                "enabled": True, "steam_enabled": False,
                "preheat_enabled": True}
        status, receipt = self.invoke("PUT", "/v1/config", body)
        self.assertEqual((status, receipt["config_job_id"], receipt["state"]),
                         (202, 9, "queued"))
        self.assertEqual(self.brew_temperature.updates[-1],
                         (settings, 3, "browser-save-1", "runtime-settings",
                          True, False, True))
        status, job = self.invoke("GET", "/v1/config/jobs/9")
        self.assertEqual((status, job["state"], job["target_job_id"]),
                         (200, "completed", 7))
        status, error = self.invoke("PUT", "/v1/config", {
            **body, "request_id": "browser-save-stale", "expected_revision": 2})
        self.assertEqual((status, error["error"]["code"]), (409, "stale_revision"))
        status, error = self.invoke("PUT", "/v1/config", {
            "expected_revision": 3, "request_id": "missing-runtime",
            "settings": settings})
        self.assertEqual((status, error["error"]["code"]), (400, "invalid_runtime"))

    def test_thermal_model_status_and_explicit_reset_route(self):
        status, config = self.invoke("GET", "/v1/config")
        self.assertEqual(status, 200)
        learning = config["temperature_learning"]
        self.assertEqual(learning["thermal_model"]["fit_reason"], "accepted")
        self.assertEqual(learning["thermal_model"]["fit_shot_id"], "shot-1")
        self.assertEqual(config["active_thermal_model"]["source"], "learned")

        path = "/v1/config/temperature-learning/reset"
        status, error = self.invoke("POST", path,
                                    {"runtime_id": "stale-runtime"})
        self.assertEqual((status, error["error"]["code"]),
                         (409, "stale_runtime"))
        status, receipt = self.invoke("POST", path,
            {"runtime_id": "runtime-settings"})
        self.assertEqual((status, receipt["job_id"], receipt["state"]),
                         (202, 12, "queued"))
        self.assertEqual(self.brew_temperature.learning_resets,
                         [("runtime-settings", None)])
        status, error = self.invoke("POST", path,
            {"runtime_id": "runtime-settings", "unexpected": True})
        self.assertEqual((status, error["error"]["code"]),
                         (400, "invalid_temperature_learning_reset"))
        status, error = self.invoke("POST", path,
            {"runtime_id": "runtime-settings"}, brew_temperature=None)
        self.assertEqual((status, error["error"]["code"]),
                         (503, "temperature_learning_unavailable"))

    def test_config_fails_closed_without_shared_owner(self):
        status, error = self.invoke("GET", "/v1/config",
                                    brew_temperature=None)
        self.assertEqual((status, error["error"]["code"]),
                         (503, "configuration_unavailable"))

    def test_legacy_target_validation_errors_are_client_errors(self):
        status, error = self.invoke(
            "PUT", "/v1/config", {"target_temperature_c": -1.0})
        self.assertEqual((status, error["error"]["code"]),
                         (400, "invalid_setting"))

    def test_manual_control_routes_are_public_flat_and_use_explicit_service(self):
        status, missing = self.invoke("GET", "/v1/control", authorized=False)
        self.assertEqual(status, 503)
        self.assertEqual(missing["error"]["code"], "control_service_unavailable")
        status, missing = self.invoke(
            "POST", "/v1/control",
            {"runtime_id": "runtime-test", "client_id": "browser-a",
             "request_id": "req-missing", "action": "release"},
            authorized=False)
        self.assertEqual(status, 503)
        self.assertEqual(missing["error"]["code"], "control_service_unavailable")

        class ControlStub:
            def __init__(self):
                self.calls = []
                self.provider_bind_calls = 0

            def bind_output_stop_scale_provider(self, _provider):
                self.provider_bind_calls += 1

            def manual_snapshot(self):
                return {"available": True, "runtime_id": "runtime-test",
                        "signals": {}, "heat": {"mode": "auto"},
                        "requests": []}

            def manual_command(self, runtime_id, client_id, request_id, action):
                self.calls.append((runtime_id, client_id, request_id, action))
                return {"available": True, "runtime_id": runtime_id,
                        "signals": {}, "heat": {"mode": "auto"},
                        "requests": [], "request_id": request_id,
                        "result": {"state": "accepted"}}

        control = ControlStub()
        status, snapshot = self.invoke("GET", "/v1/control", authorized=False,
                                       control_service=control)
        self.assertEqual(status, 200)
        self.assertTrue(snapshot["available"])
        body = {"runtime_id": "runtime-test", "client_id": "browser-a",
                "request_id": "req-1", "action": "set",
                "signal": "brew_button", "value": "on"}
        status, result = self.invoke("POST", "/v1/control", body,
                                     authorized=False,
                                     control_service=control)
        self.assertEqual(status, 200)
        self.assertEqual(result["request_id"], "req-1")
        self.assertEqual(result["result"]["state"], "accepted")
        self.assertNotIn("snapshot", result)
        self.assertEqual(control.calls, [("runtime-test", "browser-a", "req-1",
                                          {"action": "set", "signal": "brew_button",
                                           "value": "on"})])
        self.assertEqual(control.provider_bind_calls, 0,
                         "HTTP requests use the composed service without rewiring it")

    def test_manual_http_owner_poll_yields_to_async_loop(self):
        control = SimpleNamespace()
        control.request = {"state": "queued", "result": None, "error": None}
        control.owner_progress = 0

        def submit(runtime_id, client_id, request_id, action):
            control.submitted = (runtime_id, client_id, request_id, action)
            return control.request

        def status(request):
            return request["state"], request["result"], request["error"]

        def register_waiter(request, waiter):
            if request["state"] == "complete":
                return True
            request.setdefault("_waiters", []).append(waiter)
            return False

        def unregister_waiter(request, waiter):
            try:
                request.get("_waiters", []).remove(waiter)
            except ValueError:
                pass

        control.submit_manual_command = submit
        control.register_owner_request_waiter = register_waiter
        control.owner_request_wait_status = status
        control.unregister_owner_request_waiter = unregister_waiter
        body = {"runtime_id": "runtime-test", "client_id": "browser-a",
                "request_id": "async-1", "action": "set",
                "signal": "brew_path_pump", "value": "on"}
        body_bytes = json.dumps(body).encode()
        request = SimpleNamespace(method="POST", path="/v1/control",
            headers={"content-length": str(len(body_bytes))})
        writer = FakeWriter()

        async def finish_owner_request():
            for _ in range(3):
                await asyncio.sleep(0.002)
                control.owner_progress += 1
            control.request.update(state="complete", result={
                "available": True, "runtime_id": "runtime-test",
                "request_id": "async-1", "result": {"state": "accepted"}})
            for waiter in control.request.pop("_waiters", ()):
                waiter.set()

        async def scenario():
            handler = asyncio.create_task(_application(
                request, FakeStream(body_bytes), writer, "test-token",
                self.native, lambda: {},
                control_service=control,
                ui_root=str(self.ui_root)))
            owner = asyncio.create_task(finish_owner_request())
            await handler
            await owner

        asyncio.run(scenario())
        head, payload = bytes(writer.output).split(b"\r\n\r\n", 1)
        self.assertEqual(int(head.split(b"\r\n", 1)[0].split()[1]), 200)
        result = json.loads(payload.decode())
        self.assertEqual(result["request_id"], "async-1")
        self.assertEqual(control.owner_progress, 3,
                         "HTTP must yield while the control owner works")
        self.assertEqual(control.submitted[2], "async-1")

    def test_manual_owner_wait_timeout_unregisters_event_waiter(self):
        class PendingOwner:
            def __init__(self):
                self.waiters = []
                self.timed_out = None

            def register_owner_request_waiter(self, _request, waiter):
                self.waiters.append(waiter)
                return False

            def owner_request_wait_status(self, _request):
                return "running", None, None

            def unregister_owner_request_waiter(self, _request, waiter):
                self.waiters.remove(waiter)

            def owner_request_timeout(self, request):
                self.timed_out = request
                return NativeTransportError("manual_control_unknown",
                                            "completion outcome is unknown")

        owner = PendingOwner()
        request = {"kind": "manual_command", "state": "running"}
        with self.assertRaises(NativeTransportError) as raised:
            asyncio.run(_wait_control_owner_request(
                owner, request, timeout_ms=5))
        self.assertEqual(raised.exception.code, "manual_control_unknown")
        self.assertIs(owner.timed_out, request)
        self.assertEqual(owner.waiters, [])

    def test_manual_control_mutations_keep_typed_conflict_status(self):
        class ConflictControl:
            def manual_snapshot(self):
                return {"available": True}

            def manual_command(self, *args):
                raise NativeTransportError("manual_signal_conflict",
                                           "signal belongs to another client")

        status, payload = self.invoke(
            "POST", "/v1/control",
            {"runtime_id": "runtime-test", "client_id": "browser-b",
             "request_id": "conflict-1", "action": "set",
             "signal": "brew_button", "value": "off"},
            authorized=False,
            control_service=ConflictControl())
        self.assertEqual(status, 409)
        self.assertEqual(payload["error"]["code"], "manual_signal_conflict")

    def test_board_serves_dashboard_assets_without_api_credentials(self):
        for path, expected in (("/", b"<h1>Victoria</h1>"),
                               ("/app.js?v=2", b"console.log('ui');")):
            request = SimpleNamespace(method="GET", path=path, headers={})
            writer = FakeWriter()
            asyncio.run(_application(
                request, FakeStream(), writer, "test-token", self.native,
                lambda: {}, ui_root=str(self.ui_root)))
            head, body = bytes(writer.output).split(b"\r\n\r\n", 1)
            self.assertEqual(int(head.split(b"\r\n", 1)[0].split()[1]), 200)
            self.assertEqual(body, expected)

    def test_board_streams_embedded_assets_by_default_without_credentials(self):
        expected = b"embedded browser asset\0" * 150
        source = io.BytesIO(expected)
        request = SimpleNamespace(method="GET", path="/app.js?v=2", headers={})
        writer = FakeWriter()
        with mock.patch.object(connection._release_assets, "open_asset",
                               return_value=source) as opened:
            asyncio.run(_application(request, FakeStream(), writer, "test-token",
                                     self.native, lambda: {}))
        opened.assert_called_once_with("browser/app.js.z")
        head, body = bytes(writer.output).split(b"\r\n\r\n", 1)
        self.assertEqual(int(head.split(b"\r\n", 1)[0].split()[1]), 200)
        self.assertIn(("Content-Length: %d" % len(expected)).encode(), head)
        self.assertEqual(body, expected)
        self.assertTrue(source.closed)

    def test_board_serves_installation_assets_without_credentials(self):
        web = Path(__file__).resolve().parents[1] / "web"
        manifest = json.loads((web / "manifest.webmanifest").read_text())
        assets = [("manifest.webmanifest", "application/manifest+json"),
                  ("icon.svg", "image/svg+xml"), ("icon-180.png", "image/png")]
        assets += [(icon["src"], icon["type"]) for icon in manifest["icons"]]
        for filename, content_type in assets:
            with self.subTest(asset=filename):
                request = SimpleNamespace(method="GET", path="/" + filename, headers={})
                writer = FakeWriter()
                asyncio.run(_application(
                    request, FakeStream(), writer, "test-token", self.native,
                    lambda: {}, ui_root=str(web)))
                head, body = bytes(writer.output).split(b"\r\n\r\n", 1)
                self.assertEqual(int(head.split(b"\r\n", 1)[0].split()[1]), 200)
                self.assertIn(("Content-Type: " + content_type).encode(), head)
                self.assertEqual(body, (web / filename).read_bytes())

    def test_workspace_requires_auth_and_oversized_commands_never_reach_native_owner(self):
        status, _ = self.invoke("GET", "/v1/discovery", authorized=False)
        self.assertEqual(status, 401)
        oversized = SimpleNamespace(method="PUT", path="/v1/config",
                                    headers={"authorization": "Bearer test-token",
                                             "content-length": "513"})
        writer = FakeWriter()
        asyncio.run(_application(
            oversized, FakeStream(b"x" * 513), writer, "test-token", self.native,
            lambda: {}, ui_root=str(self.ui_root)))
        status = int(bytes(writer.output).split(b"\r\n", 1)[0].split()[1])
        self.assertEqual(status, 400)
        self.assertFalse(any(call[0] == "command" for call in self.native.calls))

    def test_display_capture_routes_are_authenticated_and_keep_frame_identity(self):
        capture_id = "0123456789abcdef0123456789abcdef"
        runtime = "runtime-display-test"
        status, _ = self.invoke("POST", "/v1/display/captures",
                                {"capture_id": capture_id,
                                 "expected_runtime": runtime}, authorized=False)
        self.assertEqual(status, 401)
        self.assertEqual(self.native.display_calls, [])

        status, receipt = self.invoke(
            "POST", "/v1/display/captures",
            {"capture_id": capture_id, "expected_runtime": runtime})
        self.assertEqual((status, receipt["state"], receipt["capture_id"]),
                         (202, "pending", capture_id))
        status, _ = self.invoke(
            "GET", "/v1/display/captures/%s?expected_runtime=%s" %
            (capture_id, runtime), authorized=False)
        self.assertEqual(status, 401)
        status, metadata = self.invoke(
            "GET", "/v1/display/captures/%s?expected_runtime=%s" %
            (capture_id, runtime))
        self.assertEqual((status, metadata["state"], metadata["runtime_id"]),
                         (200, "ready", runtime))
        status, _ = self.invoke(
            "GET", "/v1/display/captures/%s/range?expected_runtime=%s&offset=0&length=3" %
            (capture_id, runtime), authorized=False)
        self.assertEqual(status, 401)
        status, page = self.invoke(
            "GET", "/v1/display/captures/%s/range?expected_runtime=%s&offset=0&length=3" %
            (capture_id, runtime))
        self.assertEqual((status, page["data_base64"], page["length"]),
                         (200, "UkdC", 3))
        status, _ = self.invoke(
            "GET", "/v1/display/captures/%s/range?expected_runtime=%s&offset=230400&length=1" %
            (capture_id, runtime))
        self.assertEqual(status, 400)
        status, _ = self.invoke(
            "POST", "/v1/display/captures/%s/release" % capture_id,
            {"expected_runtime": runtime}, authorized=False)
        self.assertEqual(status, 401)
        status, released = self.invoke(
            "POST", "/v1/display/captures/%s/release" % capture_id,
            {"expected_runtime": runtime})
        self.assertEqual((status, released["released"]), (200, True))
        self.assertEqual([item[0] for item in self.native.display_calls],
                         ["request", "status", "read", "read", "release"])


if __name__ == "__main__":
    unittest.main()
