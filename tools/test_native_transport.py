"""Focused host witnesses for the typed native controller surface."""
import ast
import copy
import hashlib
import json
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source

from firmware.hardware_profile import ProfileError, validate_profile
from firmware.native_transport import (MAX_COMMAND_BYTES, MAX_LOG_PAGE_BYTES,
                                       TRANSPORT_REVISION, NativeTransport,
                                       NativeTransportError)
from firmware.workspace import Workspace


ROOT = Path(__file__).resolve().parents[1]
CORE_DIR = ROOT / "firmware/native_transport"


def telemetry_test_constants(source, cleaning=True):
    """Compile current production timing values into telemetry witnesses."""
    names = ("kNoGraphPoint", "kFreshMs")
    if cleaning:
        names += ("kCleaningChordWindowUs",)
    return "\n".join(re.search(
        r"^constexpr [^;\n]+\b" + name + r"\s*=[^;]+;", source, re.M
    ).group(0) for name in names) + "\n"


def telemetry_test_prelude(source, cleaning=True, observation_owner=False):
    headers = (
        '#include "data_plane.h"',
        '#include "gicar_egress_parser.hpp"',
        '#include "brew_observations.hpp"',
        '#include "coffee_ble.h"',
        '#include "brew_runtime.h"',
        '#include "brew_safety.h"',
        '#include "builtin_protocol.h"',
        '#include "pump_strength_state.hpp"',
        '#include "shot_recorder.h"',
        '#include "bookoo_scale_timer.h"',
        "#include <cassert>",
        "#include <cmath>",
        "#include <climits>",
        "#include <cstring>",
    )
    declarations = r'''
struct BrewPumpDecisionScratch;
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *output) {
    if (output == nullptr) return false;
    *output = {};
    return true;
}
void coffee_brew_runtime_status(coffee_brew_status_t *status) {
    *status = {};
}
int s_lock = 0;
uint64_t s_machine_powered_at_us = 0;
coffee_data_plane_status_t s_status = {};
float s_target_c = 94.0f;
float s_steam_target_c = 140.0f;
coffee_pump_strength_state_t s_pump_strength = {};
void pump_strength_notify_worker() {}
extern "C" void coffee_uart_startup_prime_cancel() {}
coffee_machine_snapshot_t s_snapshot = {};
coffee_machine_event_ring_t *s_machine_event_ring = nullptr;
uint32_t s_display_generation = 0;
bool s_native_request_recipe_valid = false;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
uint64_t now_us() { return 1000; }
bool display_snapshot_changed(const coffee_machine_snapshot_t &,
                              const coffee_machine_snapshot_t &) {
    return true;
}
'''
    observation_declaration = (
        "BrewObservationOwner s_brew_observations = {};\n"
        if observation_owner else "")
    return "\n".join(headers) + "\n" + telemetry_test_constants(
        source, cleaning) + observation_declaration + declarations


def proxy_profile():
    profile = json.loads((ROOT / "firmware/hardware.json").read_text())
    return profile


def revisioned_profile(profile):
    raw = (json.dumps(profile, sort_keys=True, separators=(",", ":")) + "\n").encode()
    return raw, hashlib.sha256(raw).hexdigest()


class FakeNativeDriver:
    def __init__(self):
        self.calls = []
        self.current = {"state": "stopped", "stopped": True,
                        "generated_command_available": False,
                        "generated_command_count": 0}
        self.commands = {}
        self.jobs = {}
        self.shot_job_id = 100
        self.target = 94.0
        self.touch_batch = {"newest_sequence": 0, "lost": 0, "records": []}
        self.display_commands = None
        self.display_busy = False
        self.display_wake_result = True
        self.pump_i2c_diagnostics = {
            "i2c_version_transfer_result_valid": False,
            "i2c_version_transfer_result": None,
            "i2c_address_probe_result_valid": False,
            "i2c_address_probe_result": None,
        }

    def sound_configure(self, volume, muted):
        self.calls.append(("sound_configure", volume, muted))

    def data_start(self, runtime_id, profile_revision):
        self.calls.append(("data_start", runtime_id, profile_revision))

    def start(self, lcc, gicar, revision, expected, runtime_id):
        self.calls.append(("start", lcc, gicar, revision, expected, runtime_id))
        self.current.update({"state": "starting", "stopped": False,
                             "generated_command_available": False})

    def stop(self):
        self.calls.append(("stop",))
        self.current.update({"state": "stopping", "stopped": False,
                             "generated_command_available": False})

    def status(self):
        self.calls.append(("status",))
        return dict(self.current)

    def live_status(self):
        self.calls.append(("live_status",))
        return {"state": self.current.get("state"),
                "generated_command_available": self.current.get(
                    "generated_command_available"),
                "diagnostics": "must not escape"}

    def live_data_status(self):
        self.calls.append(("live_data_status",))
        return {"shot_history_revision": 7,
                "active_path": "/logs/active", "shot_live_phase": "machine",
                "shot_live_start_monotonic_us": 100,
                "native_request_valid": True,
                "native_request_requested_monotonic_us": 50,
                "native_request_shot_id": "shot-request",
                "shot_live_scale_eligible": 1,
                "shot_live_has_last_weight_delta": 1,
                "shot_live_last_weight_delta_cg": 321,
                "shot_live_scale_quality_flags": 0,
                "diagnostics": "must not escape"}

    def snapshot(self):
        return {"temperature_c": 92.5, "target_temperature_c": self.target,
                "sample_age_ms": 100, "heater_percent": 50,
                "timer_state": "ready", "temperature_graph_60s": [92.0, 92.5]}

    def data_status(self):
        return {"storage_state": "ready", "storage_queue_depth": 0,
                "shot_store_state": "ready", "shot_store_error": None,
                "shot_queue_depth": 0, "shot_queue_high_water": 2,
                "shot_queue_dropped": 0, "shot_admission_dropped": 1,
                "shot_loss_generation": 0,
                "storage_operation": "idle",
                "storage_stack_min_free_bytes": 4096,
                "storage_queue_high_water": 3, "storage_dropped_records": 0,
                "storage_write_last_us": 42, "storage_flush_last_us": 55,
                "display_renders": 4, "display_push_last_us": 80,
                "display_ui_available": 1, "display_ui_stale": 0,
                "display_ui_storage_available": 1,
                "display_ui_generation": 7,
                "shot_live_phase": "tail", "shot_live_id": "shot-9",
                "shot_live_scale_eligible": 1,
                "shot_live_has_machine_end": 1,
                "shot_live_start_monotonic_us": 100,
                "shot_live_machine_end_us": 200,
                "shot_live_has_cup_onset": 1,
                "shot_live_cup_onset_us": 150,
                "shot_live_has_last_weight_delta": 1,
                "shot_live_last_weight_delta_cg": 321,
                "shot_live_scale_quality_flags": 4,
                "shot_live_scale_tail_reason": 2,
                "shot_live_scale_policy_revision": 1,
                "shot_live_tail_deadline_us": 10200}

    def storage_failure_diagnostics(self):
        self.calls.append(("storage_failure_diagnostics",))
        return {"first_capture_failure": {"error_number": 28},
                "first_shot_store_failure": {"result_code": 10}}

    def resource_heap_snapshot(self):
        self.calls.append(("resource_heap_snapshot",))
        return {"psram_heap_available": True, "psram_heap_free_bytes": 1024,
                "psram_heap_min_free_bytes": 900,
                "psram_heap_largest_free_block": 512}

    def recipe_selected(self):
        return json.dumps({"id": "unspecified", "revision": 1,
                           "name": "Unspecified", "coffee_kind": None,
                           "coffee_beans": None, "coffee_weight_g": None,
                           "grind_number": None, "grind_letter": None,
                           "target_time_s": None, "target_output_g": None,
                           "target_temperature_c": None,
                           "pump_strength_percent": 100,
                           "is_unspecified": True, "archived": False})

    def shot_live_recipe(self):
        self.calls.append(("shot_live_recipe",))
        return json.dumps({"id": "espresso", "revision": 4,
            "name": "Shot snapshot", "coffee_weight_g": 18.0,
            "target_time_s": 28.0, "target_output_g": 36.0,
            "target_temperature_c": 94.0, "is_unspecified": False,
            "pump_strength_percent": 100,
            "archived": False})

    def pump_strength_status(self):
        self.calls.append(("pump_strength_status",))
        status = {"idle_generation": 7, "desired_generation": 3,
                "worker_available": True,
                "shot_active": False, "selected_recipe_id": "espresso",
                "selected_recipe_revision": 4, "selected_percent": 100,
                "override_pending": False, "override_active": False,
                "desired_percent": 100,
                "acknowledged_valid": True, "acknowledged_percent": 100,
                "set_ack_uncertain": False,
                "recovery_pending": False,
                "dimmer_level_valid": True, "dimmer_level_percent": 75,
                "selected_interface_mode": "uart",
                "interface_selection_persisted": True,
                "interface_transition_pending": False,
                "interface_mode": "uart", "interface_connected": True,
                "readiness": "waiting", "frequency_valid": True,
                "frequency_hz": 49, "calibration_ready": True,
                "error": None}
        status.update(self.pump_i2c_diagnostics)
        return status

    def pressure_status(self):
        self.calls.append(("pressure_status",))
        return {"state": "connected", "sample_fresh": True,
                "sample_age_ms": 17, "adc_code": 6000,
                "sensor_voltage_v": 2.2875,
                "raw_pressure_bar": 7.15,
                "filtered_pressure_bar": 7.15,
                "quality_flags": 0, "calibration_version": 1,
                "calibration_state": "uncommissioned"}

    def pump_strength_override(self, *args):
        self.calls.append(("pump_strength_override",) + args)
        return True

    def pump_strength_reset(self, *args):
        self.calls.append(("pump_strength_reset",) + args)
        return True

    def pump_interface_select(self, *args):
        self.calls.append(("pump_interface_select",) + args)
        return True

    def _shot_request(self, kind, operation, *args):
        self.calls.append((operation,) + args)
        job_id = self.shot_job_id
        self.shot_job_id += 1
        if operation == "recipe_create":
            value = {"id": args[0], "revision": 1, "name": args[1],
                     "coffee_kind": args[2], "coffee_beans": args[3],
                     "coffee_weight_g": args[4], "grind_number": args[5],
                     "grind_letter": args[6], "target_time_s": args[7],
                     "target_output_g": args[8],
                     "target_temperature_c": args[9] or None,
                     "pump_strength_percent": args[10],
                     "preinfusion_enabled": args[11],
                     "preinfusion_start_percent": args[12],
                     "preinfusion_target_pressure_mbar": args[13],
                     "bloom_duration_s": args[14],
                     "pressurized_bloom_duration_s": args[15],
                     "is_unspecified": False,
                     "archived": False}
        elif operation == "shot_page":
            value = {"items": [], "offset": args[0],
                     "next_offset": args[0], "eof": True}
        elif operation == "shot_statistics_page":
            value = {"snapshot_rowid": 42, "items": [],
                     "next_cursor": None}
        elif operation == "shot_samples":
            value = {"items": [], "offset": args[1],
                     "next_offset": args[1], "eof": True}
        elif operation == "shot_scale_events":
            value = {"items": [], "offset": args[1],
                     "next_offset": args[1], "eof": True}
        elif operation == "shot_pressure_events":
            value = {"items": [], "offset": args[1],
                     "next_offset": args[1], "eof": True}
        elif operation in ("recording_samples", "recording_scale_events",
                           "recording_pressure_events"):
            value = {"items": [], "offset": args[1],
                     "next_offset": args[1], "eof": True}
        else:
            value = {"items": [], "offset": 0, "next_offset": 0,
                     "eof": True}
        payload = json.dumps(value).encode("utf-8")
        self.jobs[job_id] = {"id": job_id, "kind": kind,
                             "state": "completed", "bytes": payload,
                             "error": None, "eof": True,
                             "length": len(payload),
                             "next_offset": value.get("next_offset", 0)}
        return job_id

    def recipe_page(self, offset, limit, include_archived):
        return self._shot_request("recipe", "recipe_page", offset, limit,
                                  include_archived)

    def recipe_detail(self, recipe_id, revision):
        return self._shot_request("recipe", "recipe_detail", recipe_id, revision)

    def recipe_create(self, *args):
        return self._shot_request("recipe", "recipe_create", *args)

    def recipe_revise(self, *args):
        return self._shot_request("recipe", "recipe_revise", *args)

    def recipe_archive(self, *args):
        return self._shot_request("recipe", "recipe_archive", *args)

    def recipe_select(self, *args):
        return self._shot_request("recipe", "recipe_select", *args)

    def shot_page(self, offset, limit):
        return self._shot_request("shot", "shot_page", offset, limit)

    def shot_statistics_page(self, *args):
        return self._shot_request("shot", "shot_statistics_page", *args)

    def shot_detail(self, shot_id):
        return self._shot_request("shot", "shot_detail", shot_id)

    def shot_samples(self, shot_id, offset, limit):
        return self._shot_request("shot", "shot_samples", shot_id, offset,
                                  limit)

    def shot_scale_events(self, shot_id, offset, limit):
        return self._shot_request("shot", "shot_scale_events", shot_id,
                                  offset, limit)

    def shot_pressure_events(self, shot_id, offset, limit):
        return self._shot_request("shot", "shot_pressure_events", shot_id,
                                  offset, limit)

    def recording_samples(self, shot_id, offset, limit, columns=False,
                          thermal=False):
        args = (shot_id, offset, limit, True, True) if thermal else \
            (shot_id, offset, limit, True) if columns else \
            (shot_id, offset, limit)
        return self._shot_request("shot", "recording_samples", *args)

    def recording_scale_events(self, shot_id, offset, limit, columns=False):
        args = (shot_id, offset, limit, True) if columns else \
            (shot_id, offset, limit)
        return self._shot_request("shot", "recording_scale_events", *args)

    def recording_pressure_events(self, shot_id, offset, limit, columns=False):
        args = (shot_id, offset, limit, True) if columns else \
            (shot_id, offset, limit)
        return self._shot_request("shot", "recording_pressure_events", *args)

    def display_ui_validate(self, commands):
        self.calls.append(("display_ui_validate", commands))
        return bool(commands and commands[0][0] == "fillScreen")

    def display_ui_publish(self, commands):
        self.calls.append(("display_ui_publish", commands))
        if self.display_busy:
            return False
        self.display_commands = copy.deepcopy(commands)
        return True

    def display_ui_wake(self, expected_runtime, seconds):
        self.calls.append(("display_ui_wake", expected_runtime, seconds))
        return self.display_wake_result

    def ota_upload_begin(self, transaction_id, size, sha256, release_id):
        self.calls.append(("ota_upload_begin", transaction_id, size, sha256,
                           release_id))
        return {"transaction_id": transaction_id, "state": "receiving"}

    def ota_candidate_restore(self, transaction_id, size, sha256, release_id):
        self.calls.append(("ota_candidate_restore", transaction_id, size,
                           sha256, release_id))
        return {"job_id": 41, "state": "queued"}

    def ota_upload_stream(self, transaction_id, offset, socket_fd, prefix, length):
        self.calls.append(("ota_upload_stream", transaction_id, offset, socket_fd, prefix, length))
        return {"transaction_id": transaction_id, "state": "queued",
                "offset": offset, "bytes": length}

    def ota_upload_complete(self, transaction_id):
        self.calls.append(("ota_upload_complete", transaction_id))
        return {"transaction_id": transaction_id, "state": "verifying"}

    def ota_status(self, transaction_id):
        self.calls.append(("ota_status", transaction_id))
        return {"transaction_id": transaction_id, "state": "staged",
                "previous_release_id": "4" * 64}

    def ota_activate(self, transaction_id, machine_off):
        self.calls.append(("ota_activate", transaction_id, machine_off))
        return {"transaction_id": transaction_id, "state": "activating"}

    def boot_confirm(self, release_id):
        self.calls.append(("boot_confirm", release_id))
        return 32

    def boot_confirm_status(self, job_id):
        self.calls.append(("boot_confirm_status", job_id))
        return {"id": job_id, "state": "completed"}

    def set_target(self, temperature):
        self.calls.append(("set_target", temperature))
        self.target = temperature
        self.jobs[11] = {"id": 11, "kind": "configuration", "state": "queued",
                         "target_temperature_c": temperature, "bytes": b""}
        return 11

    def set_target_profile(self, temperature):
        self.calls.append(("set_target_profile", temperature))
        self.target = temperature
        return True

    def touch_events(self, after_sequence, limit):
        self.calls.append(("touch_events", after_sequence, limit))
        return self.touch_batch

    def log_files(self):
        return [{"name": "capture-20261014T100000Z.jsonl", "size_bytes": 8192}]

    def resource_history_submit(self, line):
        self.calls.append(("resource_history_submit", line))
        return True

    def request_log_range(self, filename, offset, length):
        self.calls.append(("request_log_range", filename, offset, length))
        self.jobs[12] = {"id": 12, "kind": "log_range", "state": "queued",
                         "filename": filename, "next_offset": offset,
                         "length": 0, "bytes": b"", "eof": False}
        return 12

    def job(self, job_id):
        result = dict(self.jobs[job_id])
        if result.get("length", 0) > 4096:
            result["bytes"] = b""
        return result

    def job_payload(self, job_id, offset):
        self.calls.append(("job_payload", job_id, offset))
        return self.jobs[job_id]["bytes"][offset:offset + 4096]

    def enqueue_command(self, direction, payload):
        self.calls.append(("enqueue_command", direction, payload))
        self.current.update({"state": "running", "stopped": False,
                             "generated_command_available": True})
        self.current["generated_command_count"] += 1
        self.commands[21] = {"id": 21, "state": "queued", "direction": direction,
                             "bytes_requested": len(payload), "bytes_enqueued": 0,
                             "error": "none"}
        return dict(self.commands[21])

    def command_status(self, command_id):
        return dict(self.commands[command_id])


class NativeCoreTests(unittest.TestCase):
    def test_transport_revision_tracks_directional_uart_scheduling(self):
        native = read_native_source((CORE_DIR / "coffee_uart.c"))
        runtime = json.loads((ROOT / "firmware/runtime.json").read_text(
            encoding="utf-8"))
        self.assertEqual(TRANSPORT_REVISION, "coffee-uart-native-v5")
        self.assertIn('#define COFFEE_TRANSPORT_REVISION "coffee-uart-native-v5"',
                      native)
        self.assertEqual(runtime["transport_revision"], TRANSPORT_REVISION)

    def test_startup_prime_admission_and_retry_wakeup_use_the_native_owner(self):
        uart = read_native_source((CORE_DIR / "coffee_uart.c"))
        enqueue_start = uart.index("static mp_obj_t coffee_uart_enqueue_command(")
        enqueue_end = uart.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
            "coffee_uart_enqueue_command_obj", enqueue_start)
        enqueue = uart[enqueue_start:enqueue_end]
        self.assertIn(
            "startup_prime_active = COFFEE_CONTROL_CORE.startup_prime.active",
            enqueue)
        self.assertIn(
            "coffee_uart_startup_prime_generated_command_allowed(direction)",
            enqueue)
        self.assertIn("!control_claim_pending_now", enqueue)
        data_plane = read_native_source("data_plane.cpp")
        task_start = data_plane.index("void pump_strength_task(void *) {")
        task_end = data_plane.index("\nvoid telemetry_task(void *context)", task_start)
        task = data_plane[task_start:task_end]
        mode_claim = task.index("coffee_uart_startup_prime_claim(")
        mode_apply = task.index("pump_strength_apply_interface_request(")
        self.assertLess(mode_claim, mode_apply,
            "the preemptible control-owner claim must precede transport migration")
        io_start = data_plane.index("struct PumpDimmerIo {")
        io_end = data_plane.index("\n};", io_start)
        pump_io = data_plane[io_start:io_end]
        self.assertIn("coffee_uart_startup_prime_current(", pump_io)
        self.assertIn("interface_switch_committed()", pump_io)
        self.assertIn("mode_switch_was_sent()", pump_io)
        self.assertIn("const bool gate_ready = pump_strength_startup_gate_ready();",
                      task)
        startup_gate_index = task.index(
            "const bool gate_ready = pump_strength_startup_gate_ready();")
        startup_claim_index = task.index("coffee_uart_startup_prime_claim(",
                                          startup_gate_index)
        self.assertLess(task.index("if (!gate_ready)"),
                        startup_claim_index)
        self.assertIn(
            "coffee_pump_strength_startup_retry_wait_required(\n"
            "                        startup_retry_at_us, startup_now_us)", task)
        self.assertIn("pump_strength_deadline_wait_ticks(startup_retry_at_us)",
                      task)
        self.assertIn("set_ack_uncertain = s_pump_strength.set_ack_uncertain != 0;",
                      task)
        retry_wait = task.index(
            "if (set_ack_uncertain && recovery_pending && retry_wait_us != 0)")
        self.assertLess(retry_wait,
                        task.index("coffee_pump_strength_apply_target(transport)"))
        self.assertIn("coffee_pump_strength_retry_wait_remaining_us(", task)
        self.assertIn("pump_strength_deadline_wait_ticks(\n"
                      "                set_ack_retry.next_retry_at_us)", task)
        retry_wait_block = task[retry_wait:task.index("\n        (void)target", retry_wait)]
        self.assertIn("if (!has_target)", retry_wait_block)
        self.assertIn("pump_strength_wait_for_work(io, &pressure, retry_wait);",
                      retry_wait_block)
        self.assertIn("(void)ulTaskNotifyTake(pdTRUE, retry_wait);",
                      retry_wait_block)
        transaction_source = (CORE_DIR / "pump_strength_transaction.hpp").read_text(
            encoding="utf-8")
        apply_start = transaction_source.index(
            "coffee_pump_strength_apply_target(Transport &transport)")
        apply_end = transaction_source.index("/* One bounded, read-only calibration",
                                            apply_start)
        apply_target = transaction_source[apply_start:apply_end]
        self.assertLess(apply_target.index("transport.wait_command_gap()"),
                        apply_target.index("transport.latest_target(&target_percent)"))
        normal_failure_tail = task[task.index(
            "pump_strength_failure(transaction_error);"):]
        self.assertIn("coffee_pump_strength_retry_failed(&set_ack_retry, now_us());",
                      normal_failure_tail)
        self.assertNotIn("ulTaskNotifyTake(pdTRUE, portMAX_DELAY)",
                         normal_failure_tail)
        self.assertIn("const bool startup_still_safe = startup_transport.startup_current();",
                      task)
        self.assertIn("startup_result == COFFEE_PUMP_TRANSACTION_APPLIED &&\n"
                      "                    !startup_still_safe", task)
        self.assertIn("effective_startup_result == COFFEE_PUMP_TRANSACTION_APPLIED",
                      task)
        self.assertIn(
            "char last_startup_attempt_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES] = {};",
            task)
        error_copy = task.index("coffee_text_copy(last_startup_attempt_error")
        attempt_cleanup = task.index(
            "startup_transport.set_level(0)", error_copy)
        self.assertLess(error_copy, attempt_cleanup)
        retry_start = task.index("if (startup_retry_at_us > startup_now_us)")
        retry_end = task.index("uint32_t prime_generation", retry_start)
        self.assertIn("last_startup_attempt_error", task[retry_start:retry_end])
        self.assertGreaterEqual(
            task.count(r"last_startup_attempt_error[0] = '\0';"), 2)
        self.assertNotIn("pump_strength_startup_invalidate(transaction_error)",
                         task)

        gate_start = data_plane.index("bool pump_strength_startup_gate_ready() {")
        gate_end = data_plane.index("\nvoid pump_strength_startup_publish(",
                                    gate_start)
        startup_gate = data_plane[gate_start:gate_end]
        self.assertIn("s_pump_strength.idle_request_valid", startup_gate)
        self.assertIn("s_pump_strength.idle_apply_pending", startup_gate)
        self.assertIn("idle_control_active, active_override, reset_pending",
                      startup_gate)

        override_start = data_plane.index(
            "extern \"C\" bool coffee_data_plane_pump_strength_override(")
        override_end = data_plane.index(
            "\nextern \"C\" bool coffee_data_plane_pump_strength_reset(",
            override_start)
        idle_override = data_plane[override_start:override_end]
        self.assertIn("accepted = !s_pump_auto_stop_handoff.pending &&\n"
                      "        coffee_pump_strength_override(", idle_override)
        self.assertIn("idle_target_started = accepted &&", idle_override)
        self.assertIn("if (idle_target_started) coffee_uart_startup_prime_cancel();",
                      idle_override)

        normal_transport_start = data_plane.index("struct PumpDimmerTransport {")
        startup_transport_start = data_plane.index(
            "struct PumpDimmerStartupTransport {", normal_transport_start)
        normal_transport = data_plane[normal_transport_start:startup_transport_start]
        self.assertIn("bool latest_target(uint8_t *percent)",
                      normal_transport)
        self.assertIn("pump_strength_record_set_ack(percent)",
                      normal_transport)
        self.assertNotIn("pump_dimmer_read_level(io", normal_transport)
        self.assertNotIn("pump_dimmer_read_frequency(io", normal_transport)
        self.assertNotIn("coffee_pump_link_uart_readback_unknown(link);",
                         normal_transport)
        state_source = (CORE_DIR / "pump_strength_state.hpp").read_text(
            encoding="utf-8")
        target_snapshot_start = state_source.index(
            "static inline bool coffee_pump_strength_target_snapshot(")
        target_snapshot_end = state_source.index(
            "\nstatic inline void coffee_pump_strength_failure(",
            target_snapshot_start)
        target_snapshot = state_source[target_snapshot_start:target_snapshot_end]
        self.assertIn("state->acknowledged_percent == state->desired_percent",
                      target_snapshot)
        self.assertIn("state->set_ack_uncertain && !state->recovery_pending",
                      target_snapshot)
        self.assertIn("!state->idle_apply_pending", target_snapshot)
        data_plane_status = read_native_source("data_plane.cpp")
        self.assertIn(
            "destination->recovery_pending = source.recovery_pending;",
            data_plane_status)
        override_start = data_plane.index(
            "extern \"C\" bool coffee_data_plane_pump_strength_override(")
        override_end = data_plane.index(
            "\nextern \"C\" bool coffee_data_plane_pump_strength_reset(",
            override_start)
        idle_override = data_plane[override_start:override_end]
        self.assertIn("idle_apply_pending", idle_override)
        self.assertIn("coffee_uart_startup_prime_cancel()", idle_override)

        reset_start = data_plane.index(
            "extern \"C\" bool coffee_data_plane_pump_strength_reset(")
        reset_end = data_plane.index(
            "\nextern \"C\" bool coffee_data_plane_pump_flow_configure(",
            reset_start)
        reset = data_plane[reset_start:reset_end]
        self.assertIn("idle_apply_pending", reset)
        self.assertIn("if (notify_worker) pump_strength_notify_worker();", reset)
        self.assertIn("coffee_uart_startup_prime_cancel()", reset)

    def test_pump_interface_native_api_queues_only_current_idle_requests(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        data_plane = read_native_source("data_plane.cpp")
        start = data_plane.index(
            'extern "C" bool coffee_data_plane_pump_interface_select(')
        end = data_plane.index(
            '\nextern "C" void coffee_data_plane_pump_strength_startup_notify(',
            start)
        production_api = data_plane[start:end]
        clear_start = data_plane.index(
            "void pump_link_clear_stale_readback(")
        clear_end = data_plane.index(
            "\nvoid pump_interface_load_selection(", clear_start)
        production_clear = data_plane[clear_start:clear_end]
        witness = r'''
#include "data_plane.h"
#include "coffee_text.h"
#include "brew_observations.hpp"
#include <cassert>
#include <climits>
#include <cstdint>
#include "pump_strength_state.hpp"
#include "pump_strength_transport.hpp"

coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
struct { uint8_t pending; } s_pump_auto_stop_handoff = {};
static void *s_pump_strength_task = reinterpret_cast<void *>(1);
static int s_lock = 0;
static int worker_notifications = 0;
static coffee_pump_strength_state_t s_pump_strength = {};
static coffee_pump_link_status_t s_pump_link_status = {};

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
void pump_strength_notify_worker() { ++worker_notifications; }

'''
        main = r'''
int main() {
    coffee_pump_strength_init(&s_pump_strength);
    coffee_pump_strength_worker_available(&s_pump_strength, true, nullptr);
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_IDLE;
    s_pump_link_status.interface_mode = COFFEE_PUMP_INTERFACE_UART;
    s_pump_link_status.interface_connected = 1;
    s_pump_link_status.dimmer_level_valid = 1;
    s_pump_link_status.dimmer_status_valid = 1;
    s_pump_link_status.dimmer_version_valid = 1;
    s_pump_link_status.i2c_version_transfer_result_valid = 1;
    s_pump_link_status.i2c_version_transfer_result = 0x107;
    s_pump_link_status.i2c_address_probe_result_valid = 1;
    s_pump_link_status.i2c_address_probe_result = 0x105;
    const uint32_t idle_generation = s_pump_strength.idle_generation;

    assert(coffee_data_plane_pump_interface_select(
        COFFEE_PUMP_INTERFACE_I2C, idle_generation));
    assert(worker_notifications == 1);
    assert(s_pump_strength.interface_request_pending &&
           s_pump_strength.interface_request_mode == COFFEE_PUMP_INTERFACE_I2C &&
           s_pump_link_status.interface_transition_pending);
    assert(s_pump_link_status.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
           s_pump_link_status.interface_connected &&
           !s_pump_link_status.dimmer_level_valid &&
           !s_pump_link_status.dimmer_status_valid &&
           !s_pump_link_status.dimmer_version_valid);
    assert(!s_pump_link_status.i2c_version_transfer_result_valid &&
           s_pump_link_status.i2c_version_transfer_result == 0 &&
           !s_pump_link_status.i2c_address_probe_result_valid &&
           s_pump_link_status.i2c_address_probe_result == 0);
    assert(!coffee_data_plane_pump_interface_select(
        COFFEE_PUMP_INTERFACE_UART, idle_generation));
    assert(worker_notifications == 1);

    uint8_t mode = 0;
    assert(coffee_pump_strength_interface_take(&s_pump_strength, &mode) == 1 &&
           mode == COFFEE_PUMP_INTERFACE_I2C);
    coffee_pump_strength_interface_finish(&s_pump_strength);
    s_pump_link_status.interface_transition_pending = 0;

    s_pump_strength.shot_active = 1;
    s_status.shot_live.phase = 1;
    assert(!coffee_data_plane_pump_interface_select(
        COFFEE_PUMP_INTERFACE_I2C, idle_generation));
    s_pump_strength.shot_active = 0;
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_IDLE;
    assert(!coffee_data_plane_pump_interface_select(
        COFFEE_PUMP_INTERFACE_I2C, idle_generation + 1U));
    s_pump_auto_stop_handoff.pending = 1;
    assert(!coffee_data_plane_pump_interface_select(
        COFFEE_PUMP_INTERFACE_I2C, idle_generation));
    s_pump_auto_stop_handoff.pending = 0;
    s_pump_strength_task = nullptr;
    assert(!coffee_data_plane_pump_interface_select(
        COFFEE_PUMP_INTERFACE_I2C, idle_generation));
    assert(worker_notifications == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-interface-api-") as directory:
            witness_path = Path(directory) / "pump_interface_api.cpp"
            binary = Path(directory) / "pump_interface_api"
            witness_path.write_text(witness + production_clear +
                                    production_api + main,
                                    encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(witness_path), "-o", str(binary),
            ], text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_pump_dimmer_i2c_methods_return_raw_idf_results_on_owned_handles(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        data_plane = read_native_source("data_plane.cpp")
        methods_start = data_plane.index(
            "    int32_t i2c_read_register_result(")
        methods_end = data_plane.index(
            "\n    bool i2c_write_register(", methods_start)
        production_methods = data_plane[methods_start:methods_end]
        witness = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include "pump_strength_transport.hpp"

using std::size_t;
using esp_err_t = int32_t;
struct FakeI2cBus {};
struct FakeI2cDevice {};
using i2c_master_bus_handle_t = FakeI2cBus *;
using i2c_master_dev_handle_t = FakeI2cDevice *;
static FakeI2cBus expected_bus;
static FakeI2cDevice expected_device;
static constexpr esp_err_t ESP_OK = 0;
static constexpr esp_err_t ESP_ERR_INVALID_ARG = 0x102;
static constexpr esp_err_t ESP_ERR_INVALID_STATE = 0x103;
static uint64_t fake_now = 123;
static esp_err_t transfer_result = 0x107;
static esp_err_t address_probe_result = 0x105;
static unsigned transfer_calls = 0;
static unsigned address_probe_calls = 0;

uint64_t now_us() { return fake_now; }
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device,
    const uint8_t *write_buffer, size_t write_size, uint8_t *read_buffer,
    size_t read_size, int timeout_ms) {
    assert(device == &expected_device && write_size == 1 && read_size == 1);
    assert(write_buffer[0] == 0x03 && timeout_ms == 200);
    ++transfer_calls;
    if (transfer_result == ESP_OK) *read_buffer = 1;
    return transfer_result;
}
esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address,
                           int timeout_ms) {
    assert(bus == &expected_bus && address == 0x50 && timeout_ms == 200);
    ++address_probe_calls;
    return address_probe_result;
}

struct PumpDimmerIo {
    bool i2c_ready = false;
    i2c_master_bus_handle_t i2c_bus = nullptr;
    i2c_master_dev_handle_t i2c_device = nullptr;
    coffee_pump_link_status_t *link = nullptr;
    uint64_t last_command_tx_us = 0;
'''
        witness += production_methods
        witness += r'''
};

int main() {
    PumpDimmerIo io;
    io.i2c_ready = true;
    io.i2c_bus = &expected_bus;
    io.i2c_device = &expected_device;
    uint8_t version = 0;
    assert(io.i2c_read_register_result(0x03, &version) == 0x107);
    assert(transfer_calls == 1 && io.last_command_tx_us == fake_now);
    assert(io.i2c_probe_address_result(0x50) == 0x105);
    assert(address_probe_calls == 1 && io.last_command_tx_us == fake_now);
    transfer_result = ESP_OK;
    assert(io.i2c_read_register(0x03, &version));
    assert(version == 1 && transfer_calls == 3);
    io.i2c_ready = false;
    assert(io.i2c_read_register_result(0x03, &version) ==
           ESP_ERR_INVALID_STATE);
    assert(io.i2c_probe_address_result(0x50) == ESP_ERR_INVALID_STATE);
    assert(transfer_calls == 3 && address_probe_calls == 1);
    assert(io.i2c_read_register_result(0x03, nullptr) == ESP_ERR_INVALID_ARG);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-idf-results-") as directory:
            witness_path = Path(directory) / "pump_idf_results.cpp"
            binary = Path(directory) / "pump_idf_results"
            witness_path.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(witness_path), "-o", str(binary),
            ], text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_i2c_status_dummy_read_keeps_raw_bytes_and_zero_gate_strict(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        data_plane = read_native_source("data_plane.cpp")
        methods_start = data_plane.index(
            "    int32_t i2c_read_register_result(")
        methods_end = data_plane.index(
            "\n    bool read_level(", methods_start)
        production_methods = data_plane[methods_start:methods_end]
        witness = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "pump_strength_transport.hpp"

using std::size_t;
using esp_err_t = int32_t;
struct FakeI2cBus {};
struct FakeI2cDevice {};
using i2c_master_bus_handle_t = FakeI2cBus *;
using i2c_master_dev_handle_t = FakeI2cDevice *;
static FakeI2cBus expected_bus;
static FakeI2cDevice expected_device;
static constexpr esp_err_t ESP_OK = 0;
static constexpr esp_err_t ESP_ERR_INVALID_ARG = 0x102;
static constexpr esp_err_t ESP_ERR_INVALID_STATE = 0x103;
static constexpr esp_err_t ESP_ERR_TIMEOUT = 0x107;
static constexpr int kPressureI2cResponseTimeoutMs = 10;
static uint64_t fake_now = 123;
static uint8_t discarded_bytes[256] = {};
static uint8_t authoritative_bytes[256] = {};
static esp_err_t discarded_results[256] = {};
static esp_err_t authoritative_results[256] = {};
static unsigned read_count[256] = {};
static unsigned write_count = 0;
static uint8_t written_register = 0;
static uint8_t written_value = 0;

uint64_t now_us() { return fake_now; }
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device,
    const uint8_t *write_buffer, size_t write_size, uint8_t *read_buffer,
    size_t read_size, int timeout_ms) {
    assert(device == &expected_device && write_size == 1 && read_size == 1);
    assert(timeout_ms == 200);
    const uint8_t reg = write_buffer[0];
    const bool discarded = (++read_count[reg] & 1U) != 0;
    const esp_err_t result = discarded ? discarded_results[reg] :
                                         authoritative_results[reg];
    if (result == ESP_OK)
        *read_buffer = discarded ? discarded_bytes[reg] :
                                   authoritative_bytes[reg];
    return result;
}
esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address,
                           int timeout_ms) {
    assert(bus == &expected_bus && address == 0x50 && timeout_ms == 200);
    return ESP_OK;
}
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device,
    const uint8_t *write_buffer, size_t write_size, int timeout_ms) {
    assert(device == &expected_device && write_size == 2 && timeout_ms == 200);
    ++write_count;
    written_register = write_buffer[0];
    written_value = write_buffer[1];
    if (written_register == COFFEE_PUMP_I2C_REGISTER_LEVEL)
        authoritative_bytes[COFFEE_PUMP_I2C_REGISTER_LEVEL] = written_value;
    return ESP_OK;
}
esp_err_t i2c_master_receive(i2c_master_dev_handle_t device,
    uint8_t *read_buffer, size_t read_size, int timeout_ms) {
    assert(device == nullptr && read_buffer != nullptr && read_size == 3 &&
           timeout_ms == kPressureI2cResponseTimeoutMs);
    return ESP_OK;
}

struct PumpDimmerIo {
    bool i2c_ready = true;
    i2c_master_bus_handle_t i2c_bus = &expected_bus;
    i2c_master_dev_handle_t i2c_device = &expected_device;
    i2c_master_dev_handle_t pressure_device = nullptr;
    coffee_pump_link_status_t *link = nullptr;
    bool mode_switch_attempt_active = false;
    bool mode_switch_command_sent = false;
    uint64_t last_command_tx_us = 0;
    bool interface_switch_committed() { return true; }
'''
        witness += production_methods
        witness += r'''
};

static void reset_reads() {
    memset(read_count, 0, sizeof(read_count));
}

int main() {
    PumpDimmerIo io;
    coffee_pump_link_status_t link = {};
    link.interface_mode = COFFEE_PUMP_INTERFACE_I2C;
    link.interface_connected = 1;
    link.dimmer_version_valid = 1;
    link.dimmer_version = COFFEE_PUMP_I2C_VERSION;
    io.link = &link;

    discarded_bytes[COFFEE_PUMP_I2C_REGISTER_STATUS] = 0xfc;
    authoritative_bytes[COFFEE_PUMP_I2C_REGISTER_STATUS] = 0;
    discarded_bytes[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0xfe;
    authoritative_bytes[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    discarded_bytes[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 0xff;
    authoritative_bytes[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 0;
    assert(coffee_pump_link_i2c_write_level(io, &link, 0));
    assert(write_count == 1 &&
           written_register == COFFEE_PUMP_I2C_REGISTER_LEVEL &&
           written_value == 0);
    assert(read_count[COFFEE_PUMP_I2C_REGISTER_STATUS] == 2 &&
           link.dimmer_status_valid && link.dimmer_status == 0 &&
           link.i2c_status_discarded_valid &&
           link.i2c_status_discarded == 0xfc &&
           link.i2c_status_authoritative_valid &&
           link.i2c_status_authoritative == 0 &&
           !link.i2c_status_rejected_valid);
    reset_reads();
    authoritative_bytes[COFFEE_PUMP_I2C_REGISTER_STATUS] = 0x80;
    assert(!coffee_pump_link_i2c_write_level(io, &link, 0));
    assert(!link.dimmer_status_valid &&
           link.i2c_status_authoritative_valid &&
           link.i2c_status_authoritative == 0x80 &&
           link.i2c_status_rejected_valid && link.i2c_status_rejected == 0x80);

    reset_reads();
    authoritative_bytes[COFFEE_PUMP_I2C_REGISTER_STATUS] = 0;
    assert(coffee_pump_link_i2c_write_level(io, &link, 0));
    assert(link.dimmer_status_valid && link.dimmer_status == 0 &&
           link.i2c_status_rejected_valid && link.i2c_status_rejected == 0x80);

    reset_reads();
    discarded_results[COFFEE_PUMP_I2C_REGISTER_STATUS] = ESP_ERR_TIMEOUT;
    assert(!coffee_pump_link_i2c_write_level(io, &link, 0));
    assert(read_count[COFFEE_PUMP_I2C_REGISTER_STATUS] == 1 &&
           !link.dimmer_status_valid &&
           !link.i2c_status_discarded_valid &&
           !link.i2c_status_authoritative_valid &&
           link.i2c_status_rejected_valid && link.i2c_status_rejected == 0x80 &&
           std::strcmp(link.interface_error, "i2c_status_no_ack") == 0);

    discarded_results[COFFEE_PUMP_I2C_REGISTER_STATUS] = ESP_OK;
    authoritative_results[COFFEE_PUMP_I2C_REGISTER_STATUS] = ESP_ERR_TIMEOUT;
    reset_reads();
    assert(!coffee_pump_link_i2c_write_level(io, &link, 0));
    assert(read_count[COFFEE_PUMP_I2C_REGISTER_STATUS] == 2 &&
           link.i2c_status_discarded_valid &&
           !link.i2c_status_authoritative_valid &&
           !link.dimmer_status_valid &&
           link.i2c_status_rejected_valid && link.i2c_status_rejected == 0x80);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-i2c-status-read-") as directory:
            witness_path = Path(directory) / "pump_i2c_status_read.cpp"
            binary = Path(directory) / "pump_i2c_status_read"
            witness_path.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(witness_path), "-o", str(binary),
            ], text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_i2c_version_failure_retains_raw_results_and_probes_address_once(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        witness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include "pump_strength_transport.hpp"

struct Adapter {
    bool begin_ok = true;
    int32_t version_result = 0;
    int32_t probe_result = 0;
    uint8_t version_value = COFFEE_PUMP_I2C_VERSION;
    unsigned version_reads = 0;
    unsigned address_probes = 0;

    bool begin_i2c() { return begin_ok; }
    int32_t i2c_read_register_result(uint8_t reg, uint8_t *value) {
        assert(reg == COFFEE_PUMP_I2C_REGISTER_VERSION);
        ++version_reads;
        if (version_result == 0) *value = version_value;
        return version_result;
    }
    bool i2c_read_register(uint8_t reg, uint8_t *value) {
        switch (reg) {
            case COFFEE_PUMP_I2C_REGISTER_STATUS: *value = 1; return true;
            case COFFEE_PUMP_I2C_REGISTER_ERROR: *value = 0; return true;
            case COFFEE_PUMP_I2C_REGISTER_CALIBRATION: *value = 1; return true;
            case COFFEE_PUMP_I2C_REGISTER_LEVEL: *value = 0; return true;
            default: return false;
        }
    }
    int32_t i2c_probe_address_result(uint16_t address) {
        assert(address == COFFEE_PUMP_I2C_ADDRESS);
        ++address_probes;
        return probe_result;
    }
};

int main() {
    coffee_pump_link_status_t status = {};
    Adapter failed;
    failed.version_result = 0x107;  // ESP_ERR_TIMEOUT
    failed.probe_result = 0x105;    // ESP_ERR_NOT_FOUND
    assert(!coffee_pump_link_i2c_probe(failed, &status));
    assert(failed.version_reads == 1 && failed.address_probes == 1);
    assert(status.i2c_version_transfer_result_valid &&
           status.i2c_version_transfer_result == 0x107);
    assert(status.i2c_address_probe_result_valid &&
           status.i2c_address_probe_result == 0x105);
    assert(status.interface_error[0] != '\0' &&
           std::strcmp(status.interface_error, "i2c_version_no_ack") == 0);
    assert(!status.interface_connected && !status.dimmer_version_valid);

    status.i2c_version_transfer_result_valid = 1;
    status.i2c_version_transfer_result = 0x107;
    status.i2c_address_probe_result_valid = 1;
    status.i2c_address_probe_result = 0x105;
    Adapter not_initialized;
    not_initialized.begin_ok = false;
    assert(!coffee_pump_link_i2c_probe(not_initialized, &status));
    assert(!status.i2c_version_transfer_result_valid &&
           status.i2c_version_transfer_result == 0);
    assert(!status.i2c_address_probe_result_valid &&
           status.i2c_address_probe_result == 0);
    assert(not_initialized.version_reads == 0 &&
           not_initialized.address_probes == 0);

    Adapter successful;
    assert(coffee_pump_link_i2c_probe(successful, &status));
    assert(successful.version_reads == 1 && successful.address_probes == 0);
    assert(status.i2c_version_transfer_result_valid &&
           status.i2c_version_transfer_result == 0);
    assert(!status.i2c_address_probe_result_valid);
    coffee_pump_link_uart_connected(&status);
    assert(!status.i2c_version_transfer_result_valid &&
           !status.i2c_address_probe_result_valid);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-i2c-results-") as directory:
            witness_path = Path(directory) / "pump_i2c_results.cpp"
            binary = Path(directory) / "pump_i2c_results"
            witness_path.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(witness_path), "-o", str(binary),
            ], text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_i2c_raw_result_projection_is_nullable_and_preserves_codes(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        uart_source = read_native_source((CORE_DIR / "coffee_uart.c"))
        projection_start = uart_source.index(
            "    dict_store(result, MP_QSTR_i2c_version_transfer_result_valid,")
        projection_end = uart_source.index(
            "    dict_store(result, MP_QSTR_dimmer_status_valid,",
            projection_start)
        projection = uart_source[projection_start:projection_end]
        witness = r'''
#include <cassert>
#include <cstdint>
#include <map>
#include "pump_strength_status.h"

using mp_obj_t = int64_t;
static constexpr mp_obj_t mp_const_none = -999999;
static constexpr int MP_QSTR_i2c_version_transfer_result_valid = 1;
static constexpr int MP_QSTR_i2c_version_transfer_result = 2;
static constexpr int MP_QSTR_i2c_address_probe_result_valid = 3;
static constexpr int MP_QSTR_i2c_address_probe_result = 4;
static constexpr int MP_QSTR_i2c_status_discarded_valid = 5;
static constexpr int MP_QSTR_i2c_status_discarded = 6;
static constexpr int MP_QSTR_i2c_status_authoritative_valid = 7;
static constexpr int MP_QSTR_i2c_status_authoritative = 8;
static constexpr int MP_QSTR_i2c_status_rejected_valid = 9;
static constexpr int MP_QSTR_i2c_status_rejected = 10;
static std::map<int, mp_obj_t> projected;
static void dict_store(mp_obj_t, int key, mp_obj_t value) {
    projected[key] = value;
}
static mp_obj_t mp_obj_new_bool(bool value) { return value ? 1 : 0; }
static mp_obj_t mp_obj_new_int(int32_t value) { return value; }
static mp_obj_t mp_obj_new_int_from_uint(uint32_t value) { return value; }

int main() {
    coffee_pump_link_status_t link_status = {};
    coffee_pump_link_status_t *link = &link_status;
    mp_obj_t result = 0;
'''
        witness += projection
        witness += r'''
    assert(projected[MP_QSTR_i2c_version_transfer_result_valid] == 0);
    assert(projected[MP_QSTR_i2c_version_transfer_result] == mp_const_none);
    assert(projected[MP_QSTR_i2c_address_probe_result_valid] == 0);
    assert(projected[MP_QSTR_i2c_address_probe_result] == mp_const_none);
    assert(projected[MP_QSTR_i2c_status_discarded_valid] == 0);
    assert(projected[MP_QSTR_i2c_status_discarded] == mp_const_none);
    assert(projected[MP_QSTR_i2c_status_authoritative_valid] == 0);
    assert(projected[MP_QSTR_i2c_status_authoritative] == mp_const_none);
    assert(projected[MP_QSTR_i2c_status_rejected_valid] == 0);
    assert(projected[MP_QSTR_i2c_status_rejected] == mp_const_none);

    projected.clear();
    link->i2c_version_transfer_result_valid = 1;
    link->i2c_version_transfer_result = 0x107;
    link->i2c_address_probe_result_valid = 1;
    link->i2c_address_probe_result = 0x105;
    link->i2c_status_discarded_valid = 1;
    link->i2c_status_discarded = 0xfc;
    link->i2c_status_authoritative_valid = 1;
    link->i2c_status_authoritative = 0x80;
    link->i2c_status_rejected_valid = 1;
    link->i2c_status_rejected = 0x80;
'''
        witness += projection
        witness += r'''
    assert(projected[MP_QSTR_i2c_version_transfer_result_valid] == 1);
    assert(projected[MP_QSTR_i2c_version_transfer_result] == 0x107);
    assert(projected[MP_QSTR_i2c_address_probe_result_valid] == 1);
    assert(projected[MP_QSTR_i2c_address_probe_result] == 0x105);
    assert(projected[MP_QSTR_i2c_status_discarded_valid] == 1);
    assert(projected[MP_QSTR_i2c_status_discarded] == 0xfc);
    assert(projected[MP_QSTR_i2c_status_authoritative_valid] == 1);
    assert(projected[MP_QSTR_i2c_status_authoritative] == 0x80);
    assert(projected[MP_QSTR_i2c_status_rejected_valid] == 1);
    assert(projected[MP_QSTR_i2c_status_rejected] == 0x80);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-i2c-projection-") as directory:
            witness_path = Path(directory) / "pump_i2c_projection.cpp"
            binary = Path(directory) / "pump_i2c_projection"
            witness_path.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(witness_path), "-o", str(binary),
            ], text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_pump_worker_prioritizes_recovery_then_samples_pressure_during_shot(self):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        self.assertIsNotNone(compiler)
        data_source = read_native_source("data_plane.cpp")
        deadline_start = data_source.index(
            "TickType_t pump_strength_deadline_wait_ticks(uint64_t deadline_us) {")
        task_start = data_source.index("void pump_strength_task(void *) {")
        deadline_wait = data_source[deadline_start:task_start]
        task_end = data_source.index("\nvoid telemetry_task(void *context)", task_start)
        worker = data_source[task_start:task_end]
        transport_start = data_source.index("bool pump_strength_record_set_ack(")
        transport_end = data_source.index(
            "\nconstexpr uint32_t kPumpStartupPrimeSetupUs", transport_start)
        production_transport = data_source[transport_start:transport_end]

        witness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "pump_strength_state.hpp"
#include "pump_strength_protocol.h"
#include "pump_strength_transaction.hpp"
#include "pump_strength_interface.hpp"
#include "pump_strength_transport.hpp"
#include "pump_flow_debug.h"
#include "pressure_sensor.h"

extern "C" {
#include "pressure_sensor.c"
}

using TickType_t = uint32_t;
static constexpr TickType_t portMAX_DELAY = UINT32_MAX;
static constexpr int pdTRUE = 1;
static constexpr uint32_t kPumpStartupPrimeSetupUs = 1000000U;
static constexpr uint32_t kPumpStartupPrimeRetryUs = 10000000U;
static uint64_t fake_now_us = 1000000U;
static uint64_t first_retry_deadline_us = 1210000U;
static unsigned early_notification_count = 0;
static bool idle_wait_seen = false;
static int s_lock = 0;
static coffee_pump_strength_state_t s_pump_strength = {};
static coffee_pressure_status_t s_pressure_status = {};
static std::vector<uint32_t> sent_targets;
static std::vector<uint64_t> sent_at_us;
static std::vector<TickType_t> retry_wait_ticks;
static unsigned pressure_start_count = 0;
static unsigned pressure_read_count = 0;
static std::vector<coffee_pressure_event_t> pressure_events;
static std::vector<bool> pressure_event_during_shot;
static void flow_debug_capture_command(
    const coffee_pump_flow_debug_command_t *, const char *) {}
static bool flow_debug_capture_command_reserve(const char *) { return false; }
static void flow_debug_capture_command_cancel(const char *) {}

#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define pdMS_TO_TICKS(ms) static_cast<TickType_t>(ms)

uint64_t now_us() { return fake_now_us; }

struct PumpDimmerIo {
    bool uart_installed = false;
    bool uart_ready = false;
    bool uart_protocol_error = false;
    bool i2c_ready = false;
    void *i2c_bus = nullptr;
    uint8_t configured_mode = COFFEE_PUMP_INTERFACE_I2C;
    uint32_t mode_transition_prime_generation = 0;
    coffee_pump_link_status_t *link = nullptr;
    uint64_t last_command_tx_us = 0;

    bool wait_command_gap() {
        if (last_command_tx_us == 0) return true;
        return fake_now_us >= last_command_tx_us + 100000U;
    }
    bool pressure_start_conversion() {
        ++pressure_start_count;
        assert(sent_targets.size() == 2U &&
               sent_targets.back() == 61U);
        return true;
    }
    coffee_pressure_io_result_t pressure_read_conversion(uint8_t output[3]) {
        if (output == nullptr) return COFFEE_PRESSURE_IO_ERROR;
        output[0] = 0x17;
        output[1] = 0x70;
        output[2] = 0;
        ++pressure_read_count;
        return COFFEE_PRESSURE_IO_OK;
    }
    bool transport_ready() const { return uart_ready || i2c_ready; }
};

bool coffee_data_plane_pressure_event(const coffee_pressure_event_t *event) {
    if (event != nullptr) {
        pressure_events.push_back(*event);
        pressure_event_during_shot.push_back(s_pump_strength.shot_active != 0);
    }
    return true;
}

void pump_interface_load_selection(coffee_pump_link_status_t *link) {
    link->selected_interface_mode = COFFEE_PUMP_INTERFACE_I2C;
}

bool pump_strength_boot_probe(PumpDimmerIo &io,
                              coffee_pump_link_status_t *link) {
    io.i2c_ready = true;
    io.i2c_bus = &io;
    io.configured_mode = COFFEE_PUMP_INTERFACE_I2C;
    link->interface_mode = COFFEE_PUMP_INTERFACE_I2C;
    link->interface_connected = 1;
    link->dimmer_version_valid = 1;
    link->dimmer_version = COFFEE_PUMP_I2C_VERSION;
    return true;
}

bool pump_strength_i2c_probe(PumpDimmerIo &,
                             coffee_pump_link_status_t *) { return false; }

bool pump_strength_apply_interface_request(PumpDimmerIo &,
    uint8_t, coffee_pump_link_status_t *) { return false; }

void pump_dimmer_connected(PumpDimmerIo &io,
                           coffee_pump_link_status_t *link) {
    if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C)
        coffee_pump_link_i2c_connected(link);
    else
        coffee_pump_link_uart_connected(link);
}

void pump_dimmer_failure(PumpDimmerIo &io,
                         coffee_pump_link_status_t *link,
                         const char *error) {
    if (io.configured_mode == COFFEE_PUMP_INTERFACE_I2C) {
        link->interface_connected = 0;
        coffee_pump_link_error(link, error);
    } else {
        coffee_pump_link_uart_failure(link, false, error);
    }
}

bool pump_dimmer_write_level(PumpDimmerIo &io, uint32_t percent) {
    sent_targets.push_back(percent);
    sent_at_us.push_back(fake_now_us);
    io.last_command_tx_us = fake_now_us;
    if (sent_targets.size() == 1U) {
        fake_now_us += 200000U;  // The SET response times out.
        return false;
    }
    return true;
}

void pump_power_diagnostics_sample(coffee_pump_link_status_t *) {}
void pump_link_publish(const coffee_pump_link_status_t &) {}
void pump_link_clear_stale_readback(coffee_pump_link_status_t *) {}
bool pump_strength_startup_gate_ready() { return false; }
bool pump_strength_interface_change_safe() { return true; }
void pump_strength_startup_publish(uint8_t, bool, uint8_t, bool, uint8_t,
                                   const char *) {}
bool coffee_uart_startup_prime_claim(uint32_t, uint32_t *) { return false; }
bool coffee_uart_startup_prime_release(uint32_t, bool) { return true; }

struct PumpDimmerStartupTransport {
    PumpDimmerIo &io;
    coffee_pump_link_status_t *link;
    uint32_t generation;
    bool prime_current() { return false; }
    bool startup_current() { return false; }
    bool wait_command_gap() { return false; }
    bool wait_owned_command_gap() { return false; }
    bool post_calibration_zero_set_required() const { return false; }
    uint64_t now_us() const { return fake_now_us; }
    void wait_us(uint32_t) {}
    bool set_level(uint32_t) { return false; }
    bool start_pump() { return false; }
    bool reset() { return false; }
    bool read_frequency(uint8_t *) { return false; }
    void invalid_frequency(uint8_t) {}
    bool read_level(uint8_t *) { return false; }
    const char *last_error() const { return "frequency_no_ack"; }
};

struct IdleWorkerWait {};

TickType_t ulTaskNotifyTake(int, TickType_t timeout) {
    if (timeout == portMAX_DELAY) {
        idle_wait_seen = true;
        throw IdleWorkerWait{};
    }
    if (pressure_start_count == 1U && pressure_events.empty()) {
        assert(timeout == 67U);
        fake_now_us += static_cast<uint64_t>(timeout) * 1000U;
        return 0;  // The first fresh ADC conversion becomes readable.
    }
    if (!pressure_events.empty()) {
        idle_wait_seen = true;
        throw IdleWorkerWait{};
    }
    retry_wait_ticks.push_back(timeout);
    const uint64_t remaining_us = first_retry_deadline_us - fake_now_us;
    const TickType_t expected_ticks = static_cast<TickType_t>(
        (remaining_us + 999U) / 1000U);
    assert(timeout == expected_ticks);
    assert(sent_targets.size() == 1U);
    if (fake_now_us < first_retry_deadline_us &&
        early_notification_count < 4U) {
        fake_now_us += 1000U;
        if (early_notification_count == 0U) {
            assert(coffee_pump_strength_begin_shot(&s_pump_strength,
                "old-shot", "espresso", 1, 73, 36.0f, 30.0f));
        } else if (early_notification_count == 1U) {
            assert(coffee_pump_strength_end_shot(&s_pump_strength,
                "old-shot"));
            assert(coffee_pump_strength_begin_shot(&s_pump_strength,
                "new-shot", "espresso", 1, 61, 36.0f, 30.0f));
        }
        ++early_notification_count;
        assert(s_pump_strength.set_ack_uncertain &&
               s_pump_strength.recovery_pending &&
               s_pump_strength.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
               strcmp(s_pump_strength.error, "set_no_ack") == 0);
        return 1;  // Notification woke the worker before its deadline.
    }
    fake_now_us = first_retry_deadline_us;
    return 0;  // The absolute retry deadline expired.
}

'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-worker-retry-") as directory:
            witness_path = Path(directory) / "pump_worker_retry.cpp"
            binary = Path(directory) / "pump_worker_retry"
            witness_path.write_text(witness + deadline_wait +
                production_transport + worker + r'''
int main() {
    coffee_pump_strength_init(&s_pump_strength);
    coffee_pump_strength_worker_available(&s_pump_strength, true, nullptr);
    assert(coffee_pump_strength_select_recipe(&s_pump_strength,
        "espresso", 1, 73));
    coffee_pump_strength_startup_calibration_update(&s_pump_strength,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    s_pump_strength.idle_apply_pending = 1;

    try {
        pump_strength_task(nullptr);
    } catch (const IdleWorkerWait &) {
    }

    assert(idle_wait_seen);
    assert(early_notification_count == 4U);
    assert(retry_wait_ticks.size() == 5U);
    assert(sent_targets.size() == 2U);
    assert(sent_targets[0] == 100U);
    assert(sent_targets[1] == 61U);
    assert(sent_at_us[0] == 1000000U);
    assert(sent_at_us[1] == first_retry_deadline_us);
    assert(s_pump_strength.shot_active &&
           std::strcmp(s_pump_strength.shot_id, "new-shot") == 0);
    assert(pressure_start_count == 1U && pressure_read_count == 1U);
    assert(pressure_events.size() == 1U &&
           pressure_event_during_shot.size() == 1U &&
           pressure_event_during_shot[0]);
    assert(pressure_events[0].kind == COFFEE_PRESSURE_EVENT_SAMPLE);
    assert(pressure_events[0].pressure_valid);
    assert(pressure_events[0].raw_pressure_millibar == 7865);
    assert(pressure_events[0].received_us >= first_retry_deadline_us);
    assert(s_pressure_status.sample_fresh &&
           s_pressure_status.filtered_pressure_millibar == 7865);
    assert(s_pump_strength.acknowledged_valid &&
           s_pump_strength.acknowledged_percent == 61U &&
           !s_pump_strength.set_ack_uncertain &&
           !s_pump_strength.recovery_pending &&
           s_pump_strength.readiness == COFFEE_PUMP_STRENGTH_READY &&
           s_pump_strength.error[0] == '\0');
    std::puts("pump_strength_task recovery and shot pressure witness passed");
    return 0;
}
''', encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(witness_path), "-o", str(binary),
            ], text=True, capture_output=True, check=False, timeout=120)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            self.assertIn("pump_strength_task recovery and shot pressure witness passed",
                          completed.stdout)

    def test_dimmer_timeout_latch_survives_flow_status_projection(self):
        state = (ROOT / "firmware/native_transport/pump_strength_state.hpp").read_text(
            encoding="utf-8")
        for name in ("coffee_pump_strength_begin_shot",
                     "coffee_pump_strength_end_shot",
                     "coffee_pump_strength_flow_observe"):
            start = state.index("static inline bool " + name + "(")
            next_function = state.find("\nstatic inline ", start + 1)
            body = state[start: next_function if next_function >= 0 else len(state)]
            self.assertIn("if (!state->set_ack_uncertain)", body)

        flow_start = state.index(
            "static inline bool coffee_pump_strength_flow_observe(")
        flow_end = state.index("\nstatic inline ", flow_start + 1)
        flow = state[flow_start:flow_end]
        error_guard = "if (!state->set_ack_uncertain)"
        self.assertIn(error_guard, flow)
        self.assertLess(flow.index(error_guard),
                        flow.index("state->readiness ="))
        self.assertLess(flow.index(error_guard),
                        flow.index("coffee_pump_strength_set_error(state, nullptr)"))

    def test_control_open_service_role_is_optional_and_explicit(self):
        uart = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = uart.index("static mp_obj_t coffee_uart_control_open(")
        end = uart.index("\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
                         "coffee_uart_control_open_obj", start)
        control_open = uart[start:end]
        self.assertIn("if (n_args < 4 || n_args > 5)", control_open)
        self.assertIn("if (!mp_obj_is_bool(args[4]))", control_open)
        self.assertIn(".service_session = service_session", control_open)
        self.assertIn("coffee_uart_control_open_native(&input, &opened)", control_open)
        registration = uart[end:end + 150]
        self.assertIn("coffee_uart_control_open_obj, 4, 5", registration)

    def test_typed_control_inject_owns_fingerprint_ledger_and_unknown_receipts(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        native = (CORE_DIR / "coffee_uart_control_native.inc.h").read_text(
            encoding="utf-8")

        def function_body(start_marker, end_marker):
            start = native.index(start_marker)
            end = native.index(end_marker, start)
            return native[start:end]

        enum_start = native.index("typedef enum {")
        enum_end = native.index("} coffee_uart_control_native_error_t;", enum_start)
        enum = native[enum_start:enum_end + len("} coffee_uart_control_native_error_t;")]
        session_match = function_body(
            "static bool control_session_matches_locked(",
            "static void control_encode_u32(")
        encode = function_body("static void control_encode_u32(",
                               "static bool control_request_fingerprint(")
        fingerprint = function_body(
            "static bool control_request_fingerprint(",
            "static coffee_control_request_result_t control_receipt_begin(")
        receipt_begin = function_body(
            "static coffee_control_request_result_t control_receipt_begin(",
            "static coffee_control_request_receipt_t *control_receipt_find(")
        receipt_find = function_body(
            "static coffee_control_request_receipt_t *control_receipt_find(",
            "static void control_sync_injection_receipt(")
        injection_receipt = function_body(
            "static void control_sync_injection_receipt(",
            "static coffee_uart_control_native_error_t coffee_uart_control_open_native(")
        inject = function_body(
            "static coffee_uart_control_native_error_t coffee_uart_control_inject_native(",
            "static coffee_uart_control_native_error_t coffee_uart_control_renew_native(")
        receipt = function_body(
            "static coffee_uart_control_native_error_t coffee_uart_control_receipt_native(",
            "static coffee_uart_control_native_error_t coffee_uart_control_poll_native(")

        witness = r'''
#include "control_core.h"
#include <cassert>
#include <cstdint>
#include <cstring>

typedef struct { uint32_t state[8]; } mbedtls_sha256_context;
static void mbedtls_sha256_init(mbedtls_sha256_context *ctx) {
    for (unsigned i=0; i<8; ++i) ctx->state[i]=2166136261U + i*16777619U;
}
static int mbedtls_sha256_starts(mbedtls_sha256_context *, int) { return 0; }
static int mbedtls_sha256_update(mbedtls_sha256_context *ctx,
                                 const unsigned char *data, size_t length) {
    for (size_t i=0; i<length; ++i) for (unsigned j=0; j<8; ++j) {
        ctx->state[j] = (ctx->state[j] ^ (uint32_t)(data[i] + j)) * 16777619U;
    }
    return 0;
}
static int mbedtls_sha256_finish(mbedtls_sha256_context *ctx,
                                 unsigned char output[32]) {
    std::memcpy(output, ctx->state, 32);
    return 0;
}
static void mbedtls_sha256_free(mbedtls_sha256_context *) {}

static bool identity_valid(const char *value, size_t capacity) {
    return value != nullptr && value[0] != '\0' && std::strlen(value) < capacity;
}
static bool identity_equal(const char *left, const char *right) {
    return left != nullptr && right != nullptr && std::strcmp(left, right) == 0;
}
#include "control_core_request_ledger.inc.h"

''' + enum + r'''
struct {
    void *control_lock;
    coffee_control_core_t *control_core;
    coffee_control_request_ledger_t control_ledger;
} coffee_uart;
#define COFFEE_CONTROL_CORE (*coffee_uart.control_core)
#define pdTRUE 1
#define portMAX_DELAY 0
static bool control_lock_held = false;
static unsigned injection_calls = 0;
static int xSemaphoreTake(void *lock, int timeout) {
    (void)timeout;
    assert(lock == coffee_uart.control_lock && !control_lock_held);
    control_lock_held = true;
    return pdTRUE;
}
static void xSemaphoreGive(void *lock) {
    assert(lock == coffee_uart.control_lock && control_lock_held);
    control_lock_held = false;
}
static int64_t esp_timer_get_time(void) { return 9000; }
coffee_control_result_t coffee_control_inject(
    coffee_control_core_t *, const char *, coffee_direction_t,
    const uint8_t *, size_t, uint32_t, uint64_t, uint32_t) {
    ++injection_calls;
    return COFFEE_CONTROL_OK;
}
uint32_t coffee_control_generation(const coffee_control_core_t *) { return 42; }

''' + session_match + encode + fingerprint + receipt_begin + receipt_find + injection_receipt + inject + receipt + r'''
int main() {
    coffee_control_core_t core = {};
    coffee_uart.control_lock = &core;
    coffee_uart.control_core = &core;
    std::strcpy(core.session.session_id, "native-session");
    assert(coffee_control_request_ledger_reset(&coffee_uart.control_ledger,
                                                "native-session"));
    const uint8_t frame[] = {0x10, 0x20, 0x30};
    coffee_control_request_receipt_t snapshot = {};

    assert(coffee_uart_control_inject_native("native-session",
        COFFEE_DIR_LCC_TO_GICAR, frame, sizeof(frame), 7, 250, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_OK);
    assert(snapshot.state == 3 && !snapshot.duplicate && snapshot.generation == 42);
    assert(injection_calls == 1 && !control_lock_held);

    assert(coffee_uart_control_inject_native("native-session",
        COFFEE_DIR_LCC_TO_GICAR, frame, sizeof(frame), 7, 250, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_OK);
    assert(snapshot.state == 3 && snapshot.duplicate && injection_calls == 1);

    const uint8_t changed[] = {0x10, 0x20, 0x31};
    assert(coffee_uart_control_inject_native("native-session",
        COFFEE_DIR_LCC_TO_GICAR, changed, sizeof(changed), 7, 250, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_REQUEST);
    assert(injection_calls == 1 && !control_lock_held);
    assert(coffee_uart_control_inject_native("native-session",
        COFFEE_DIR_LCC_TO_GICAR, frame, sizeof(frame), 6, 250, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_REQUEST);
    assert(injection_calls == 1 && !control_lock_held);

    assert(coffee_uart_control_receipt_native("native-session", 7, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_OK);
    assert(snapshot.state == 3 && !snapshot.duplicate);
    assert(coffee_uart_control_receipt_native("native-session", 6, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_OK);
    assert(snapshot.state == 0 && snapshot.error == 6 && snapshot.request_id == 6);
    assert(coffee_uart_control_receipt_native("native-session", 9, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_OK);
    assert(snapshot.state == 0 && snapshot.error == 0 && snapshot.request_id == 9);
    assert(coffee_uart_control_receipt_native("other-session", 9, &snapshot) ==
        COFFEE_UART_CONTROL_NATIVE_STALE_SESSION);
    assert(!control_lock_held);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-control-service-") as directory:
            root = Path(directory)
            caller = root / "control_service.cpp"
            binary = root / "control_service"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_generated_command_admission_caps_all_queues_and_rolls_back_send_failure(self):
        compiler = shutil.which("cc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        witness = r'''
#include "transport_core.h"
#include <assert.h>
#include <string.h>
int main(void) {
    coffee_generated_admission_t admission = {0};
    for (unsigned i = 0; i < 8; ++i) {
        assert(coffee_generated_admission_reserve(
            &admission, COFFEE_DIR_LCC_TO_GICAR, 8));
    }
    assert(admission.pending_total == 8);
    assert(admission.pending_by_direction[COFFEE_DIR_LCC_TO_GICAR] == 8);
    assert(admission.pending_by_direction[COFFEE_DIR_GICAR_TO_LCC] == 0);
    assert(admission.submitters[COFFEE_DIR_LCC_TO_GICAR] == 8);
    assert(!coffee_generated_admission_reserve(
        &admission, COFFEE_DIR_LCC_TO_GICAR, 8));
    assert(!coffee_generated_admission_reserve(
        &admission, COFFEE_DIR_GICAR_TO_LCC, 8));
    for (unsigned i = 0; i < 8; ++i) {
        coffee_generated_admission_submission_complete(
            &admission, COFFEE_DIR_LCC_TO_GICAR, true);
    }
    assert(admission.submitters[COFFEE_DIR_LCC_TO_GICAR] == 0);
    coffee_generated_admission_dequeued(
        &admission, COFFEE_DIR_LCC_TO_GICAR);
    coffee_generated_admission_dequeued(
        &admission, COFFEE_DIR_LCC_TO_GICAR);
    coffee_generated_admission_dequeued(
        &admission, COFFEE_DIR_LCC_TO_GICAR);
    for (unsigned i = 0; i < 3; ++i) {
        assert(coffee_generated_admission_reserve(
            &admission, COFFEE_DIR_GICAR_TO_LCC, 8));
        coffee_generated_admission_submission_complete(
            &admission, COFFEE_DIR_GICAR_TO_LCC, true);
    }
    assert(admission.pending_total == 8);
    assert(admission.pending_by_direction[COFFEE_DIR_LCC_TO_GICAR] == 5);
    assert(admission.pending_by_direction[COFFEE_DIR_GICAR_TO_LCC] == 3);
    for (unsigned i = 0; i < 5; ++i) {
        coffee_generated_admission_dequeued(
            &admission, COFFEE_DIR_LCC_TO_GICAR);
    }
    for (unsigned i = 0; i < 3; ++i) {
        coffee_generated_admission_dequeued(
            &admission, COFFEE_DIR_GICAR_TO_LCC);
    }
    assert(admission.pending_total == 0);

    coffee_generated_admission_t failed_send = {0};
    assert(coffee_generated_admission_reserve(
        &failed_send, COFFEE_DIR_GICAR_TO_LCC, 8));
    coffee_generated_admission_submission_complete(
        &failed_send, COFFEE_DIR_GICAR_TO_LCC, false);
    assert(failed_send.pending_total == 0);
    assert(failed_send.pending_by_direction[COFFEE_DIR_GICAR_TO_LCC] == 0);
    assert(failed_send.submitters[COFFEE_DIR_GICAR_TO_LCC] == 0);
    assert(!coffee_generated_admission_reserve(
        &failed_send, (coffee_direction_t)2, 8));
    assert(!coffee_generated_admission_reserve(
        &failed_send, (coffee_direction_t)-1, 8));
    assert(!coffee_generated_admission_reserve(
        &failed_send, COFFEE_DIR_LCC_TO_GICAR, 0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-command-admission-") as directory:
            root = Path(directory)
            caller = root / "admission.c"
            binary = root / "admission"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller),
                str(CORE_DIR / "transport_core.c"), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_generated_receipt_ring_never_reuses_queued_or_inflight_slots(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index(
            "static coffee_command_receipt_t *command_receipt_reserve_locked(")
        end = source.index("\nstatic mp_obj_t coffee_uart_enqueue_command(", start)
        allocator = source[start:end]
        witness = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#define COFFEE_COMMAND_RECEIPTS 16
struct coffee_command_receipt_t { uint8_t state; };
struct {
    uint8_t command_receipt_next;
    coffee_command_receipt_t command_receipts[COFFEE_COMMAND_RECEIPTS];
} coffee_uart;
''' + allocator + r'''
int main() {
    for (auto &receipt : coffee_uart.command_receipts) receipt.state = 1;
    coffee_uart.command_receipts[5].state = 4;
    coffee_uart.command_receipt_next = 3;
    coffee_command_receipt_t *slot = command_receipt_reserve_locked();
    assert(slot == &coffee_uart.command_receipts[5]);
    slot->state = 1;
    assert(command_receipt_reserve_locked() == nullptr);
    coffee_uart.command_receipts[12].state = 2;
    assert(command_receipt_reserve_locked() ==
           &coffee_uart.command_receipts[12]);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-command-receipts-") as directory:
            root = Path(directory)
            caller = root / "receipts.cpp"
            binary = root / "receipts"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                str(caller), "-o", str(binary)], text=True,
                capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_generated_pending_and_inflight_both_block_control_claim_settlement(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index("static bool generated_commands_settled_locked(")
        end = source.index(
            "\nstatic void control_claim_pending_sync_mask_locked(void) {", start)
        settled = source[start:end]
        complete_start = source.index("static void complete_generated_command(")
        complete_end = source.index("\nstatic void cancel_worker_commands_before_exit(",
                                    complete_start)
        complete = source[complete_start:complete_end]
        handoff = complete[:complete.index("\n    if (command->direction")]
        witness = r'''
#include "transport_core.h"
#include <cassert>
struct {
    uint8_t control_inflight_mask;
    coffee_generated_admission_t generated_admission;
} coffee_uart;
''' + settled + r'''
int main() {
    coffee_uart.generated_admission.pending_total = 1;
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    assert(!generated_commands_settled_locked(1));
    assert(generated_commands_settled_locked(2));
    coffee_uart.generated_admission.pending_total = 0;
    coffee_uart.generated_admission.pending_by_direction[0] = 0;
    coffee_uart.control_inflight_mask = 1;
    assert(!generated_commands_settled_locked(1));
    assert(generated_commands_settled_locked(2));
    coffee_uart.generated_admission.pending_total = 1;
    coffee_uart.generated_admission.pending_by_direction[1] = 1;
    assert(!generated_commands_settled_locked(3));
    return 0;
}
'''
        self.assertLess(handoff.index("state_lock();"),
                        handoff.index("generated_command_remove_pending_locked"))
        self.assertLess(handoff.index("generated_command_remove_pending_locked"),
                        handoff.index("control_inflight_mask |= direction_bit"))
        self.assertLess(handoff.index("control_inflight_mask |= direction_bit"),
                        handoff.index("state_unlock();"))
        with tempfile.TemporaryDirectory(prefix="coffee-control-claim-barrier-") as directory:
            root = Path(directory)
            caller = root / "claim_barrier.cpp"
            binary = root / "claim_barrier"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_control_claim_barrier_refcounts_overlap_and_fails_closed_on_overflow(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index(
            "static void control_claim_pending_sync_mask_locked(void) {")
        end = source.index("\nstatic bool control_commands_settled(", start)
        barrier = source[start:end]
        uart_start = source.index("static mp_obj_t coffee_uart_start(")
        uart_start_end = source.index("\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
                                     "coffee_uart_start_obj", uart_start)
        start_body = source[uart_start:uart_start_end]
        self.assertIn("control_claim_pending_sync_mask_locked();", start_body)
        self.assertNotIn("memset(coffee_uart.control_claim_pending_waiters", start_body)
        enqueue_start = source.index("static mp_obj_t coffee_uart_enqueue_command(")
        enqueue_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
            "coffee_uart_enqueue_command_obj", enqueue_start)
        enqueue = source[enqueue_start:enqueue_end]
        witness = r'''
#include "transport_core.h"
#include <cassert>
struct {
    uint8_t control_claim_pending_mask;
    uint8_t control_claim_pending_waiters[COFFEE_TRANSPORT_PORTS];
} coffee_uart;
static bool locked = false;
static void state_lock() { assert(!locked); locked = true; }
static void state_unlock() { assert(locked); locked = false; }
''' + barrier + r'''
static bool enqueue_admitted(unsigned direction) {
    state_lock();
    bool blocked = (coffee_uart.control_claim_pending_mask & (1U << direction)) != 0;
    state_unlock();
    return !blocked;
}
int main() {
    assert(control_claim_pending_begin(1));
    assert(control_claim_pending_begin(1));
    assert(control_claim_pending_begin(2));
    assert(coffee_uart.control_claim_pending_mask == 3);
    /* coffee_uart_start recomputes from references rather than clearing an
       old stopped-run waiter that still has to release its token. */
    control_claim_pending_sync_mask_locked();
    assert(coffee_uart.control_claim_pending_mask == 3);
    assert(control_claim_pending_end(1));
    assert(coffee_uart.control_claim_pending_waiters[0] == 1);
    assert(coffee_uart.control_claim_pending_mask == 3);
    assert(!enqueue_admitted(0) && !enqueue_admitted(1));
    assert(control_claim_pending_end(2));
    assert(coffee_uart.control_claim_pending_mask == 1);
    assert(!enqueue_admitted(0) && enqueue_admitted(1));
    assert(control_claim_pending_end(1));
    assert(coffee_uart.control_claim_pending_mask == 0);
    assert(enqueue_admitted(0) && enqueue_admitted(1));

    coffee_uart.control_claim_pending_waiters[0] = UINT8_MAX;
    coffee_uart.control_claim_pending_mask = 1;
    assert(!control_claim_pending_begin(3));
    assert(coffee_uart.control_claim_pending_waiters[0] == UINT8_MAX);
    assert(coffee_uart.control_claim_pending_waiters[1] == 0);
    assert(coffee_uart.control_claim_pending_mask == 1);
    assert(!enqueue_admitted(0) && enqueue_admitted(1));
    assert(!control_claim_pending_end(3));
    assert(coffee_uart.control_claim_pending_waiters[0] == UINT8_MAX);
    assert(coffee_uart.control_claim_pending_mask == 1);
    return 0;
}
'''
        self.assertGreaterEqual(enqueue.count("control_claim_pending_mask"), 2)
        with tempfile.TemporaryDirectory(prefix="coffee-claim-barrier-refs-") as directory:
            root = Path(directory)
            caller = root / "claim_barrier_refs.cpp"
            binary = root / "claim_barrier_refs"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_all_settlement_callers_release_their_barrier_reference(self):
        source = read_native_source((CORE_DIR / "coffee_uart.c"))

        def function_body(start_marker, end_marker):
            start = source.index(start_marker)
            end = source.index(end_marker, start)
            return source[start:end]

        publish = function_body(
            "static coffee_uart_control_native_error_t coffee_uart_control_publish_native(",
            "\nstatic bool control_auto_stop_program_valid(")
        service = function_body(
            "static coffee_uart_control_native_error_t coffee_uart_control_service_native(",
            "\nstatic coffee_uart_control_native_error_t coffee_uart_control_inject_native(")
        clear = function_body("static bool brew_pending_clear(",
                              "\nstatic bool brew_pending_begin(")
        begin = function_body("static bool brew_pending_begin(",
                              "\nbool coffee_uart_brew_session_valid(")
        self.assertEqual(publish.count("control_claim_pending_begin("), 1)
        self.assertEqual(publish.count("control_claim_pending_end("), 2,
                         "success and cleanup paths each release one owned reference")
        self.assertIn("pending_mask_set && !control_claim_pending_end", publish)
        self.assertEqual(service.count("control_claim_pending_begin("), 1)
        self.assertEqual(service.count("control_claim_pending_end("), 5,
                         "settle, lock, identity, digest, and success paths release")
        self.assertIn("brew_pending_clear(mask)", begin,
                      "failed settle releases the barrier acquired by begin")
        self.assertIn("control_claim_pending_end(mask)", clear)
        for marker in ("bool coffee_uart_brew_claim(",
                       "bool coffee_uart_brew_program(",
                       "void coffee_uart_brew_release("):
            start = source.index(marker)
            end = source.index("\n}", start) + 2
            self.assertIn("brew_pending_begin(", source[start:end], marker)
            self.assertIn("brew_pending_clear(", source[start:end], marker)

    def test_owned_mask_sync_cannot_publish_a_stale_snapshot_after_unlock(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index("static void control_sync_owned_mask_locked(void) {")
        locked_end = source.index("\nstatic void control_sync_owned_mask(", start)
        unlocked_end = source.index("\nstatic bool flush_control_raw(", locked_end)
        sync_functions = source[start:unlocked_end]
        witness = r'''
#include <cassert>
#include <cstdint>
#include <cstddef>
#define COFFEE_TRANSPORT_PORTS 2
#define pdTRUE 1
#define portMAX_DELAY 0
typedef int coffee_direction_t;
typedef int coffee_control_core_t;
static coffee_control_core_t core;
struct { void *control_lock; coffee_control_core_t *control_core;
         uint8_t control_owned_mask; uint8_t startup_prime_monitor_mask; }
         coffee_uart;
#define COFFEE_CONTROL_CORE (*coffee_uart.control_core)
static bool control_lock_held=false, state_locked=false, core_owned=false;
static bool inject_newer_owner=false, published_without_control_lock=false;
static void state_lock() { assert(!state_locked); state_locked=true; }
static void state_unlock() {
    assert(state_locked);
    if (!control_lock_held) published_without_control_lock=true;
    state_locked=false;
}
static int xSemaphoreTake(void *lock, int timeout) {
    (void)timeout;
    assert(lock==coffee_uart.control_lock && !control_lock_held);
    control_lock_held=true;
    return 1;
}
static void xSemaphoreGive(void *lock) {
    assert(lock==coffee_uart.control_lock && control_lock_held);
    control_lock_held=false;
    if (inject_newer_owner) {
        inject_newer_owner=false;
        core_owned=true;
        coffee_uart.control_owned_mask=1;
    }
}
static bool coffee_control_direction_enabled(
    coffee_control_core_t *value, coffee_direction_t direction) {
    assert(control_lock_held && value==coffee_uart.control_core);
    return direction==0 && core_owned;
}
static bool coffee_control_startup_prime_observes_direction(
    coffee_control_core_t *, coffee_direction_t) { return false; }
''' + sync_functions + r'''
int main() {
    coffee_uart.control_lock=&core;
    coffee_uart.control_core=&core;
    inject_newer_owner=true;
    control_sync_owned_mask();
    assert(core_owned && coffee_uart.control_owned_mask==1);
    assert(!published_without_control_lock);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-owned-mask-order-") as directory:
            root = Path(directory)
            caller = root / "owned_mask_order.cpp"
            binary = root / "owned_mask_order"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                str(caller), "-o", str(binary)], text=True,
                capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_brew_claim_publishes_owned_mask_before_last_barrier_release(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        sync_start = source.index("static void control_sync_owned_mask_locked(void) {")
        sync_end = source.index("\nstatic void control_sync_owned_mask(", sync_start)
        owned_sync = source[sync_start:sync_end]
        settle_start = source.index("static bool generated_commands_settled_locked(")
        settle_end = source.index(
            "\nstatic coffee_uart_control_native_error_t "
            "coffee_uart_control_publish_fingerprint(",
                                  settle_start)
        settlement = source[settle_start:settle_end]
        pending_start = source.index("static bool brew_pending_clear(")
        pending_end = source.index("\nbool coffee_uart_brew_session_valid(",
                                   pending_start)
        pending = source[pending_start:pending_end]
        claim_start = source.index("bool coffee_uart_brew_claim(")
        claim_end = source.index("\nstatic uint8_t brew_owner_mask_locked(",
                                claim_start)
        claim = source[claim_start:claim_end]
        witness = r'''
#include "transport_core.h"
#include <cassert>
#include <cstdint>
#define COFFEE_BREW_OWNER_ID 7
#define COFFEE_DIR_LCC_TO_GICAR 0
#define COFFEE_CONTROL_MAX_FRAME_BYTES 64
#define COFFEE_CONTROL_OK 0
#define COFFEE_CONTROL_ERR_INVALID 1
#define COFFEE_CONTROL_ERR_SESSION 2
#define pdTRUE 1
#define portMAX_DELAY 0
typedef int coffee_control_descriptor_t;
typedef int coffee_control_result_t;
typedef struct {
    bool owned[COFFEE_TRANSPORT_PORTS];
    bool startup_prime_monitor[COFFEE_TRANSPORT_PORTS];
} core_t;
static core_t core;
struct { void *control_lock; core_t *control_core; uint8_t control_owned_mask;
         uint8_t startup_prime_monitor_mask;
         uint8_t control_claim_pending_mask, control_inflight_mask;
         uint8_t control_claim_pending_waiters[COFFEE_TRANSPORT_PORTS];
         coffee_generated_admission_t generated_admission; } coffee_uart;
#define COFFEE_CONTROL_CORE (*coffee_uart.control_core)
static bool control_lock_held=false, state_locked=false, admission_window=false;
static void state_lock() { assert(!state_locked); state_locked=true; }
static void state_unlock() {
    assert(state_locked);
    bool enqueue_allowed=((coffee_uart.control_owned_mask |
        coffee_uart.control_claim_pending_mask)&1)==0;
    bool worker_allowed=(coffee_uart.control_owned_mask&1)==0;
    if (core.owned[0] && enqueue_allowed && worker_allowed)
        admission_window=true;
    state_locked=false;
}
static void vTaskDelay(unsigned ticks) { assert(ticks==1); }
static int xSemaphoreTake(void *lock, int timeout) {
    (void)timeout; assert(lock==coffee_uart.control_lock && !control_lock_held);
    control_lock_held=true; return pdTRUE;
}
static void xSemaphoreGive(void *lock) {
    assert(lock==coffee_uart.control_lock && control_lock_held);
    control_lock_held=false;
}
static bool control_session_matches_locked(const char *session) {
    assert(control_lock_held); return session!=NULL;
}
static uint32_t coffee_brew_runtime_epoch(void) { return 1; }
static int64_t esp_timer_get_time(void) { return 1000; }
static bool coffee_control_direction_enabled(core_t *value,
                                               coffee_direction_t direction) {
    assert(control_lock_held); return value->owned[direction];
}
static bool coffee_control_startup_prime_observes_direction(
    core_t *value, coffee_direction_t direction) {
    assert(control_lock_held); return value->startup_prime_monitor[direction];
}
static coffee_control_result_t coffee_control_service_claim(
    core_t *value, const char *session, uint32_t owner,
    const bool enabled[COFFEE_TRANSPORT_PORTS],
    const coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS],
    const uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES],
    uint64_t now, uint32_t lease) {
    (void)session; (void)owner; (void)descriptors; (void)masks;
    (void)now; (void)lease; assert(control_lock_held);
    value->owned[0]=enabled[0]; return COFFEE_CONTROL_OK;
}
static bool brew_claim_descriptor(coffee_control_descriptor_t *descriptor) {
    assert(descriptor!=NULL); *descriptor=3; return true;
}
''' + owned_sync + "\n" + settlement + "\n" + pending + "\n" + claim + r'''
int main() {
    coffee_uart.control_lock=&core;
    coffee_uart.control_core=&core;
    assert(coffee_uart_brew_claim("session", COFFEE_BREW_OWNER_ID, 1));
    assert(core.owned[0] && coffee_uart.control_owned_mask==1);
    assert(!admission_window);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-brew-claim-publish-") as directory:
            root = Path(directory)
            caller = root / "brew_claim_publish.cpp"
            binary = root / "brew_claim_publish"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_every_ownership_mutation_publishes_cache_before_unlock(self):
        source = read_native_source((CORE_DIR / "coffee_uart.c"))

        def body(start_marker, end_marker):
            start = source.index(start_marker)
            end = source.index(end_marker, start)
            return source[start:end]

        functions = (
            ("control_publish",
             body("static coffee_uart_control_native_error_t coffee_uart_control_publish_native(",
                  "\nstatic bool control_auto_stop_program_valid(")),
            ("control_service",
             body("static coffee_uart_control_native_error_t coffee_uart_control_service_native(",
                  "\nstatic coffee_uart_control_native_error_t coffee_uart_control_inject_native(")),
            ("control_close",
             body("static coffee_uart_control_native_error_t coffee_uart_control_close_native(",
                  "\nstatic coffee_uart_control_native_error_t coffee_uart_control_status_native(")),
        )
        for name, function in functions:
            with self.subTest(owner=name):
                self.assertLess(function.rindex("control_sync_owned_mask_locked();"),
                                function.rindex("xSemaphoreGive(coffee_uart.control_lock)"))

        for marker, next_marker in (
                ("bool coffee_uart_brew_claim(",
                 "\nstatic uint8_t brew_owner_mask_locked("),
                ("bool coffee_uart_brew_program(",
                 "\nbool coffee_uart_brew_renew("),
                ("bool coffee_uart_brew_renew(",
                 "\nvoid coffee_uart_brew_release("),
                ("void coffee_uart_brew_release(",
                 "\nstatic const char *brew_phase_name(")):
            function = body(marker, next_marker)
            with self.subTest(owner=marker):
                self.assertLess(function.rindex("control_sync_owned_mask_locked();"),
                                function.rindex("xSemaphoreGive(coffee_uart.control_lock)"))

    def test_control_wait_releases_gil_before_wait_and_reacquires_after_locks(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        settle_start = source.index("static bool generated_commands_settled_locked(")
        settle_end = source.index(
            "\nstatic coffee_uart_control_native_error_t "
            "coffee_uart_control_publish_fingerprint(", settle_start)
        settling = source[settle_start:settle_end]
        callback_start = source.index(
            "static bool control_commands_settled_releasing_gil(uint8_t mask)")
        callback_end = source.index("\nstatic void control_revoke_runtime_releasing_gil(",
                                    callback_start)
        callback = source[callback_start:callback_end]
        service_start = source.index(
            "static coffee_uart_control_native_error_t "
            "coffee_uart_control_service_native(")
        service_end = source.index(
            "\nstatic coffee_uart_control_native_error_t "
            "coffee_uart_control_inject_native(", service_start)
        service = source[service_start:service_end]
        service_binding_start = source.index(
            "static mp_obj_t coffee_uart_control_service(")
        service_binding_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
            "coffee_uart_control_service_obj", service_binding_start)
        service_binding = source[service_binding_start:service_binding_end]
        publish_start = source.index(
            "static coffee_uart_control_native_error_t "
            "coffee_uart_control_publish_native(")
        publish_end = source.index("\nstatic bool control_auto_stop_program_valid(",
                                  publish_start)
        publish_native = source[publish_start:publish_end]
        publish_binding_start = source.index(
            "static mp_obj_t coffee_uart_control_publish(")
        publish_binding_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
            "coffee_uart_control_publish_obj", publish_binding_start)
        publish_binding = source[publish_binding_start:publish_binding_end]

        witness = r'''
#include "transport_core.h"
#include <cassert>
#include <cstdint>
static bool gil_held = true;
static bool state_locked = false;
static unsigned gil_exits = 0;
static unsigned gil_enters = 0;
static unsigned delay_calls = 0;
#define MP_THREAD_GIL_EXIT() do { assert(gil_held); gil_held = false; ++gil_exits; } while (0)
#define MP_THREAD_GIL_ENTER() do { assert(!gil_held); assert(!state_locked); gil_held = true; ++gil_enters; } while (0)
struct {
    uint8_t control_inflight_mask;
    uint8_t control_claim_pending_mask;
    uint8_t control_claim_pending_waiters[COFFEE_TRANSPORT_PORTS];
    coffee_generated_admission_t generated_admission;
} coffee_uart;
static void state_lock() {
    assert(!state_locked);
    state_locked = true;
}
static void state_unlock() {
    assert(state_locked);
    state_locked = false;
}
static void vTaskDelay(unsigned ticks) {
    assert(ticks == 1);
    assert(!gil_held && !state_locked);
    ++delay_calls;
}
''' + settling + "\n" + callback + r'''
int main() {
    assert(control_claim_pending_begin(1));
    assert(coffee_uart.control_claim_pending_mask == 1);
    assert(control_commands_settled_releasing_gil(1));
    assert(gil_held && gil_exits == 1 && gil_enters == 1);
    assert(delay_calls == 0 && !state_locked);
    assert(control_claim_pending_end(1));
    assert(coffee_uart.control_claim_pending_mask == 0);
    assert(control_claim_pending_begin(1));
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    assert(!control_commands_settled_releasing_gil(1));
    assert(gil_held && gil_exits == 2 && gil_enters == 2);
    assert(delay_calls == 800 && !state_locked);
    assert(control_claim_pending_end(1));
    return 0;
}
'''
        self.assertNotIn("MP_THREAD_GIL", publish_native)
        self.assertLess(publish_binding.index("MP_THREAD_GIL_EXIT();"),
                        publish_binding.index("coffee_uart_control_publish_native("))
        self.assertLess(publish_binding.index("coffee_uart_control_publish_native("),
                        publish_binding.index("MP_THREAD_GIL_ENTER();"))
        self.assertIn("wait_until_settled(claim_mask)", service)
        self.assertLess(service.index("xSemaphoreGive(coffee_uart.control_lock);"),
                        service.index("wait_until_settled(claim_mask)"))
        self.assertIn("control_commands_settled_releasing_gil", service_binding)
        with tempfile.TemporaryDirectory(prefix="coffee-control-gil-wait-") as directory:
            root = Path(directory)
            caller = root / "control_gil_wait.cpp"
            binary = root / "control_gil_wait"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_directional_worker_selects_commands_without_rx_and_keeps_fifo_full_duplex(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        member_start = source.index(
            "static bool process_selected_worker_member(")
        member_end = source.index("\nstatic bool service_control_direction(",
                                  member_start)
        member = source[member_start:member_end]
        worker_start = source.index("static void native_worker(void *arg) {")
        worker_end = source.index("\nstatic int parse_and_validate_start(",
                                  worker_start)
        worker = source[worker_start:worker_end]
        worker = worker.replace(
            "coffee_worker_arg_t *worker = arg;",
            "coffee_worker_arg_t *worker = "
            "static_cast<coffee_worker_arg_t *>(arg);")
        receipt_start = source.index("static void command_receipt_update(")
        receipt_end = source.index(
            "\nstatic void generated_command_remove_pending_locked(",
            receipt_start)
        receipt_updates = source[receipt_start:receipt_end]
        pending_start = receipt_end + 1
        owner_helper_start = source.index(
            "\nstatic bool coffee_uart_startup_prime_generated_command_allowed(",
            pending_start)
        pending_helpers = source[pending_start:owner_helper_start]
        complete_start = source.index(
            "\nstatic void complete_generated_command(", owner_helper_start) + 1
        cancel_start = source.index(
            "static void cancel_worker_commands_before_exit(")
        complete_generated = source[complete_start:cancel_start]
        cancel_end = source.index("\nstatic bool process_selected_worker_member(",
                                  cancel_start)
        cancel_worker = source[cancel_start:cancel_end]
        witness = r'''
#include "transport_core.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#define COFFEE_COMMAND_RECEIPTS 16
#define UART_FIFO_OVF 1
#define UART_BUFFER_FULL 2
#define UART_FRAME_ERR 3
#define UART_PARITY_ERR 4
#define UART_DATA 5
#define COFFEE_ERR_CANCELLED 9
#define COFFEE_ERR_TX_IO 7
#define COFFEE_OK 0
#define COFFEE_ERR_BUSY 1
#define COFFEE_ERR_TX_STALLED 8
#define COFFEE_ERR_CONTROL_OWNS_TARGET 11
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) (ms)
#define portMAX_DELAY 0xffffffffU

using BaseType_t = int;
using TickType_t = uint32_t;
using uart_port_t = int;
struct uart_event_t { int type; size_t size; };
struct coffee_worker_arg_t { uint8_t direction; };
struct coffee_generated_command_t {
    uint32_t id;
    uint32_t run_generation;
    uint64_t queued_at_us;
    uint8_t direction;
    uint8_t length;
    uint8_t bytes[COFFEE_TRANSPORT_CHUNK_BYTES];
};
struct coffee_command_receipt_t {
    uint32_t id;
    uint16_t requested;
    uint16_t enqueued;
    uint8_t state;
    uint8_t direction;
    uint8_t error;
    uint64_t queued_at_us;
    uint32_t queue_to_tx_fifo_us;
    bool queue_to_tx_fifo_valid;
};
struct FakeSet;
struct FakeQueue {
    bool is_command;
    FakeSet *set;
    std::mutex mutex;
    std::deque<coffee_generated_command_t> commands;
    std::deque<uart_event_t> events;
};
struct FakeSet {
    std::mutex mutex;
    std::condition_variable ready_condition;
    std::deque<FakeQueue *> ready;
    FakeQueue *selected = nullptr;
};
using QueueHandle_t = FakeQueue *;
using QueueSetHandle_t = FakeSet *;
using QueueSetMemberHandle_t = FakeQueue *;
struct {
    QueueHandle_t events[COFFEE_TRANSPORT_PORTS] = {};
    QueueHandle_t command_queues[COFFEE_TRANSPORT_PORTS] = {};
    QueueSetHandle_t worker_queue_sets[COFFEE_TRANSPORT_PORTS] = {};
    coffee_generated_admission_t generated_admission = {};
    coffee_command_receipt_t command_receipts[COFFEE_COMMAND_RECEIPTS] = {};
    uint8_t control_owned_mask = 0;
    uint8_t startup_prime_monitor_mask = 0;
    uint8_t control_inflight_mask = 0;
    uint32_t run_generation = 7;
} coffee_uart;
static bool coffee_uart_startup_prime_generated_command_allowed(
    coffee_direction_t direction);
static bool service_control_direction(unsigned direction);

static thread_local unsigned current_direction = 0;
static std::mutex state_mutex;
static std::atomic<bool> worker_done[COFFEE_TRANSPORT_PORTS] = {};
static std::atomic<unsigned> command_count[COFFEE_TRANSPORT_PORTS] = {};
static unsigned commands_before_exit[COFFEE_TRANSPORT_PORTS] = {};
static std::atomic<int> active_writes{0};
static std::atomic<int> max_active_writes{0};
static std::mutex result_mutex;
static std::vector<std::pair<unsigned, uint32_t>> command_order;
static std::vector<uint8_t> rx_data[COFFEE_TRANSPORT_PORTS];
static unsigned forwarded_rx_chunks = 0;
static unsigned fault_count = 0;
static std::atomic<unsigned> forward_calls{0};
static bool transport_running = true;
static coffee_forward_result_t forward_result[COFFEE_TRANSPORT_PORTS] = {};
static bool startup_cleanup_available = false;
static unsigned startup_cleanup_count = 0;

static void update_max_active(int value) {
    int previous = max_active_writes.load();
    while (value > previous && !max_active_writes.compare_exchange_weak(
               previous, value)) {}
}
static void fake_queue_reset(FakeQueue &queue, FakeSet &set, bool commands) {
    queue.is_command = commands;
    queue.set = &set;
    queue.commands.clear();
    queue.events.clear();
    std::lock_guard<std::mutex> lock(set.mutex);
    set.ready.clear();
    set.selected = nullptr;
}
static void fake_command(FakeQueue &queue,
                         const coffee_generated_command_t &command) {
    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        queue.commands.push_back(command);
    }
    {
        std::lock_guard<std::mutex> lock(queue.set->mutex);
        queue.set->ready.push_back(&queue);
    }
    queue.set->ready_condition.notify_one();
}
static void fake_event(FakeQueue &queue, const uart_event_t &event) {
    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        queue.events.push_back(event);
    }
    {
        std::lock_guard<std::mutex> lock(queue.set->mutex);
        queue.set->ready.push_back(&queue);
    }
    queue.set->ready_condition.notify_one();
}
static QueueSetMemberHandle_t xQueueSelectFromSet(
    QueueSetHandle_t set, TickType_t wait) {
    std::unique_lock<std::mutex> lock(set->mutex);
    if (set->ready.empty() && wait != 0) {
        set->ready_condition.wait_for(lock, std::chrono::milliseconds(wait),
                                      [&] { return !set->ready.empty(); });
    }
    if (set->ready.empty()) return nullptr;
    set->selected = set->ready.front();
    set->ready.pop_front();
    return set->selected;
}
static BaseType_t xQueueReceive(QueueHandle_t queue, void *out, TickType_t) {
    {
        std::lock_guard<std::mutex> lock(queue->set->mutex);
        assert(queue->set->selected == queue);
        queue->set->selected = nullptr;
    }
    std::lock_guard<std::mutex> lock(queue->mutex);
    if (queue->is_command) {
        if (queue->commands.empty()) return pdFALSE;
        *static_cast<coffee_generated_command_t *>(out) = queue->commands.front();
        queue->commands.pop_front();
    } else {
        if (queue->events.empty()) return pdFALSE;
        *static_cast<uart_event_t *>(out) = queue->events.front();
        queue->events.pop_front();
    }
    return pdTRUE;
}
static bool wait_for_start(unsigned direction) {
    current_direction = direction;
    return true;
}
static bool stop_or_fault_requested(void) {
    return worker_done[current_direction].load();
}
static void sample_worker_stack(unsigned) {}
static void worker_finish(unsigned) {}
static bool service_control_direction(unsigned direction) {
    if (startup_cleanup_available &&
        direction == COFFEE_DIR_LCC_TO_GICAR) {
        coffee_uart.control_owned_mask &= (uint8_t)~1U;
        startup_cleanup_available = false;
        ++startup_cleanup_count;
    }
    return true;
}
static void state_lock(void) { state_mutex.lock(); }
static void state_unlock(void) { state_mutex.unlock(); }
void coffee_generated_admission_dequeued(
    coffee_generated_admission_t *admission, coffee_direction_t direction) {
    if (admission == nullptr || direction > COFFEE_DIR_GICAR_TO_LCC) return;
    if (admission->pending_total != 0 &&
        admission->pending_by_direction[direction] != 0) {
        --admission->pending_total;
        --admission->pending_by_direction[direction];
    }
}
static void vTaskDelay(TickType_t ticks) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
}
static void mark_worker_fault(uint8_t) {
    ++fault_count;
    worker_done[current_direction] = true;
}
static void report_rx_error(unsigned, uint8_t) {
    ++fault_count;
    worker_done[current_direction] = true;
}
static uint64_t esp_timer_get_time(void) { return 100; }
static int uart_read_bytes(uart_port_t port, uint8_t *out, uint32_t length,
                           TickType_t) {
    std::vector<uint8_t> &pending = rx_data[port];
    size_t count = std::min<size_t>(length, pending.size());
    if (count == 0) return 0;
    std::memcpy(out, pending.data(), count);
    pending.erase(pending.begin(), pending.begin() + count);
    return static_cast<int>(count);
}
static bool forward_control_input(unsigned direction, const uint8_t *,
                                  size_t, uint64_t) {
    ++forwarded_rx_chunks;
    worker_done[direction] = true;
    return true;
}
static bool steam_mode_interception_required(void) { return false; }
static bool forward_read_chunk(unsigned direction, const uint8_t *,
                               size_t, uint64_t) {
    ++forwarded_rx_chunks;
    worker_done[direction] = true;
    return true;
}
static bool generated_command_running(void) { return transport_running; }
static coffee_forward_result_t forward_target_chunk(
    unsigned direction, const uint8_t *bytes, size_t length,
    coffee_capture_origin_t, uint64_t, size_t *enqueued,
    uint64_t *tx_fifo_enqueued_us) {
    int active = active_writes.fetch_add(1) + 1;
    update_max_active(active);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ++forward_calls;
    {
        std::lock_guard<std::mutex> lock(result_mutex);
        command_order.emplace_back(direction, bytes[0]);
    }
    active_writes.fetch_sub(1);
    *enqueued = length;
    *tx_fifo_enqueued_us = 200;
    if (++command_count[direction] >= commands_before_exit[direction]) {
        worker_done[direction] = true;
    }
    return forward_result[direction];
}

''' + receipt_updates + "\n" + pending_helpers + r'''
static bool coffee_uart_startup_prime_generated_command_allowed(
    coffee_direction_t direction) {
    return startup_cleanup_available &&
        direction == COFFEE_DIR_LCC_TO_GICAR;
}
''' + "\n" + complete_generated + "\n" + cancel_worker + "\n" + member + "\n" + worker + r'''

static coffee_generated_command_t command(unsigned direction, uint32_t id) {
    coffee_generated_command_t value = {};
    value.run_generation = coffee_uart.run_generation;
    value.queued_at_us = 100;
    value.direction = static_cast<uint8_t>(direction);
    value.id = id;
    value.length = 1;
    value.bytes[0] = static_cast<uint8_t>(id);
    return value;
}
static void reset_results(void) {
    worker_done[0] = worker_done[1] = false;
    command_count[0] = command_count[1] = 0;
    commands_before_exit[0] = commands_before_exit[1] = 0;
    active_writes = 0;
    max_active_writes = 0;
    forward_calls = 0;
    transport_running = true;
    startup_cleanup_available = false;
    startup_cleanup_count = 0;
    forward_result[0] = forward_result[1] = COFFEE_FORWARD_COMPLETE;
    command_order.clear();
    rx_data[0].clear();
    rx_data[1].clear();
    forwarded_rx_chunks = 0;
    fault_count = 0;
}
int main(void) {
    FakeQueue events[2] = {};
    FakeQueue commands[2] = {};
    FakeSet sets[2] = {};
    coffee_uart.events[0] = &events[0];
    coffee_uart.events[1] = &events[1];
    coffee_uart.command_queues[0] = &commands[0];
    coffee_uart.command_queues[1] = &commands[1];
    coffee_uart.worker_queue_sets[0] = &sets[0];
    coffee_uart.worker_queue_sets[1] = &sets[1];

    reset_results();
    fake_queue_reset(events[0], sets[0], false);
    fake_queue_reset(commands[0], sets[0], true);
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 2;
    coffee_uart.generated_admission.pending_by_direction[0] = 2;
    coffee_uart.command_receipts[0] = {21, 1, 0, 1, 0, 0, 100, 0, false};
    coffee_uart.command_receipts[1] = {22, 1, 0, 1, 0, 0, 100, 0, false};
    commands_before_exit[0] = 2;
    fake_command(commands[0], command(0, 21));
    fake_command(commands[0], command(0, 22));
    coffee_worker_arg_t worker0 = {0};
    std::thread no_rx_worker(native_worker, &worker0);
    no_rx_worker.join();
    assert(command_count[0] == 2);
    assert(command_order.size() == 2);
    assert(command_order[0].second == 21 && command_order[1].second == 22);
    assert(coffee_uart.generated_admission.pending_total == 0);
    assert(coffee_uart.command_receipts[0].state == 2);
    assert(coffee_uart.command_receipts[1].state == 2);
    assert(coffee_uart.command_receipts[0].queue_to_tx_fifo_us == 100);
    assert(coffee_uart.command_receipts[0].queue_to_tx_fifo_valid);
    assert(forwarded_rx_chunks == 0);
    assert(fault_count == 0);

    reset_results();
    fake_queue_reset(events[0], sets[0], false);
    fake_queue_reset(commands[0], sets[0], true);
    fake_queue_reset(events[1], sets[1], false);
    fake_queue_reset(commands[1], sets[1], true);
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 2;
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    coffee_uart.generated_admission.pending_by_direction[1] = 1;
    coffee_uart.command_receipts[2] = {31, 1, 0, 1, 0, 0, 100, 0, false};
    coffee_uart.command_receipts[3] = {41, 1, 0, 1, 1, 0, 100, 0, false};
    commands_before_exit[0] = commands_before_exit[1] = 1;
    fake_command(commands[0], command(0, 31));
    fake_command(commands[1], command(1, 41));
    coffee_worker_arg_t worker1 = {1};
    std::thread left(native_worker, &worker0);
    std::thread right(native_worker, &worker1);
    left.join();
    right.join();
    assert(command_count[0] == 1 && command_count[1] == 1);
    assert(max_active_writes == 2);
    assert(fault_count == 0);
    assert(coffee_uart.generated_admission.pending_total == 0);

    reset_results();
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 1;
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    coffee_uart.command_receipts[4] = {71, 1, 0, 1, 0, 0, 100, 0, false};
    coffee_generated_command_t stale = command(0, 71);
    stale.run_generation = coffee_uart.run_generation - 1;
    complete_generated_command(0, &stale);
    assert(coffee_uart.generated_admission.pending_total == 0);
    assert(coffee_uart.control_inflight_mask == 0);
    assert(forward_calls == 0);
    assert(coffee_uart.command_receipts[4].state == 4);
    assert(coffee_uart.command_receipts[4].error == COFFEE_ERR_CANCELLED);

    reset_results();
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 1;
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    coffee_uart.command_receipts[5] = {72, 1, 0, 1, 0, 0, 100, 0, false};
    coffee_uart.control_owned_mask = 1;
    coffee_generated_command_t owned = command(0, 72);
    complete_generated_command(0, &owned);
    assert(coffee_uart.generated_admission.pending_total == 0);
    assert(coffee_uart.control_inflight_mask == 0);
    assert(forward_calls == 0);
    assert(coffee_uart.command_receipts[5].state == 4);
    assert(coffee_uart.command_receipts[5].error ==
           COFFEE_ERR_CONTROL_OWNS_TARGET);
    coffee_uart.control_owned_mask = 0;

    reset_results();
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 1;
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    coffee_uart.command_receipts[6] = {73, 1, 0, 1, 0, 0, 100, 0, false};
    coffee_uart.control_owned_mask = 1;
    startup_cleanup_available = true;
    commands_before_exit[0] = 1;
    coffee_generated_command_t after_startup_cleanup = command(0, 73);
    complete_generated_command(0, &after_startup_cleanup);
    assert(startup_cleanup_count == 1 && !startup_cleanup_available);
    assert(coffee_uart.control_owned_mask == 0);
    assert(coffee_uart.generated_admission.pending_total == 0);
    assert(coffee_uart.control_inflight_mask == 0);
    assert(forward_calls == 1 && command_count[0] == 1);
    assert(command_order.size() == 1 && command_order[0].second == 73);
    assert(coffee_uart.command_receipts[6].state == 2);

    reset_results();
    fake_queue_reset(events[0], sets[0], false);
    fake_queue_reset(commands[0], sets[0], true);
    rx_data[0] = {0x80, 0x01, 0x81};
    fake_event(events[0], uart_event_t{UART_DATA, rx_data[0].size()});
    std::thread rx_worker(native_worker, &worker0);
    rx_worker.join();
    assert(forwarded_rx_chunks == 1);
    assert(rx_data[0].empty());
    assert(fault_count == 0);

    reset_results();
    fake_queue_reset(events[0], sets[0], false);
    fake_queue_reset(commands[0], sets[0], true);
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 2;
    coffee_uart.generated_admission.pending_by_direction[0] = 2;
    coffee_uart.command_receipts[0] = {51, 1, 0, 1, 0, 0, 0, 0, false};
    coffee_uart.command_receipts[1] = {52, 1, 0, 1, 0, 0, 0, 0, false};
    fake_event(events[0], uart_event_t{UART_DATA, 1});
    fake_command(commands[0], command(0, 51));
    fake_command(commands[0], command(0, 52));
    cancel_worker_commands_before_exit(0);
    assert(coffee_uart.generated_admission.pending_total == 0);
    assert(coffee_uart.generated_admission.pending_by_direction[0] == 0);
    assert(coffee_uart.command_receipts[0].state == 4);
    assert(coffee_uart.command_receipts[1].state == 4);
    assert(coffee_uart.command_receipts[0].error == COFFEE_ERR_CANCELLED);
    assert(coffee_uart.command_receipts[1].error == COFFEE_ERR_CANCELLED);

    reset_results();
    fake_queue_reset(events[0], sets[0], false);
    fake_queue_reset(commands[0], sets[0], true);
    coffee_uart.generated_admission = {};
    coffee_uart.generated_admission.pending_total = 1;
    coffee_uart.generated_admission.pending_by_direction[0] = 1;
    coffee_uart.generated_admission.submitters[0] = 1;
    coffee_uart.command_receipts[0] = {61, 1, 0, 1, 0, 0, 0, 0, false};
    std::thread cancellation(cancel_worker_commands_before_exit, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    fake_command(commands[0], command(0, 61));
    state_lock();
    coffee_uart.generated_admission.submitters[0] = 0;
    state_unlock();
    cancellation.join();
    assert(coffee_uart.generated_admission.pending_total == 0);
    assert(coffee_uart.command_receipts[0].state == 4);
    assert(coffee_uart.command_receipts[0].error == COFFEE_ERR_CANCELLED);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-uart-queue-set-") as directory:
            root = Path(directory)
            caller = root / "queue_set.cpp"
            binary = root / "queue_set"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-pthread", "-I", str(CORE_DIR), str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_uart_queue_set_lifecycle_preserves_control_barriers_and_receipt_timing(self):
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        install_start = source.index("static int idf_install(")
        install_end = source.index("\nstatic bool idf_claim_reservation(",
                                   install_start)
        install = source[install_start:install_end]
        attach_start = source.index("static bool attach_uart_event_queue(")
        attach_end = source.index("\nstatic void capture_lock(", attach_start)
        attach = source[attach_start:attach_end]
        cleanup_start = source.index("static int idf_delete_driver(")
        cleanup_end = source.index("\nstatic void idf_release(", cleanup_start)
        cleanup = source[cleanup_start:cleanup_end]
        quiesce_start = source.index(
            "static esp_err_t quiesce_and_detach_worker_queue_members(")
        quiesce_end = source.index("\nstatic int idf_delete_driver(",
                                  quiesce_start)
        quiesce = source[quiesce_start:quiesce_end]
        drain_start = source.index(
            "static bool drain_worker_queue_set(unsigned direction) {")
        detach_start = source.index("static bool detach_worker_queue_members(",
                                    drain_start)
        detach_end = source.index("\nstatic int idf_delete_driver(", detach_start)
        drain_and_detach = source[drain_start:detach_end]
        mask_start = source.index("#if SOC_UART_SUPPORT_WAKEUP_INT")
        mask_end = source.index("#define COFFEE_SAFE_GPIO_MASK", mask_start)
        uart_masks = source[mask_start:mask_end]
        worker_start = source.index("static void native_worker(void *arg) {")
        worker_end = source.index("\nstatic int parse_and_validate_start(",
                                  worker_start)
        worker = source[worker_start:worker_end]
        enqueue_start = source.index("static mp_obj_t coffee_uart_enqueue_command(")
        enqueue_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN("
            "coffee_uart_enqueue_command_obj", enqueue_start)
        enqueue = source[enqueue_start:enqueue_end]
        claim_start = source.index("static bool generated_commands_settled_locked(")
        claim_end = source.index("\nstatic bool control_commands_settled(",
                                 claim_start)
        claim = source[claim_start:claim_end]
        boundary_start = source.index("static bool send_boundary_injection(")
        boundary_end = source.index("\nstatic bool forward_control_input(",
                                    boundary_start)
        boundary = source[boundary_start:boundary_end]

        self.assertIn("#define COFFEE_COMMAND_QUEUE_DEPTH 8", source)
        self.assertIn("COFFEE_UART_EVENT_QUEUE + COFFEE_COMMAND_QUEUE_DEPTH",
                      source)
        self.assertNotIn("command_worker_task", source)
        self.assertNotIn("COFFEE_COMMAND_STACK_BYTES", source)
        self.assertIn("xQueueCreateSet(", source)
        self.assertIn("xQueueAddToSet((QueueSetMemberHandle_t)commands", source)
        self.assertIn("xQueueAddToSet((QueueSetMemberHandle_t)events, queue_set)",
                      attach)
        self.assertIn("uart_disable_intr_mask((uart_port_t)direction,",
                      attach)
        self.assertLess(attach.index("uart_disable_intr_mask"),
                        attach.index("xQueueReceive"))
        self.assertIn("COFFEE_UART_EVENT_ATTACH_ATTEMPTS", attach)
        self.assertIn("startup_events[(*startup_event_count)++] = event", attach)
        self.assertIn("attach_uart_event_queue(port", install)
        self.assertIn("uart_intr_config((uart_port_t)port, &intr_config)",
                      install)
        self.assertNotIn("uart_set_rx_full_threshold", install)
        self.assertLess(install.index("attach_uart_event_queue(port"),
                        install.index("uart_intr_config((uart_port_t)port"))
        self.assertLess(install.index("xQueueSend(coffee_uart.events[port"),
                        install.index("uart_intr_config((uart_port_t)port"))
        self.assertIn("#define COFFEE_RX_FULL_THRESHOLD 1", source)
        self.assertIn("COFFEE_UART_DEFAULT_INTR_MASK", source)
        self.assertIn("COFFEE_UART_EVENT_INTR_MASK", source)
        for interrupt in (
                "UART_INTR_RXFIFO_FULL", "UART_INTR_RXFIFO_TOUT",
                "UART_INTR_RXFIFO_OVF", "UART_INTR_BRK_DET",
                "UART_INTR_FRAM_ERR", "UART_INTR_PARITY_ERR",
                "UART_INTR_CMD_CHAR_DET", "UART_INTR_WAKEUP"):
            self.assertIn(interrupt, uart_masks)
        self.assertIn("xQueueSelectFromSet(", worker)
        self.assertIn("coffee_generated_admission_reserve(", enqueue)
        self.assertIn("COFFEE_GENERATED_COMMAND_LIMIT", enqueue)
        self.assertIn("generated_admission.pending_by_direction", claim)
        self.assertIn("control_inflight_mask", claim)
        self.assertIn("queue_to_tx_fifo_us", source)
        self.assertIn("if (receipt->state != 1)", source)
        self.assertIn("record.tx_fifo_enqueued_us", source)
        self.assertIn("COFFEE_QUEUE_SET_QUIESCE_ATTEMPTS", drain_and_detach)
        self.assertIn("COFFEE_WORKER_QUEUE_SET_DEPTH", drain_and_detach)
        self.assertIn("uart_flush_input", quiesce)
        self.assertIn("uart_disable_intr_mask", quiesce)
        self.assertNotIn("uart_disable_rx_intr", quiesce)
        self.assertIn("detach_worker_queue_members(port)", quiesce)
        self.assertLess(quiesce.index("uart_disable_intr_mask"),
                        quiesce.index("uart_flush_input"))
        self.assertLess(quiesce.index("uart_flush_input"),
                        quiesce.index("detach_worker_queue_members(port)"))
        self.assertIn("quiesce_and_detach_worker_queue_members(port)", cleanup)
        self.assertLess(cleanup.index("quiesce_and_detach_worker_queue_members(port)"),
                        cleanup.index("uart_driver_delete"))
        self.assertIn("uart_driver_delete", cleanup)
        self.assertIn("boundary_frame_id", boundary)
        self.assertIn("coffee_control_take_injection", boundary)
        self.assertIn("coffee_control_authorize_event", boundary)

    def test_uart_install_applies_rx_threshold_with_final_intr_config(self):
        compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        install_start = source.index("static int idf_install(")
        install_end = source.index("\nstatic bool idf_claim_reservation(",
                                   install_start)
        install = source[install_start:install_end]

        def macro_value(name):
            line = next(line for line in source.splitlines()
                        if line.startswith("#define " + name + " "))
            return line.split()[-1]

        prefix = f'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SOC_UART_SUPPORT_WAKEUP_INT 1
#define UART_INTR_RXFIFO_FULL (1U << 0)
#define UART_INTR_RXFIFO_TOUT (1U << 1)
#define UART_INTR_RXFIFO_OVF (1U << 2)
#define UART_INTR_BRK_DET (1U << 3)
#define UART_INTR_PARITY_ERR (1U << 4)
#define UART_INTR_WAKEUP (1U << 5)
#define UART_INTR_FRAM_ERR (1U << 6)
#define UART_INTR_CMD_CHAR_DET (1U << 7)
#define UART_INTR_TXFIFO_EMPTY (1U << 8)
#define UART_DATA 1
#define COFFEE_UART_DEFAULT_INTR_MASK (UART_INTR_RXFIFO_FULL | \
    UART_INTR_RXFIFO_TOUT | UART_INTR_RXFIFO_OVF | UART_INTR_BRK_DET | \
    UART_INTR_PARITY_ERR | UART_INTR_WAKEUP)
#define COFFEE_UART_EVENT_INTR_MASK (COFFEE_UART_DEFAULT_INTR_MASK | \
    UART_INTR_FRAM_ERR | UART_INTR_CMD_CHAR_DET)
#define COFFEE_TRANSPORT_PORTS 2
#define COFFEE_UART_EVENT_QUEUE {macro_value("COFFEE_UART_EVENT_QUEUE")}
#define COFFEE_RX_FULL_THRESHOLD {macro_value("COFFEE_RX_FULL_THRESHOLD")}
#define COFFEE_RX_TIMEOUT_SYMBOLS {macro_value("COFFEE_RX_TIMEOUT_SYMBOLS")}
#define COFFEE_RX_RING_BYTES {macro_value("COFFEE_RX_RING_BYTES")}
#define COFFEE_INSTALL_PARTIAL 1
#define ESP_OK 0
#define ESP_FAIL -1
#define pdTRUE 1
#define UART_DATA_5_BITS 5
#define UART_DATA_6_BITS 6
#define UART_DATA_7_BITS 7
#define UART_DATA_8_BITS 8
#define UART_PARITY_DISABLE 0
#define UART_PARITY_EVEN 1
#define UART_PARITY_ODD 2
#define UART_STOP_BITS_1 1
#define UART_STOP_BITS_2 2
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_XTAL 1
#define UART_SCLK_DEFAULT 0
#define UART_PIN_NO_CHANGE -1
#define UART_SIGNAL_RXD_INV (1U << 0)
#define UART_SIGNAL_TXD_INV (1U << 1)
typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef int uart_port_t;
typedef int esp_err_t;
typedef void *QueueHandle_t;
typedef struct {{ int type; size_t size; }} uart_event_t;
typedef struct {{
    int baud_rate, data_bits, parity, stop_bits, flow_ctrl;
    int rx_flow_ctrl_thresh, source_clk;
}} uart_config_t;
typedef struct {{
    uint32_t intr_enable_mask;
    uint8_t rx_timeout_thresh;
    uint8_t txfifo_empty_intr_thresh;
    uint8_t rxfifo_full_thresh;
}} uart_intr_config_t;
typedef struct {{
    uint8_t id;
    int rx, tx, baudrate, bits, parity, stop;
    bool invert_rx, invert_tx;
}} coffee_uart_config_t;

struct {{ QueueHandle_t events[COFFEE_TRANSPORT_PORTS];
         bool driver_installed[COFFEE_TRANSPORT_PORTS]; }} coffee_uart;
typedef struct {{
    uint32_t intr_mask;
    uint8_t rx_full_threshold, rx_timeout_threshold;
    unsigned setter_calls, intr_config_calls, queue_replays, sequence;
    unsigned last_replay_sequence, activation_sequence;
}} fake_uart_t;
static fake_uart_t fake;
static const uint32_t kDriverDefaultMask = COFFEE_UART_DEFAULT_INTR_MASK;
static esp_err_t intr_config_result = ESP_OK;

static esp_err_t uart_disable_intr_mask(uart_port_t port, uint32_t mask) {{
    assert(port == 0);
    fake.intr_mask &= ~mask;
    ++fake.sequence;
    return ESP_OK;
}}
static esp_err_t uart_set_rx_full_threshold(uart_port_t port, int threshold) {{
    assert(port == 0);
    ++fake.setter_calls;
    if (fake.intr_mask & UART_INTR_RXFIFO_FULL)
        fake.rx_full_threshold = (uint8_t)threshold;
    return ESP_OK;
}}
static esp_err_t uart_intr_config(uart_port_t port,
                                  const uart_intr_config_t *config) {{
    assert(port == 0);
    assert(fake.intr_mask == 0);
    assert(fake.rx_full_threshold == 120);
    assert(fake.rx_timeout_threshold == 10);
    assert(fake.queue_replays == 2);
    ++fake.intr_config_calls;
    if (config->intr_enable_mask & UART_INTR_RXFIFO_TOUT)
        fake.rx_timeout_threshold = config->rx_timeout_thresh;
    else
        fake.rx_timeout_threshold = 0;
    if (config->intr_enable_mask & UART_INTR_RXFIFO_FULL)
        fake.rx_full_threshold = config->rxfifo_full_thresh;
    if (intr_config_result != ESP_OK) return intr_config_result;
    fake.activation_sequence = ++fake.sequence;
    fake.intr_mask = config->intr_enable_mask;
    return ESP_OK;
}}
static esp_err_t uart_param_config(uart_port_t port,
                                   const uart_config_t *config) {{
    assert(port == 0 && config->baud_rate == 9600);
    return ESP_OK;
}}
static bool ensure_worker_queue_resources(unsigned direction) {{
    return direction == 0;
}}
static esp_err_t uart_driver_install(uart_port_t port, int rx_size,
                                     int tx_size, int queue_size,
                                     QueueHandle_t *events, int flags) {{
    assert(port == 0 && rx_size == COFFEE_RX_RING_BYTES && tx_size == 0);
    assert(queue_size == COFFEE_UART_EVENT_QUEUE && flags == 0);
    fake.rx_full_threshold = 120;  // IDF driver default on ESP32-S3.
    fake.rx_timeout_threshold = 10;
    fake.intr_mask = kDriverDefaultMask;
    *events = (void *)1;
    return ESP_OK;
}}
static esp_err_t uart_set_pin(uart_port_t port, int tx, int rx,
                              int rts, int cts) {{
    assert(port == 0 && tx == 17 && rx == 8);
    assert(rts == UART_PIN_NO_CHANGE && cts == UART_PIN_NO_CHANGE);
    return ESP_OK;
}}
static esp_err_t uart_set_line_inverse(uart_port_t port, uint32_t inversion) {{
    assert(port == 0 && inversion ==
        (UART_SIGNAL_RXD_INV | UART_SIGNAL_TXD_INV));
    return ESP_OK;
}}
static BaseType_t xQueueSend(QueueHandle_t queue, const void *item,
                             TickType_t ticks) {{
    assert(queue == coffee_uart.events[0] && ticks == 0);
    assert(fake.intr_mask == 0);
    assert(((const uart_event_t *)item)->type == UART_DATA);
    ++fake.queue_replays;
    fake.last_replay_sequence = ++fake.sequence;
    return pdTRUE;
}}
static bool attach_uart_event_queue(unsigned direction,
                                    uart_event_t *startup_events,
                                    size_t capacity,
                                    size_t *startup_event_count) {{
    assert(direction == 0 && capacity >= 2);
    if (uart_disable_intr_mask((uart_port_t)direction,
                               COFFEE_UART_EVENT_INTR_MASK) != ESP_OK)
        return false;
    startup_events[0] = (uart_event_t){{UART_DATA, 3}};
    startup_events[1] = (uart_event_t){{UART_DATA, 2}};
    *startup_event_count = 2;
    return true;
}}
'''
        witness = prefix + install + r'''
int main(void) {
    // IDF 5.5.4's setter reports success but does not change CONF1 while RXFULL
    // is masked, which is exactly the attach-before-configure ordering here.
    fake.intr_mask = 0;
    fake.rx_full_threshold = 120;
    assert(uart_set_rx_full_threshold(0, 64) == ESP_OK);
    assert(fake.setter_calls == 1 && fake.rx_full_threshold == 120);

    fake = (fake_uart_t){0};
    memset(&coffee_uart, 0, sizeof(coffee_uart));
    coffee_uart_config_t config = {
        .id = 0, .rx = 8, .tx = 17, .baudrate = 9600,
        .bits = 8, .parity = -1, .stop = 1,
        .invert_rx = true, .invert_tx = true,
    };
    assert(idf_install(NULL, 0, &config) == 0);
    assert(fake.setter_calls == 0);
    assert(fake.intr_config_calls == 1);
    assert(fake.queue_replays == 2);
    assert(fake.activation_sequence > fake.last_replay_sequence);
    assert(fake.rx_full_threshold == 1);
    assert(fake.rx_timeout_threshold == 1);
    assert(fake.intr_mask == COFFEE_UART_DEFAULT_INTR_MASK);

    intr_config_result = ESP_FAIL;
    fake = (fake_uart_t){0};
    memset(&coffee_uart, 0, sizeof(coffee_uart));
    assert(idf_install(NULL, 0, &config) == COFFEE_INSTALL_PARTIAL);
    assert(fake.queue_replays == 2 && fake.intr_config_calls == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-uart-rx-threshold-") as directory:
            root = Path(directory)
            caller = root / "installer.c"
            binary = root / "installer"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(caller), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_uart_event_membership_attach_and_detach_are_bounded_under_isr_races(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        attach_start = source.index("static bool attach_uart_event_queue(")
        attach_end = source.index("\nstatic void capture_lock(", attach_start)
        attach = source[attach_start:attach_end]
        drain_start = source.index(
            "static bool drain_worker_queue_set(unsigned direction) {")
        detach_start = source.index("static bool detach_worker_queue_members(",
                                    drain_start)
        quiesce_start = source.index(
            "static esp_err_t quiesce_and_detach_worker_queue_members(")
        drain_detach = source[drain_start:quiesce_start]
        quiesce_end = source.index("\nstatic int idf_delete_driver(",
                                  quiesce_start)
        quiesce = source[quiesce_start:quiesce_end]
        witness = r'''
#include <cassert>
#include <cstdint>
#include <stddef.h>
#include <deque>
#include <vector>

#define COFFEE_TRANSPORT_PORTS 2
#define COFFEE_UART_EVENT_QUEUE 8
#define COFFEE_COMMAND_QUEUE_DEPTH 8
#define COFFEE_WORKER_QUEUE_SET_DEPTH 16
#define COFFEE_UART_EVENT_ATTACH_ATTEMPTS (COFFEE_UART_EVENT_QUEUE + 1U)
#define COFFEE_QUEUE_SET_QUIESCE_ATTEMPTS 4U
#define COFFEE_UART_EVENT_INTR_MASK 0x7ffffU
#define UART_DATA 1
#define UART_FRAME_ERR 2
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2

using BaseType_t = int;
using UBaseType_t = uint32_t;
using esp_err_t = int;
using TickType_t = uint32_t;
using uart_port_t = int;
struct uart_event_t { int type; size_t size; };
struct coffee_generated_command_t { uint32_t id; };
struct FakeSet;
struct FakeQueue {
    bool is_command = false;
    bool in_set = false;
    FakeSet *set = nullptr;
    std::deque<uart_event_t> events;
    std::deque<coffee_generated_command_t> commands;
};
struct FakeSet {
    std::deque<FakeQueue *> ready;
    FakeQueue *selected = nullptr;
};
using QueueHandle_t = void *;
using QueueSetHandle_t = FakeSet *;
using QueueSetMemberHandle_t = void *;
struct {
    QueueHandle_t events[COFFEE_TRANSPORT_PORTS] = {};
    QueueHandle_t command_queues[COFFEE_TRANSPORT_PORTS] = {};
    QueueSetHandle_t worker_queue_sets[COFFEE_TRANSPORT_PORTS] = {};
    bool event_queue_in_set[COFFEE_TRANSPORT_PORTS] = {};
    bool command_queue_in_set[COFFEE_TRANSPORT_PORTS] = {};
    bool driver_installed[COFFEE_TRANSPORT_PORTS] = {};
    bool event_sources_quiesced[COFFEE_TRANSPORT_PORTS] = {};
    uint32_t rx_buffer_discarded[COFFEE_TRANSPORT_PORTS] = {};
} coffee_uart;

static std::vector<FakeSet *> known_sets;
static unsigned disable_calls = 0;
static unsigned flush_calls = 0;
static uint32_t last_disabled_mask = 0;
static unsigned operation_sequence = 0;
static unsigned mask_sequence = 0;
static unsigned flush_sequence = 0;
static unsigned add_attempts = 0;
static unsigned remove_attempts = 0;
static unsigned inject_add_remaining = 0;
static bool inject_add_forever = false;
static unsigned inject_remove_remaining = 0;
static bool inject_remove_forever = false;

static void push_unattached_error(FakeQueue *queue) {
    queue->events.push_back(uart_event_t{UART_FRAME_ERR, 0});
}
static void push_member_event(FakeQueue *queue, uart_event_t event) {
    queue->events.push_back(event);
    if (queue->in_set) queue->set->ready.push_back(queue);
}
static esp_err_t uart_disable_intr_mask(int, uint32_t mask) {
    ++disable_calls;
    last_disabled_mask = mask;
    mask_sequence = ++operation_sequence;
    return ESP_OK;
}
static esp_err_t uart_get_buffered_data_len(int, size_t *length) {
    *length = 13;
    return ESP_OK;
}
static esp_err_t uart_flush_input(int) {
    ++flush_calls;
    flush_sequence = ++operation_sequence;
    return ESP_OK;
}
static void state_lock(void) {}
static void state_unlock(void) {}
static BaseType_t xQueueAddToSet(QueueSetMemberHandle_t member,
                                 QueueSetHandle_t queue_set) {
    ++add_attempts;
    FakeQueue *queue = static_cast<FakeQueue *>(member);
    if (inject_add_forever || inject_add_remaining != 0) {
        if (!inject_add_forever) --inject_add_remaining;
        push_unattached_error(queue);
    }
    if (queue->in_set || !queue->events.empty() || !queue->commands.empty()) {
        return pdFAIL;
    }
    queue->set = queue_set;
    queue->in_set = true;
    return pdPASS;
}
static QueueSetMemberHandle_t xQueueSelectFromSet(QueueSetHandle_t set,
                                                  TickType_t) {
    if (set->ready.empty()) return nullptr;
    set->selected = set->ready.front();
    set->ready.pop_front();
    return set->selected;
}
static BaseType_t xQueueReceive(QueueHandle_t handle, void *out, TickType_t) {
    FakeQueue *queue = static_cast<FakeQueue *>(handle);
    if (queue->in_set) {
        assert(queue->set->selected == queue);
        queue->set->selected = nullptr;
    }
    if (queue->is_command) {
        if (queue->commands.empty()) return pdFALSE;
        *static_cast<coffee_generated_command_t *>(out) =
            queue->commands.front();
        queue->commands.pop_front();
    } else {
        if (queue->events.empty()) return pdFALSE;
        *static_cast<uart_event_t *>(out) = queue->events.front();
        queue->events.pop_front();
    }
    return pdTRUE;
}
static BaseType_t xQueueRemoveFromSet(QueueSetMemberHandle_t member,
                                      QueueSetHandle_t) {
    ++remove_attempts;
    assert(mask_sequence != 0 && flush_sequence > mask_sequence);
    FakeQueue *queue = static_cast<FakeQueue *>(member);
    if (!queue->is_command &&
        (inject_remove_forever || inject_remove_remaining != 0)) {
        if (!inject_remove_forever) --inject_remove_remaining;
        push_member_event(queue, uart_event_t{UART_FRAME_ERR, 0});
    }
    if (!queue->in_set || !queue->events.empty() || !queue->commands.empty()) {
        return pdFAIL;
    }
    queue->in_set = false;
    return pdPASS;
}
static UBaseType_t uxQueueMessagesWaiting(QueueHandle_t handle) {
    for (FakeSet *set : known_sets) {
        if (static_cast<void *>(set) == handle) {
            return static_cast<UBaseType_t>(set->ready.size());
        }
    }
    FakeQueue *queue = static_cast<FakeQueue *>(handle);
    return static_cast<UBaseType_t>(queue->is_command ?
        queue->commands.size() : queue->events.size());
}
static void cancel_queued_generated_command(
    unsigned, const coffee_generated_command_t *) {}

''' + attach + "\n" + drain_detach + "\n" + quiesce + r'''

static void reset_fake(FakeQueue &events, FakeQueue &commands, FakeSet &set) {
    events = {};
    commands = {};
    set = {};
    commands.is_command = true;
    events.set = commands.set = &set;
    events.in_set = false;
    commands.in_set = true;
    known_sets = {&set};
    coffee_uart.events[0] = &events;
    coffee_uart.command_queues[0] = &commands;
    coffee_uart.worker_queue_sets[0] = &set;
    coffee_uart.event_queue_in_set[0] = false;
    coffee_uart.command_queue_in_set[0] = true;
    disable_calls = last_disabled_mask = add_attempts = remove_attempts = 0;
    inject_add_remaining = inject_remove_remaining = 0;
    inject_add_forever = inject_remove_forever = false;
    coffee_uart.driver_installed[0] = false;
    coffee_uart.event_sources_quiesced[0] = false;
    coffee_uart.rx_buffer_discarded[0] = 0;
    flush_calls = operation_sequence = mask_sequence = flush_sequence = 0;
}
int main() {
    FakeQueue events, commands;
    FakeSet set;
    uart_event_t saved[COFFEE_UART_EVENT_QUEUE] = {};
    size_t saved_count = 0;

    reset_fake(events, commands, set);
    inject_add_remaining = 1;
    assert(attach_uart_event_queue(0, saved, COFFEE_UART_EVENT_QUEUE,
                                  &saved_count));
    assert(disable_calls == 1);
    assert(last_disabled_mask == COFFEE_UART_EVENT_INTR_MASK);
    assert(add_attempts == 2 && saved_count == 1);
    assert(saved[0].type == UART_FRAME_ERR);
    assert(coffee_uart.event_queue_in_set[0]);
    push_member_event(&events, saved[0]);
    assert(set.ready.size() == 1);
    assert(xQueueSelectFromSet(&set, 0) == &events);
    uart_event_t replayed = {};
    assert(xQueueReceive(&events, &replayed, 0) == pdTRUE);
    assert(replayed.type == UART_FRAME_ERR);

    reset_fake(events, commands, set);
    inject_add_forever = true;
    saved_count = 0;
    assert(!attach_uart_event_queue(0, saved, COFFEE_UART_EVENT_QUEUE,
                                   &saved_count));
    assert(add_attempts <= COFFEE_UART_EVENT_ATTACH_ATTEMPTS);
    assert(saved_count == COFFEE_UART_EVENT_QUEUE);
    assert(!coffee_uart.event_queue_in_set[0]);

    reset_fake(events, commands, set);
    events.in_set = true;
    coffee_uart.event_queue_in_set[0] = true;
    coffee_uart.driver_installed[0] = true;
    inject_remove_remaining = 1;
    assert(quiesce_and_detach_worker_queue_members(0) == ESP_OK);
    assert(remove_attempts == 3); // event retry, then event+command removal
    assert(mask_sequence < flush_sequence);
    assert(coffee_uart.rx_buffer_discarded[0] == 13);
    assert(coffee_uart.event_sources_quiesced[0]);
    assert(!coffee_uart.event_queue_in_set[0]);
    assert(!coffee_uart.command_queue_in_set[0]);

    reset_fake(events, commands, set);
    events.in_set = true;
    coffee_uart.event_queue_in_set[0] = true;
    coffee_uart.driver_installed[0] = true;
    inject_remove_forever = true;
    assert(quiesce_and_detach_worker_queue_members(0) ==
           ESP_ERR_INVALID_STATE);
    assert(remove_attempts == COFFEE_QUEUE_SET_QUIESCE_ATTEMPTS);
    assert(coffee_uart.event_queue_in_set[0]);
    assert(coffee_uart.event_sources_quiesced[0]);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-uart-set-quiescence-") as directory:
            root = Path(directory)
            caller = root / "queue_quiescence.cpp"
            binary = root / "queue_quiescence"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                str(caller), "-o", str(binary)], text=True,
                capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_machine_event_views_and_timing_scope_preserve_frame_provenance(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("void machine_event_store(")
        end = source.index("\nint adc_value(", start)
        event_code = source[start:end]
        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cstring>
extern "C" void coffee_data_plane_control_owner_wake(void) {}
int s_lock = 0;
coffee_machine_event_ring_t event_ring = {};
coffee_machine_event_ring_t *s_machine_event_ring = &event_ring;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
''' + event_code + r'''
int main() {
    uint8_t original[5] = {0x80, 0, 0x01, 0, 0x01};
    coffee_capture_record_t raw = {};
    raw.direction = COFFEE_DIR_LCC_TO_GICAR;
    raw.length = 64;
    raw.rx_read_us = 250;
    raw.tx_fifo_enqueued_us = 300;
    raw.tx_fifo_enqueued = 64;
    raw.timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE;
    machine_event_push_frame(original, 5, 100, &raw);
    coffee_machine_event_batch_t batch = {};
    assert(coffee_machine_event_ring_read(s_machine_event_ring, 0, 2, &batch));
    assert(batch.count == 1);
    const coffee_machine_event_t &pass = batch.records[0];
    assert(pass.rx_us == 100 && pass.frame_ready_us == 250);
    assert(pass.timing_flags == (COFFEE_TIMING_RX | COFFEE_TIMING_FRAME_READY));
    assert(pass.tx_fifo_enqueued == 0 && pass.tx_fifo_enqueued_us == 0);
    assert(pass.output_length == 5 && memcmp(pass.output, original, 5) == 0);

    coffee_capture_record_t controlled = {};
    controlled.direction = COFFEE_DIR_LCC_TO_GICAR;
    controlled.record_type = 1;
    controlled.length = 5;
    controlled.output_length = 5;
    controlled.rx_read_us = 1000;
    controlled.frame_ready_us = 1200;
    controlled.rule_processed_us = 1250;
    controlled.tx_lock_wait_us = 20;
    controlled.tx_fifo_enqueued_us = 1400;
    controlled.tx_fifo_enqueued = 5;
    controlled.timing_flags = 31;
    memcpy(controlled.output_bytes, original, 5);
    controlled.output_bytes[2] = 0x03;
    machine_event_push_frame(original, 5, 1000, &controlled);
    assert(coffee_machine_event_ring_read(s_machine_event_ring, 1, 2, &batch));
    assert(batch.count == 1);
    const coffee_machine_event_t &applied = batch.records[0];
    assert(applied.original[2] == 0x01 && applied.output[2] == 0x03);
    assert(applied.timing_flags == 31 && applied.tx_fifo_enqueued == 5);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-machine-frame-view-") as directory:
            path = Path(directory) / "machine_frame_view.cpp"
            binary = Path(directory) / "machine_frame_view"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), "-x", "c++", str(path),
                str(CORE_DIR / "transport_core.c"), "-o", str(binary)],
                text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_owner_latch_wakes_on_committed_machine_and_scale_state(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(c_compiler)
        data_plane = read_native_source("data_plane.cpp")
        owner_start = data_plane.index(
            'extern "C" bool coffee_data_plane_control_owner_wake_init(')
        owner_end = data_plane.index(
            '\nextern "C" void coffee_data_plane_startup_confirmed', owner_start)
        owner_api = data_plane[owner_start:owner_end]
        event_start = data_plane.index("void machine_event_store(")
        event_end = data_plane.index("\nvoid machine_event_push_gap(", event_start)
        event_producer = data_plane[event_start:event_end]
        touch_start = data_plane.index(
            "void touch_event_store(const coffee_touch_event_t *event)")
        touch_end = data_plane.index("\nvoid touch_task(", touch_start)
        touch_producer = data_plane[touch_start:touch_end]
        health_start = data_plane.index("void set_shot_store_health(")
        health_end = data_plane.index(
            "\nvoid set_stop_learning_status(", health_start)
        shot_store_health = data_plane[health_start:health_end]

        ble = read_native_source((CORE_DIR / "coffee_ble.c"))
        publish_start = ble.index(
            "static void coffee_ble_publish_scale_snapshot_for_owner(")
        publish_end = ble.index("\nstatic void process_timers(", publish_start)
        scale_publish = ble[publish_start:publish_end]
        process_start = ble.index("static void process_timers(void) {")
        sample_submit = ble.index("submit_scale_frame(&batch[index]", process_start)
        live_publish = ble.index(
            "coffee_ble_publish_scale_snapshot_for_owner(", sample_submit)
        self.assertLess(sample_submit, live_publish,
                        "the wake must follow BLE status publication")
        self.assertLess(scale_publish.index("portEXIT_CRITICAL(&owner_mux)"),
                        scale_publish.index("coffee_data_plane_control_owner_wake_for_scale()"))

        witness = r'''
#include "data_plane.h"
#include "brew_observations.hpp"
#include "coffee_text.h"
#include "bookoo_scale.h"
#include "bookoo_scale_lifecycle.h"
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <pthread.h>
struct HostSemaphore {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool pending;
};
typedef HostSemaphore StaticSemaphore_t;
typedef HostSemaphore *SemaphoreHandle_t;
typedef uint32_t TickType_t;
typedef int BaseType_t;
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
coffee_touch_event_ring_t s_touch_event_ring = {};
static bool verify_touch_commit_before_signal = false;
static uint32_t touch_sequence_seen_at_signal = 0;
static SemaphoreHandle_t host_create_binary(StaticSemaphore_t *storage) {
    assert(storage != nullptr);
    assert(pthread_mutex_init(&storage->mutex, nullptr) == 0);
    assert(pthread_cond_init(&storage->changed, nullptr) == 0);
    storage->pending = false;
    return storage;
}
static BaseType_t host_give(SemaphoreHandle_t semaphore) {
    if (verify_touch_commit_before_signal)
        touch_sequence_seen_at_signal = s_touch_event_ring.next_sequence - 1U;
    pthread_mutex_lock(&semaphore->mutex);
    semaphore->pending = true;
    pthread_cond_signal(&semaphore->changed);
    pthread_mutex_unlock(&semaphore->mutex);
    return pdTRUE;
}
static BaseType_t host_take(SemaphoreHandle_t semaphore, TickType_t timeout) {
    pthread_mutex_lock(&semaphore->mutex);
    int result = 0;
    if (!semaphore->pending && timeout != 0) {
        if (timeout == portMAX_DELAY) {
            while (!semaphore->pending)
                pthread_cond_wait(&semaphore->changed, &semaphore->mutex);
        } else {
            struct timespec deadline;
            clock_gettime(CLOCK_REALTIME, &deadline);
            deadline.tv_nsec += (long)timeout * 1000000L;
            deadline.tv_sec += deadline.tv_nsec / 1000000000L;
            deadline.tv_nsec %= 1000000000L;
            while (!semaphore->pending && result == 0)
                result = pthread_cond_timedwait(&semaphore->changed,
                    &semaphore->mutex, &deadline);
        }
    }
    const bool received = semaphore->pending;
    if (received) semaphore->pending = false;
    pthread_mutex_unlock(&semaphore->mutex);
    return received ? pdTRUE : pdFALSE;
}
#define xSemaphoreCreateBinaryStatic(storage) host_create_binary(storage)
#define xSemaphoreGive(semaphore) host_give(semaphore)
#define xSemaphoreTake(semaphore, timeout) host_take(semaphore, timeout)
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
int s_lock = 0;
int owner_mux = 0;
bool disconnect_pending = false;
coffee_scale_lifecycle_t lifecycle = {};
coffee_scale_live_t live = {};
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
coffee_display_geometry_t s_display_geometry = {};
coffee_machine_event_ring_t event_ring = {};
coffee_machine_event_ring_t *s_machine_event_ring = &event_ring;
StaticSemaphore_t s_control_owner_wakeup_storage = {};
SemaphoreHandle_t s_control_owner_wakeup = nullptr;
uint32_t s_control_owner_wake_reasons = 0;
''' + owner_api + event_producer + touch_producer + shot_store_health + \
    scale_publish + r'''
struct WaitState {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool entered;
    bool returned;
    uint32_t wake_reasons;
};
static void *owner_wait(void *context) {
    WaitState *state = static_cast<WaitState *>(context);
    pthread_mutex_lock(&state->mutex);
    state->entered = true;
    pthread_cond_broadcast(&state->changed);
    pthread_mutex_unlock(&state->mutex);
    state->wake_reasons = coffee_data_plane_control_owner_wait(-1);
    pthread_mutex_lock(&state->mutex);
    state->returned = true;
    pthread_cond_broadcast(&state->changed);
    pthread_mutex_unlock(&state->mutex);
    return nullptr;
}
int main() {
    assert(coffee_data_plane_control_owner_wake_init());
    coffee_touch_event_ring_init(&s_touch_event_ring);
    coffee_machine_event_t event = {};
    event.kind = COFFEE_MACHINE_EVENT_FRAME;
    machine_event_store(&event);
    assert(s_control_owner_wakeup->pending);
    coffee_data_plane_control_owner_wait(0); // early signals coalesce
    assert(!s_control_owner_wakeup->pending);
    coffee_machine_event_batch_t batch = {};
    assert(coffee_machine_event_ring_read(&event_ring, 0, 4, &batch));
    assert(batch.count == 1 && batch.newest_sequence == 1);
    event.rx_us = 2;
    machine_event_store(&event);
    event.rx_us = 3;
    machine_event_store(&event);
    s_control_owner_wake_reasons |= COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING;
    coffee_data_plane_control_owner_wake(); // coalesces with ring notification
    assert(s_control_owner_wakeup->pending);
    const uint32_t flow_wake = coffee_data_plane_control_owner_wait(0);
    assert(flow_wake == (COFFEE_CONTROL_OWNER_WAKE_CONTROL |
                         COFFEE_CONTROL_OWNER_WAKE_FLOW_LEARNING));
    assert(s_control_owner_wake_reasons == 0);
    assert(coffee_machine_event_ring_read(&event_ring, 1, 4, &batch));
    assert(batch.count == 2 && batch.newest_sequence == 3);

    WaitState wait_state = {};
    pthread_mutex_init(&wait_state.mutex, nullptr);
    pthread_cond_init(&wait_state.changed, nullptr);
    pthread_t waiter;
    assert(pthread_create(&waiter, nullptr, owner_wait, &wait_state) == 0);
    pthread_mutex_lock(&wait_state.mutex);
    while (!wait_state.entered)
        pthread_cond_wait(&wait_state.changed, &wait_state.mutex);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += 20000000L;
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
    const int early = pthread_cond_timedwait(&wait_state.changed,
        &wait_state.mutex, &deadline);
    assert(early == ETIMEDOUT && !wait_state.returned);
    pthread_mutex_unlock(&wait_state.mutex);
    event.rx_us = 3;
    machine_event_store(&event);
    assert(pthread_join(waiter, nullptr) == 0 && wait_state.returned);
    assert(wait_state.wake_reasons == COFFEE_CONTROL_OWNER_WAKE_CONTROL);
    assert(coffee_machine_event_ring_read(&event_ring, 3, 4, &batch));
    assert(batch.count == 1 && batch.records[0].sequence == 4);

    WaitState touch_wait_state = {};
    pthread_mutex_init(&touch_wait_state.mutex, nullptr);
    pthread_cond_init(&touch_wait_state.changed, nullptr);
    pthread_t touch_waiter;
    assert(pthread_create(&touch_waiter, nullptr, owner_wait,
                          &touch_wait_state) == 0);
    pthread_mutex_lock(&touch_wait_state.mutex);
    while (!touch_wait_state.entered)
        pthread_cond_wait(&touch_wait_state.changed,
                          &touch_wait_state.mutex);
    pthread_mutex_unlock(&touch_wait_state.mutex);
    coffee_touch_event_t touch = {};
    touch.at_us = 1;
    verify_touch_commit_before_signal = true;
    touch_event_store(&touch);
    verify_touch_commit_before_signal = false;
    assert(touch_sequence_seen_at_signal == 1);
    assert(pthread_join(touch_waiter, nullptr) == 0 &&
           touch_wait_state.returned);
    assert(touch_wait_state.wake_reasons == COFFEE_CONTROL_OWNER_WAKE_UI);

    coffee_data_plane_control_owner_wait(0);
    verify_touch_commit_before_signal = true;
    for (uint8_t index = 0; index < 20; ++index) {
        touch.at_us = index + 1;
        touch_event_store(&touch);
    }
    verify_touch_commit_before_signal = false;
    assert(touch_sequence_seen_at_signal == 21);
    assert(s_control_owner_wakeup->pending);
    assert(coffee_data_plane_control_owner_wait(0) ==
           COFFEE_CONTROL_OWNER_WAKE_UI);
    coffee_touch_event_batch_t touch_batch = {};
    assert(coffee_touch_event_ring_read(&s_touch_event_ring, 0, 16,
                                        &touch_batch));
    assert(touch_batch.count == 16 && touch_batch.newest_sequence == 21);
    assert(!s_control_owner_wakeup->pending);
    assert(coffee_touch_event_ring_read(&s_touch_event_ring,
        touch_batch.events[15].sequence, 16, &touch_batch));
    assert(touch_batch.count == 5 && touch_batch.newest_sequence == 21);

    s_status.shot_store_state = 0;
    set_shot_store_health(2, "storage retrying");
    assert(coffee_data_plane_control_owner_wait(0) ==
           COFFEE_CONTROL_OWNER_WAKE_UI);
    set_shot_store_health(2, "same readiness state");
    assert(!s_control_owner_wakeup->pending);
    set_shot_store_health(1, nullptr);
    assert(coffee_data_plane_control_owner_wait(0) ==
           COFFEE_CONTROL_OWNER_WAKE_UI);

    coffee_scale_live_init(&live);
    coffee_scale_live_connect(&live, 7);
    lifecycle.state = COFFEE_SCALE_READY;
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_MACHINE;
    coffee_scale_snapshot_t observed = {};
    coffee_scale_snapshot_t processed = {};
    processed.valid = true;
    processed.generation = 7;
    processed.sequence = 19;
    processed.received_us = 100;
    processed.decoded.weight_cg = 1234;
    coffee_data_plane_control_owner_wake_for_scale(); // queue edge before status publish
    coffee_data_plane_control_owner_wait(0); // owner can consume it early
    coffee_scale_live_snapshot(&live, true, &observed);
    assert(!observed.valid);
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &observed);
    assert(s_control_owner_wakeup->pending); // post-commit edge remains latched
    coffee_data_plane_control_owner_wait(0);
    coffee_scale_live_snapshot(&live, true, &observed);
    assert(observed.valid && observed.sequence == 19 &&
           observed.decoded.weight_cg == 1234);
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &observed);
    assert(!s_control_owner_wakeup->pending); // unchanged active sample
    processed.sequence = 20;
    processed.received_us = 200;
    processed.decoded.weight_cg = 1300;
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &observed);
    assert(s_control_owner_wakeup->pending); // changed active sample
    coffee_data_plane_control_owner_wait(0);
    coffee_scale_live_snapshot(&live, true, &observed);
    assert(observed.valid && observed.sequence == 20 &&
           observed.decoded.weight_cg == 1300);
    processed.valid = false;
    processed.invalid_frames = 1;
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &observed);
    assert(s_control_owner_wakeup->pending); // active sample invalidated
    coffee_data_plane_control_owner_wait(0);
    coffee_scale_live_snapshot(&live, true, &observed);
    assert(!observed.valid);
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &observed);
    assert(!s_control_owner_wakeup->pending); // unchanged invalid state
    s_status.shot_live.phase = COFFEE_SHOT_LIVE_IDLE;
    processed.valid = true;
    processed.sequence = 21;
    processed.received_us = 300;
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &observed);
    assert(!s_control_owner_wakeup->pending); // idle scale sample is irrelevant
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-control-owner-wake-") as directory:
            path = Path(directory) / "owner_wake.cpp"
            binary = Path(directory) / "owner_wake"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-pthread", "-I", str(CORE_DIR), "-x", "c++",
                str(path), str(CORE_DIR / "transport_core.c"),
                str(CORE_DIR / "bookoo_scale.c"), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

            c_witness = r'''
#include "bookoo_scale.h"
#include "bookoo_scale_lifecycle.h"
#include "data_plane.h"
static int owner_mux;
static coffee_scale_lifecycle_t lifecycle;
static bool disconnect_pending;
static coffee_scale_live_t live;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
void coffee_data_plane_control_owner_wake_for_scale(void) {}
''' + scale_publish + r'''
void compile_scale_publish_helper(void) {
    coffee_scale_snapshot_t processed = {0};
    coffee_scale_snapshot_t snapshot = {0};
    coffee_ble_publish_scale_snapshot_for_owner(&processed, &snapshot);
}
'''
            c_path = Path(directory) / "scale_publish.c"
            c_object = Path(directory) / "scale_publish.o"
            c_path.write_text(c_witness, encoding="utf-8")
            c_built = subprocess.run([c_compiler, "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), "-c", str(c_path),
                "-o", str(c_object)], text=True, capture_output=True,
                check=False)
            self.assertEqual(c_built.returncode, 0, c_built.stderr)

    def test_control_owner_wait_binding_releases_gil_around_native_wait(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index("static mp_obj_t coffee_uart_control_owner_wait(")
        end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_1("
            "coffee_uart_control_owner_wait_obj", start)
        binding = source[start:end]
        wake_start = source.index(
            "static mp_obj_t coffee_uart_asyncio_wake_main_task(void) {")
        wake_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_0(\n"
            "    coffee_uart_asyncio_wake_main_task_obj", wake_start)
        wake_binding = source[wake_start:wake_end]
        self.assertIn("MP_ROM_PTR(&coffee_uart_control_owner_wake_obj)", source)
        self.assertIn("MP_ROM_PTR(&coffee_uart_control_owner_wait_obj)", source)
        self.assertIn("MP_ROM_PTR(&coffee_uart_asyncio_wake_main_task_obj)", source)
        self.assertLess(binding.index("MP_THREAD_GIL_EXIT()"),
                        binding.index("coffee_data_plane_control_owner_wait("))
        self.assertLess(binding.index("coffee_data_plane_control_owner_wait("),
                        binding.index("MP_THREAD_GIL_ENTER()"))
        witness = r'''
#include <cassert>
#include <cstdint>
typedef intptr_t mp_int_t;
typedef intptr_t mp_obj_t;
typedef uint32_t mp_uint_t;
static const mp_obj_t mp_const_none = 0;
static int gil_exits = 0;
static int gil_enters = 0;
static int call_order = 0;
static int32_t waited_ms = -2;
static uint32_t wait_result = 0;
static int main_wake_calls = 0;
static mp_uint_t control_integer(mp_obj_t value, mp_int_t minimum, mp_int_t maximum,
                                 const char *) {
    assert(minimum == 0 && maximum == INT32_MAX);
    return static_cast<mp_uint_t>(value);
}
static mp_obj_t mp_obj_new_int_from_uint(mp_uint_t value) {
    return static_cast<mp_obj_t>(value);
}
static void mp_hal_wake_main_task() { ++main_wake_calls; }
static uint32_t coffee_data_plane_control_owner_wait(int32_t timeout_ms) {
    assert(gil_exits == gil_enters + 1);
    waited_ms = timeout_ms;
    call_order = call_order * 10 + 2;
    return wait_result;
}
#define MP_THREAD_GIL_EXIT() do { ++gil_exits; call_order = call_order * 10 + 1; } while (0)
#define MP_THREAD_GIL_ENTER() do { ++gil_enters; call_order = call_order * 10 + 3; } while (0)
''' + binding + wake_binding + r'''
int main() {
    assert(coffee_uart_control_owner_wait(static_cast<mp_obj_t>(120000)) == 0);
    assert(waited_ms == 120000 && call_order == 123);
    call_order = 0;
    wait_result = 5;
    assert(coffee_uart_control_owner_wait(mp_const_none) == 5);
    assert(waited_ms == -1 && call_order == 123);
    assert(gil_exits == 2 && gil_enters == 2);
    assert(coffee_uart_asyncio_wake_main_task() == mp_const_none);
    assert(main_wake_calls == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-control-owner-gil-") as directory:
            path = Path(directory) / "owner_wait.cpp"
            binary = Path(directory) / "owner_wait"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-x", "c++", str(path), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                capture_output=True, check=False, timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_uart_snapshot_adapter_publishes_native_cleaning_flush_status(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index(
            "static void coffee_uart_store_cleaning_flush_status(")
        end = source.index("\nstatic mp_obj_t coffee_uart_snapshot(", start)
        adapter = source[start:end]
        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cstdint>
typedef uintptr_t mp_obj_t;
typedef uint32_t qstr;
#define MP_QSTR_cleaning_flush_count 1U
#define MP_QSTR_cleaning_flush_count_uncertain 2U
struct MockObject { uint8_t type; uint32_t value; };
static MockObject objects[8] = {};
static mp_obj_t next_object = 0;
static mp_obj_t stored_count = 0;
static mp_obj_t stored_uncertain = 0;
static mp_obj_t make_object(uint8_t type, uint32_t value) {
    const mp_obj_t id = ++next_object;
    objects[id] = {type, value};
    return id;
}
static mp_obj_t mp_obj_new_int_from_uint(uint32_t value) {
    return make_object(1, value);
}
static mp_obj_t mp_obj_new_bool(bool value) {
    return make_object(2, value ? 1U : 0U);
}
static void dict_store(mp_obj_t dict, qstr key, mp_obj_t value) {
    assert(dict == 77);
    if (key == MP_QSTR_cleaning_flush_count) stored_count = value;
    else if (key == MP_QSTR_cleaning_flush_count_uncertain)
        stored_uncertain = value;
    else assert(false);
}
''' + adapter + r'''
int main() {
    coffee_machine_snapshot_t snapshot = {};
    snapshot.cleaning_flush_count = 12;
    snapshot.cleaning_flush_count_uncertain = 1;
    coffee_uart_store_cleaning_flush_status(77, &snapshot);
    assert(objects[stored_count].type == 1 && objects[stored_count].value == 12);
    assert(objects[stored_uncertain].type == 2 &&
           objects[stored_uncertain].value == 1);
    snapshot.cleaning_flush_count = 0;
    snapshot.cleaning_flush_count_uncertain = 0;
    coffee_uart_store_cleaning_flush_status(77, &snapshot);
    assert(objects[stored_count].value == 0 &&
           objects[stored_uncertain].value == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-cleaning-snapshot-adapter-") as directory:
            path = Path(directory) / "snapshot_adapter.cpp"
            binary = Path(directory) / "snapshot_adapter"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True,
                                   capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_cleaning_flush_snapshot_changes_trigger_display_refresh(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("int16_t display_temperature_tenths(")
        end = source.index("\nvoid publish_selected_recipe(", start)
        changed_code = source[start:end]
        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cmath>
#include <climits>
#include <cstring>
constexpr int16_t kNoGraphPoint = INT16_MIN;
''' + changed_code + r'''
int main() {
    coffee_machine_snapshot_t before = {};
    coffee_machine_snapshot_t after = before;
    assert(!display_snapshot_changed(before, after));

    after.cleaning_flush_count = 1;
    assert(display_snapshot_changed(before, after));
    after = before;
    after.cleaning_flush_count_uncertain = 1;
    assert(display_snapshot_changed(before, after));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-cleaning-display-refresh-") as directory:
            path = Path(directory) / "refresh.cpp"
            binary = Path(directory) / "refresh"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True,
                                   capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_heater_percent_uses_five_seconds_without_erasing_graph_history(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("struct TemperatureDisplayProfile {")
        end = source.index("\nbool parse_gicar(", start)
        witness = telemetry_test_prelude(source) + source[start:end] + r'''
int main() {
    TelemetryState state = {};
    coffee_shot_live_summary_t timer_live = {};
    timer_live.start_monotonic_us = 5000000;
    state.native_shot_start_us = 5000000;
    state.native_shot_stop_us = 6000000;
    assert(telemetry_machine_stop_observed(&state, &timer_live));
    state.native_shot_start_us = 0;
    state.native_shot_stop_us = 0;
    state.last_frame_us = 6000000;
    state.brew_active = 0;
    state.sensor_c = 100.0f;
    state.brew_input.sensor_rx_us = 6000000;
    heater_add(&state, 1000000, true);
    heater_add(&state, 2000000, false);

    // Include a request exactly five seconds old.
    publish_telemetry(&state, 6000000);
    assert(s_snapshot.heater_percent == 50 && s_snapshot.heater_samples == 2);
    assert(s_snapshot.graph_count == 1 && s_snapshot.heater_graph_percent[0] == 50);
    assert(state.brew_input.sensor_temperature_c == 100.0f);
    assert(state.brew_input.sensor_rx_us == 6000000 &&
           state.brew_input.timer_known);

    // One microsecond later, the old ON request no longer dilutes the OFF request.
    publish_telemetry(&state, 6000001);
    assert(s_snapshot.heater_percent == 0 && s_snapshot.heater_samples == 1);

    // Expired input becomes unknown; previously recorded graph points remain.
    publish_telemetry(&state, 7000001);
    assert(s_snapshot.heater_percent == -1 && s_snapshot.heater_samples == 0);
    assert(s_snapshot.graph_count == 2);
    assert(s_snapshot.heater_graph_percent[0] == 50);
    assert(s_snapshot.heater_graph_percent[1] == kNoGraphPoint);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-heater-window-") as directory:
            path = Path(directory) / "heater_window.cpp"
            binary = Path(directory) / "heater_window"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    str(CORE_DIR / "shot_recorder.cpp"),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_temperature_and_heater_history_stay_aligned_across_rollover_and_gaps(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        state_start = source.index("struct TelemetryState {")
        state_end = source.index("\n};", state_start) + len("\n};")
        graph_start = source.index("\nvoid graph_reset(TelemetryState *state) {")
        graph_end = source.index("\n__attribute__((noinline))", graph_start)
        stop_helper_start = source.index(
            "static bool telemetry_machine_stop_observed(")
        stop_helper_end = source.index(
            "\nstatic void __attribute__((unused)) flow_debug_snapshot_fill(",
            stop_helper_start)
        history_code = (source[state_start:state_end] +
            source[graph_start:graph_end] +
            "\n" + source[stop_helper_start:stop_helper_end])
        witness = telemetry_test_prelude(
            source, cleaning=False, observation_owner=True) + history_code + '''
int main() {
    TelemetryState timer_probe = {};
    coffee_shot_live_summary_t timer_live = {};
    timer_live.start_monotonic_us = 5000000;
    timer_probe.native_shot_start_us = 5000000;
    timer_probe.native_shot_stop_us = 6000000;
    assert(telemetry_machine_stop_observed(&timer_probe, &timer_live));
    TelemetryState state;
    for (int i = 0; i < 65; ++i)
        graph_add(&state, 900 + i, i, (i + 1) * 1000000ULL);
    assert(state.graph_count == 60);
    assert(state.graph[0] == 905 && state.heater_graph[0] == 5);
    assert(state.graph[59] == 964 && state.heater_graph[59] == 64);
    assert(state.graph_epoch == 1 && state.graph_sequence == 65);
    assert(state.graph_timestamps_us[0] == 6000000 &&
           state.graph_timestamps_us[59] == 65000000 &&
           state.graph_at_us == 65000000);
    graph_add(&state, INT16_MIN, INT16_MIN, 66000000);
    assert(state.graph[59] == INT16_MIN && state.heater_graph[59] == INT16_MIN);
    assert(state.graph[58] == 964 && state.heater_graph[58] == 64);
    assert(state.graph_sequence == 66 && state.graph_at_us == 66000000);
    graph_reset(&state);
    assert(state.graph_epoch == 2 && state.graph_count == 0 &&
           state.graph_sequence == 66 && state.graph_at_us == 0);
    graph_add(&state, 920, 50, 67000000);
    assert(state.graph_epoch == 2 && state.graph_sequence == 67 &&
           state.graph_timestamps_us[0] == 67000000);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-history-") as directory:
            path = Path(directory) / "history.cpp"
            binary = Path(directory) / "history"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Werror",
                                    "-I", str(CORE_DIR), str(path),
                                    str(CORE_DIR / "shot_recorder.cpp"),
                                    "-o", str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_machine_snapshot_reports_lcc_pump_exit_source_to_workspace(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = (CORE_DIR / "coffee_uart_data_api.inc.h").read_text(
            encoding="utf-8")
        helper_start = source.index(
            "static void coffee_uart_store_cleaning_flush_status(")
        snapshot_start = source.index("static mp_obj_t coffee_uart_snapshot(void)")
        snapshot_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_snapshot_obj",
            snapshot_start)
        region = source[helper_start:snapshot_end]
        qstrs = sorted(set(re.findall(r"MP_QSTR_([A-Za-z0-9_]+)", region)))
        qstr_definitions = chr(10).join(
            "#define MP_QSTR_%s %d" % (name, index + 1)
            for index, name in enumerate(qstrs))
        witness = r'''
#include "data_plane.h"
#include "coffee_text.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uintptr_t mp_obj_t;
struct FakeValue {
    uint8_t kind;
    char text[96];
    int keys[128];
    mp_obj_t values[128];
    size_t count;
};
enum { FAKE_NONE, FAKE_DICT, FAKE_INT, FAKE_BOOL, FAKE_FLOAT, FAKE_STRING,
       FAKE_LIST };
static FakeValue pool[256];
static size_t pool_count;
static FakeValue none_value = {};
static coffee_machine_snapshot_t snapshot_fixture = {};
#define mp_const_none ((mp_obj_t)(uintptr_t)&none_value)
#define MP_ERROR_TEXT(text) (text)
static int mp_type_RuntimeError;
static void mp_raise_msg(int *type, const char *message) {
    (void)type;
    (void)message;
    assert(0);
}
static FakeValue *make(uint8_t kind) {
    assert(pool_count < sizeof(pool) / sizeof(pool[0]));
    FakeValue *value = &pool[pool_count++];
    *value = {};
    value->kind = kind;
    return value;
}
static mp_obj_t object(FakeValue *value) {
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static FakeValue *value(mp_obj_t object_value) {
    return reinterpret_cast<FakeValue *>(static_cast<uintptr_t>(object_value));
}
static mp_obj_t mp_obj_new_dict(size_t) { return object(make(FAKE_DICT)); }
static mp_obj_t mp_obj_new_list(size_t, mp_obj_t *) {
    return object(make(FAKE_LIST));
}
static void mp_obj_list_append(mp_obj_t list, mp_obj_t item) {
    FakeValue *target = value(list);
    assert(target->kind == FAKE_LIST && target->count < 128);
    target->values[target->count++] = item;
}
static mp_obj_t mp_obj_new_int_from_uint(uint32_t number) {
    FakeValue *item = make(FAKE_INT);
    snprintf(item->text, sizeof(item->text), "%u", number);
    return object(item);
}
static mp_obj_t mp_obj_new_int_from_ull(uint64_t number) {
    FakeValue *item = make(FAKE_INT);
    snprintf(item->text, sizeof(item->text), "%llu",
             static_cast<unsigned long long>(number));
    return object(item);
}
static mp_obj_t mp_obj_new_int(int32_t number) {
    FakeValue *item = make(FAKE_INT);
    snprintf(item->text, sizeof(item->text), "%d", number);
    return object(item);
}
static mp_obj_t mp_obj_new_bool(bool boolean) {
    FakeValue *item = make(FAKE_BOOL);
    item->text[0] = boolean ? '1' : '0';
    item->text[1] = '\0';
    return object(item);
}
static mp_obj_t mp_obj_new_float(float real) {
    FakeValue *item = make(FAKE_FLOAT);
    snprintf(item->text, sizeof(item->text), "%f", real);
    return object(item);
}
static mp_obj_t mp_obj_new_str(const char *text, size_t length) {
    FakeValue *item = make(FAKE_STRING);
    const size_t copied = length < sizeof(item->text) - 1 ?
        length : sizeof(item->text) - 1;
    memcpy(item->text, text, copied);
    item->text[copied] = '\0';
    return object(item);
}
static void dict_store(mp_obj_t dictionary, int key, mp_obj_t stored) {
    FakeValue *dict = value(dictionary);
    assert(dict->kind == FAKE_DICT && dict->count < 128);
    dict->keys[dict->count] = key;
    dict->values[dict->count++] = stored;
}
extern "C" bool coffee_data_plane_snapshot(coffee_machine_snapshot_t *output) {
    *output = snapshot_fixture;
    return true;
}
''' + qstr_definitions + chr(10) + region + r'''
static FakeValue *field(mp_obj_t dictionary, int key) {
    FakeValue *dict = value(dictionary);
    for (size_t index = 0; index < dict->count; ++index)
        if (dict->keys[index] == key) return value(dict->values[index]);
    return nullptr;
}
int main() {
    snapshot_fixture.steam_mode = 1;
    snapshot_fixture.steam_mode_known = 1;
    snapshot_fixture.steam_mode_source =
        COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT;
    FakeValue *source = field(coffee_uart_snapshot(),
        MP_QSTR_steam_mode_source);
    assert(source != nullptr && source->kind == FAKE_STRING);
    assert(strcmp(source->text,
        "inferred_lcc_control_b_0x10_pump_exit") == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-steam-source-api-") as directory:
            path = Path(directory) / "snapshot.cpp"
            executable = Path(directory) / "snapshot"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Wno-missing-field-initializers", "-Werror", "-I",
                str(CORE_DIR), str(path), "-o",
                str(executable)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_capture_log_timestamp_names_are_accepted_by_the_catalog_filter(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("bool is_capture_log_name(")
        end = source.index("\nbool safe_log_name(", start)
        predicate = source[start:end]
        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cstring>
''' + predicate + r'''
int main() {
    assert(is_capture_log_name("capture-20261014T100000Z.jsonl"));
    assert(!is_capture_log_name("capture-20261014A100000Z.jsonl"));
    assert(!is_capture_log_name("capture-20261014T100000Z/other.jsonl"));
    assert(!is_capture_log_name("capture-20261014T100000Z.txt"));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-capture-name-") as directory:
            path = Path(directory) / "capture_name.cpp"
            executable = Path(directory) / "capture_name"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), str(path), "-o",
                str(executable)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_log_pages_do_not_consume_the_storage_task_stack(self):
        source = read_native_source("data_plane.cpp")
        self.assertNotIn("s_log_read_buffer", source)
        self.assertIn("heap_caps_malloc(\n            read_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)",
                      source)
        self.assertIn("fread(payload, 1, read_capacity, file)", source)
        self.assertNotIn("uint8_t bytes[COFFEE_LOG_PAGE_MAX]", source)

    def test_storage_mount_failure_is_reported_then_retry_makes_storage_ready(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")

        def production_function(signature, next_signature):
            start = source.index(signature)
            end = len(source)
            if next_signature and next_signature in source[start:]:
                end = source.index(next_signature, start)
            opening = source.index("{", start)
            depth = 0
            for position in range(opening, end):
                if source[position] == "{":
                    depth += 1
                elif source[position] == "}":
                    depth -= 1
                    if depth == 0:
                        return source[start:position + 1]
            raise AssertionError("production function is unterminated: " + signature)

        mount = production_function("bool mount_storage() {", "\nbool is_log_file(")
        initialize = production_function(
            "bool initialize_storage(bool startup_attempt) {", None)
        stage_error = production_function(
            "void storage_stage_error(", "\nstruct StorageFailureContext")
        status_error = production_function(
            "void status_error(", "\nstruct StorageFailureContext")
        status = production_function(
            'extern "C" bool coffee_data_plane_status(',
            '\nextern "C" __attribute__((noinline)) bool')
        witness = r'''
#include "data_plane.h"
#include "coffee_text.h"
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <sys/stat.h>

typedef int esp_err_t;
typedef int spi_host_device_t;
typedef void *QueueHandle_t;
struct sdmmc_host_t { int slot; int max_freq_khz; };
struct spi_bus_config_t {
    int miso_io_num, mosi_io_num, sclk_io_num, quadwp_io_num, quadhd_io_num;
    int max_transfer_sz, flags;
};
struct sdspi_device_config_t { int host_id, gpio_cs; };
struct esp_vfs_fat_mount_config_t {
    bool format_if_mount_failed;
    int max_files;
    int allocation_unit_size;
};
struct sdmmc_card_t { int unused; };

#define ESP_OK 0
#define ESP_FAIL 5
#define ESP_ERR_INVALID_STATE 6
#define GPIO_NUM_NC -1
#define GPIO_NUM_4 4
#define SPI_DMA_CH_AUTO 1
#define SPICOMMON_BUSFLAG_MASTER 1
#define SPICOMMON_BUSFLAG_SCLK 2
#define SPICOMMON_BUSFLAG_MISO 4
#define SPICOMMON_BUSFLAG_MOSI 8
#define SDSPI_HOST_DEFAULT() (sdmmc_host_t{1, 0})
#define SDSPI_DEVICE_CONFIG_DEFAULT() (sdspi_device_config_t{})
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))

static int s_lock;
static int s_mount_attempts;
static int s_spi_attempts;
static sdmmc_card_t s_card;
static sdmmc_card_t *s_sd_card;
coffee_data_plane_status_t s_status = {};
coffee_brew_request_snapshot_t s_native_request_snapshot = {};
QueueHandle_t s_shot_event_queue = nullptr;
QueueHandle_t s_resource_ready_queue = nullptr;
QueueHandle_t s_telemetry_queue = nullptr;
uint32_t s_shot_event_queue_high_water;
uint32_t s_shot_events_dropped;
uint32_t s_shot_admission_dropped;
uint32_t s_shot_loss_generation;
uint32_t s_storage_errors;
uint32_t s_telemetry_high_water;
uint32_t s_telemetry_dropped;
int32_t s_scale_input_depth, s_pressure_input_depth;
uint32_t s_scale_input_high_water, s_scale_input_dropped;
uint32_t s_pressure_input_high_water, s_pressure_input_dropped;
bool s_touch_task_ready;
coffee_touch_event_ring_t s_touch_event_ring = {};
uint8_t s_storage_state;
char s_storage_error[64] = "starting";
uint64_t s_total_log_bytes;
uint32_t s_file_count, s_pruned_files;
uint64_t s_last_uart_activity_us;
uint8_t s_display_ui_available;
uint64_t s_display_ui_last_publish_us;
bool s_storage_probe_completed;
bool s_have_ota_record;
constexpr char kLogDirectory[] = "/sd/coffee-logs";
constexpr uint64_t kMaxLogBytes = 1000000ULL;
static const uint32_t kCaptureQueueDepth = 8U;

uint64_t now_us() { return 1000000ULL; }
bool display_ui_stale_at(bool, uint64_t, uint64_t) { return false; }
uint32_t uxQueueMessagesWaiting(QueueHandle_t) { return 0; }
void coffee_uart_storage_queue_snapshot(uint32_t *depth, uint32_t *high_water,
                                        uint32_t *dropped) {
    *depth = *high_water = *dropped = 0;
}
const char *esp_err_to_name(esp_err_t result) {
    return result == ESP_FAIL ? "ESP_FAIL" : "ESP_OK";
}
esp_err_t spi_bus_initialize(spi_host_device_t, spi_bus_config_t *, int) {
    ++s_spi_attempts;
    return ESP_OK;
}
esp_err_t esp_vfs_fat_sdspi_mount(const char *, sdmmc_host_t *,
        sdspi_device_config_t *, esp_vfs_fat_mount_config_t *,
        sdmmc_card_t **card) {
    ++s_mount_attempts;
    if (s_mount_attempts == 1) return ESP_FAIL;
    *card = &s_card;
    return ESP_OK;
}
esp_err_t esp_vfs_fat_info(const char *, uint64_t *total, uint64_t *free_bytes) {
    *total = 32000000ULL;
    *free_bytes = 16000000ULL;
    return ESP_OK;
}
esp_err_t sdmmc_get_status(sdmmc_card_t *) { return ESP_OK; }
void release_storage_mount() { assert(false); }
extern "C" int mkdir(const char *, mode_t) { return 0; }
void coffee_startup_diagnostics_checkpoint(const char *, const char *,
                                           const char *, const char *) {}
coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics() {
    return COFFEE_USB_OTA_POC_LOOKUP_ABSENT;
}
void load_ota_record() {}
void refresh_catalog() {}
bool remove_oldest_log_file() { return false; }
bool open_current_log() { return true; }
bool initialize_shot_store(bool) {
    return true;
}
''' + status_error + stage_error + mount + initialize + status + r'''
int main() {
    assert(!initialize_storage(false));
    assert(s_mount_attempts == 1 && s_spi_attempts == 1);
    assert(s_storage_probe_completed);
    coffee_data_plane_status_t failed = {};
    assert(coffee_data_plane_status(&failed));
    assert(failed.storage_state == 2);
    assert(strstr(failed.storage_error, "mount op=ESP_FAIL") != nullptr);

    assert(initialize_storage(false));
    assert(s_mount_attempts == 2 && s_spi_attempts == 2);
    assert(s_sd_card == &s_card);
    coffee_data_plane_status_t recovered = {};
    assert(coffee_data_plane_status(&recovered));
    assert(recovered.storage_state == 1 && recovered.storage_error[0] == 0);
    assert(mount_storage());
    assert(s_mount_attempts == 2 && s_spi_attempts == 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-storage-mount-retry-") as directory:
            path = Path(directory) / "mount_retry.cpp"
            executable = Path(directory) / "mount_retry"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Wno-missing-field-initializers", "-Werror", "-I",
                str(CORE_DIR), str(path), "-o", str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_capture_jsonl_reuses_serial_storage_owner_scratch(self):
        source = read_native_source("data_plane.cpp")
        write_start = source.index("void write_record(")
        write_end = source.index("\nbool initialize_shot_store(", write_start)
        write_code = source[write_start:write_end]
        backup_start = source.index("bool backup_running_main(")
        backup_end = source.index("\nbool confirm_running_image(", backup_start)
        backup_code = source[backup_start:backup_end]
        backup_copy_start = source.index("bool copy_active_main_to_backup(")
        backup_copy_end = source.index("\nvoid make_ota_path", backup_copy_start)
        backup_copy_code = source[backup_copy_start:backup_copy_end]
        dispatch_start = source.index("void process_ota_nonconfirm_command(")
        dispatch_prefix = source[max(0, dispatch_start - 200):dispatch_start]
        dispatch_end = source.index("\n// Keep the router thin", dispatch_start)
        dispatch_code = source[dispatch_start:dispatch_end]
        capture_batch_start = source.index("uint8_t storage_task_capture_batch(")
        capture_batch_end = source.index(
            "\n__attribute__((noinline))\nuint8_t storage_task_shot_batch(",
            capture_batch_start)
        capture_batch = source[capture_batch_start:capture_batch_end]
        loop_start = source.index("void storage_task_loop(")
        loop_prefix = source[max(0, loop_start - 160):loop_start]
        loop_end = source.index("\nvoid storage_task(", loop_start)
        loop_code = source[loop_start:loop_end]
        task_start = source.index("void storage_task(void *)")
        task_end = source.index("\nvoid machine_event_store(", task_start)
        task_code = source[task_start:task_end]

        self.assertIn("constexpr size_t kStorageIoBufferBytes = 2048;", source)
        self.assertIn("constexpr size_t kCaptureJsonLineBufferBytes = 1536;",
                      source)
        self.assertIn("static_assert(kCaptureJsonLineBufferBytes <= kStorageIoBufferBytes",
                      source)
        self.assertIn("char *line = reinterpret_cast<char *>(s_storage_io_buffer);",
                      write_code)
        self.assertIn(
            "encode_record(record, line, kCaptureJsonLineBufferBytes)",
            write_code)
        self.assertNotIn("char line[1536]", write_code)
        self.assertIn("copy_active_main_to_backup(", backup_code)
        self.assertIn("esp_partition_read(running, offset, buffer, length)",
                      backup_copy_code)
        self.assertIn(
            "heap_caps_malloc(\n        kOtaDmaBufferBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA |",
            backup_copy_code)
        self.assertIn(
            "heap_caps_malloc(\n            COFFEE_NETWORK_BLOCK_BYTES,\n            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)",
            backup_copy_code)
        self.assertIn("mbedtls_sha256_update(&hash, buffer, length)",
                      backup_copy_code)
        self.assertNotIn("hash_file(", backup_copy_code)
        self.assertIn("backup_running_main(command, &record, error)",
                      dispatch_code)
        self.assertIn("__attribute__((noinline))", dispatch_prefix)
        self.assertIn("__attribute__((noinline))", loop_prefix)
        self.assertIn("coffee_capture_record_t record = {};", capture_batch)
        self.assertIn("write_record(record);", capture_batch)
        self.assertIn("storage_task_capture_batch(mounted)", loop_code)
        self.assertIn("process_ota_command(s_storage_ota_command, mounted);",
                      loop_code)
        self.assertLess(loop_code.index("storage_task_capture_batch(mounted)"),
                        loop_code.index("process_ota_command(s_storage_ota_command, mounted);"))
        self.assertIn("storage_task_loop(mounted, retry_at, flush_deadline);",
                      task_code)

    def test_shot_event_query_lifetimes_stay_serial_and_use_query_scratch(self):
        source = read_native_source("data_plane.cpp")
        batch_start = source.index("uint8_t storage_task_shot_batch(")
        batch_end = source.index(
            "\n__attribute__((noinline))\nbool storage_task_log_batch(",
            batch_start)
        batch = source[batch_start:batch_end]
        event_start = source.index("uint8_t storage_task_shot_event_batch(")
        event_end = source.index(
            "\n__attribute__((noinline))\nbool storage_task_shot_loss_batch(",
            event_start)
        events = source[event_start:event_end]
        loss_start = source.index("bool storage_task_shot_loss_batch(")
        loss_end = source.index(
            "\n__attribute__((noinline))\nbool storage_task_shot_query_batch(",
            loss_start)
        loss = source[loss_start:loss_end]
        query_start = source.index("bool storage_task_shot_query_batch(")
        query_end = source.index("\nvoid storage_task_loop(", query_start)
        query = source[query_start:query_end]
        event_handler_start = source.index("bool process_shot_store_event(")
        event_handler = source[event_handler_start - 40:
                               source.index(
                                   "\n__attribute__((noinline))\nbool process_shot_loss_latch(",
                                   event_handler_start)]
        loss_handler_start = source.index("bool process_shot_loss_latch(")
        loss_handler = source[loss_handler_start - 40:
                              source.index(
                                  "\n__attribute__((noinline))\nvoid process_shot_request(",
                                  loss_handler_start)]
        request_start = source.index("void process_shot_request(")
        request_end = source.index("\nvoid complete_log_request(", request_start)
        request = source[request_start - 40:request_end]
        submit_start = source.index(
            'extern "C" uint32_t coffee_data_plane_shot_submit(')
        submit_end = source.index(
            'extern "C" bool coffee_data_plane_stop_learning_status(',
            submit_start)
        submit = source[submit_start:submit_end]

        self.assertIn("storage_task_shot_event_batch(mounted)", batch)
        self.assertIn("storage_task_shot_loss_batch(mounted)", batch)
        self.assertIn("storage_task_shot_query_batch(mounted)", batch)
        self.assertLess(batch.index("storage_task_shot_event_batch(mounted)"),
                        batch.index("storage_task_shot_loss_batch(mounted)"))
        self.assertLess(batch.index("storage_task_shot_loss_batch(mounted)"),
                        batch.index("storage_task_shot_query_batch(mounted)"))
        self.assertIn("coffee_shot_event_t event = {};", events)
        self.assertNotIn("coffee_shot_request_t", events)
        self.assertIn("process_shot_store_event(event)", events)
        self.assertIn("__attribute__((noinline))", event_handler)
        self.assertIn("coffee_shot_event_t &event", event_handler)
        self.assertNotIn("coffee_shot_event_t event = queued_event", event_handler)
        self.assertNotIn("coffee_shot_request_t", loss)
        self.assertIn("process_shot_loss_latch()", loss)
        self.assertIn("__attribute__((noinline))", loss_handler)
        self.assertIn("coffee_shot_request_t shot_request = {};", query)
        self.assertNotIn("coffee_shot_event_t", query)
        self.assertIn("process_shot_request(shot_request)", query)
        self.assertIn("__attribute__((noinline))", request)
        self.assertIn("coffee_shot_recipe_t *selected = &s_shot_query_result->recipe;",
                      request)
        self.assertNotIn("coffee_shot_recipe_t selected = {}", request)
        self.assertIn("case COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE:", submit)
        self.assertIn("job_kind = kJobShot;", submit)
        self.assertIn("case COFFEE_SHOT_REQUEST_SHOT_STATISTICS_PAGE:", request)
        self.assertIn("coffee_shot_store_shot_statistics_page(&s_shot_store,",
                      request)
        self.assertIn("&s_shot_query_result->shot_statistics_page", request)
        self.assertIn("coffee_shot_json_shot_statistics_page(&page,", request)
        binding = read_native_source((CORE_DIR / "coffee_uart.c"))
        self.assertIn("MP_QSTR_shot_statistics_page", binding)

    def test_python_bindings_use_per_call_scratch_with_exception_cleanup(self):
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        log_start = source.index("static mp_obj_t coffee_uart_log_files(void)")
        log_end = source.index("\nstatic MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_log_files_obj",
                                log_start)
        log_files = source[log_start:log_end]
        recipe_start = source.index("static mp_obj_t coffee_uart_recipe_selected(void)")
        recipe_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_recipe_selected_obj",
            recipe_start)
        recipe = source[recipe_start:recipe_end]
        poll_start = source.index("static mp_obj_t coffee_uart_control_poll(")
        poll_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_control_poll_obj",
            poll_start)
        poll = source[poll_start:poll_end]
        poll_native_start = source.index(
            "static coffee_uart_control_native_error_t "
            "coffee_uart_control_poll_native(")
        poll_native_end = source.index(
            "\nbool coffee_uart_control_auto_stop_cancel(", poll_native_start)
        poll_native = source[poll_native_start:poll_native_end]
        scratch_start = source.index(
            "static void *coffee_uart_binding_scratch_alloc(")
        scratch_end = source.index(
            "\nstatic mp_obj_t coffee_uart_log_files(", scratch_start)
        scratch_allocator = source[scratch_start:scratch_end]

        self.assertNotIn("coffee_log_file_t files[", log_files)
        self.assertIn("coffee_uart_binding_scratch_alloc(", log_files)
        self.assertIn("nlr_push(&nlr)", log_files)
        self.assertIn("heap_caps_free(files)", log_files)
        self.assertIn("nlr_jump(exception)", log_files)

        self.assertNotIn("coffee_shot_recipe_t recipe =", recipe)
        self.assertNotIn("char json[768]", recipe)
        self.assertIn("coffee_uart_binding_scratch_alloc(scratch_bytes)", recipe)
        self.assertIn("mp_obj_new_str(json, length)", recipe)
        self.assertIn("nlr_push(&nlr)", recipe)
        self.assertIn("heap_caps_free(scratch)", recipe)
        self.assertIn("nlr_jump(exception)", recipe)

        self.assertNotIn("coffee_control_poll_t poll =", poll)
        self.assertIn("coffee_uart_binding_scratch_alloc(sizeof(*poll))", poll)
        self.assertLess(poll.index("coffee_uart_binding_scratch_alloc(sizeof(*poll))"),
                        poll.index("coffee_uart_control_poll_native("))
        self.assertLess(poll.index("coffee_uart_control_poll_native("),
                        poll.index("nlr_push(&nlr)"))
        self.assertIn("nlr_jump(exception)", poll)
        self.assertIn("heap_caps_free(poll)", poll)
        self.assertLess(poll_native.index("xSemaphoreTake(coffee_uart.control_lock"),
                        poll_native.index("coffee_control_poll("))
        self.assertLess(poll_native.index("coffee_control_poll("),
                        poll_native.rindex("xSemaphoreGive(coffee_uart.control_lock)"))
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", scratch_allocator)
        self.assertIn("MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT", scratch_allocator)

    def test_ota_storage_stack_uses_owner_scratch_and_reports_headroom(self):
        source = read_native_source("data_plane.cpp")
        header = (CORE_DIR / "data_plane.h").read_text(encoding="utf-8")
        native = read_native_source((CORE_DIR / "coffee_uart.c"))
        hash_start = source.index("bool hash_file(")
        hash_end = source.index("\nbool sync_file(", hash_start)
        hash_code = source[hash_start:hash_end]
        backup_start = source.index("bool backup_running_main(")
        backup_end = source.index("\nbool confirm_running_image(", backup_start)
        backup_code = source[backup_start:backup_end]
        backup_copy_start = source.index("bool copy_active_main_to_backup(")
        backup_copy_end = source.index("\nvoid make_ota_path", backup_copy_start)
        backup_copy_code = source[backup_copy_start:backup_copy_end]
        loop_start = source.index("void storage_task_loop(")
        loop_end = source.index("\nvoid storage_task(", loop_start)
        loop_code = source[loop_start:loop_end]
        task_start = source.index("void storage_task(void *)")
        task_end = source.index("\nvoid machine_event_store(", task_start)
        task_code = source[task_start:task_end]

        self.assertIn("constexpr uint32_t kStorageTaskStackBytes = 8192;", source)
        self.assertIn("constexpr uint32_t kStorageTaskStackReserveBytes = 2048;", source)
        self.assertIn("OtaCommand s_storage_ota_command = {};", source)
        self.assertIn("uint8_t s_storage_io_buffer[kStorageIoBufferBytes] = {};", source)
        self.assertIn("heap_caps_malloc(", hash_code)
        self.assertIn("heap_caps_free(buffer)", hash_code)
        self.assertNotIn("uint8_t buffer[2048]", hash_code)
        self.assertIn("copy_active_main_to_backup(", backup_code)
        self.assertIn("esp_partition_read(running, offset, buffer, length)",
                      backup_copy_code)
        self.assertIn("mbedtls_sha256_update(&hash, buffer, length)",
                      backup_copy_code)
        self.assertNotIn("uint8_t buffer[2048]", backup_copy_code)
        self.assertIn("xQueueReceive(s_ota_queue, &s_storage_ota_command, 0)",
                      loop_code)
        self.assertNotIn("OtaCommand ota_command", loop_code)
        self.assertIn("vTaskDelay(1);", hash_code)
        self.assertIn("vTaskDelay(1);", backup_copy_code)
        self.assertIn("storage_sample_stack();", hash_code)
        self.assertIn("storage_sample_stack();", backup_copy_code)
        self.assertIn("uxTaskGetStackHighWaterMark(nullptr)", source)
        self.assertIn("char storage_operation[32];", header)
        self.assertIn("uint32_t storage_stack_min_free_bytes;", header)
        self.assertIn("MP_QSTR_storage_operation", native)
        self.assertIn("STORE_INT(storage_stack_min_free_bytes,", native)
        self.assertIn("if (changed && report_transition)", source)

    def test_confirmation_route_does_not_retain_nonconfirm_dispatcher(self):
        source = read_native_source("data_plane.cpp")
        confirm_start = source.index("void process_ota_confirm_command(")
        confirm_end = source.index("\n__attribute__((noinline))\nvoid process_ota_nonconfirm_command(",
                                  confirm_start)
        confirm = source[confirm_start:confirm_end]
        nonconfirm_start = source.index("void process_ota_nonconfirm_command(")
        nonconfirm_end = source.index("\n// Keep the router thin", nonconfirm_start)
        nonconfirm = source[nonconfirm_start:nonconfirm_end]
        router_start = source.index("void process_ota_command(")
        router_end = source.index("\n// Keep steady-state queue", router_start)
        router = source[router_start:router_end]

        for start, code in ((confirm_start, confirm),
                            (nonconfirm_start, nonconfirm),
                            (router_start, router)):
            self.assertIn("__attribute__((noinline))",
                          source[max(0, start - 100):start])
        self.assertIn("confirm_running_image(command, command.job_id);", confirm)
        self.assertIn('storage_set_operation("ota-confirm", false);', confirm)
        self.assertNotIn("confirm_running_image", nonconfirm)
        self.assertIn("process_ota_stream(command, mounted);", nonconfirm)
        self.assertIn("process_ota_candidate_restore(command, mounted);", nonconfirm)
        self.assertIn("backup_running_main(command, &record, error)", nonconfirm)
        self.assertIn("process_ota_confirm_command(command);", router)
        self.assertIn("process_ota_nonconfirm_command(command, mounted);", router)
        self.assertNotIn("backup_running_main", router)
        self.assertNotIn("process_ota_stream", router)

    def test_storage_scratch_helpers_preserve_queue_order_before_ota(self):
        source = read_native_source("data_plane.cpp")
        loop_start = source.index("void storage_task_loop(")
        loop_end = source.index("\nvoid storage_task(", loop_start)
        loop = source[loop_start:loop_end]
        shot_start = source.index("uint8_t storage_task_shot_batch(")
        shot_end = source.index("\n__attribute__((noinline))\nbool storage_task_log_batch(",
                                shot_start)
        shot_batch = source[shot_start:shot_end]
        event_start = source.index("uint8_t storage_task_shot_event_batch(")
        event_end = source.index(
            "\n__attribute__((noinline))\nbool storage_task_shot_loss_batch(",
            event_start)
        event_batch = source[event_start:event_end]
        loss_start = source.index("bool storage_task_shot_loss_batch(")
        loss_end = source.index(
            "\n__attribute__((noinline))\nbool storage_task_shot_query_batch(",
            loss_start)
        loss_batch = source[loss_start:loss_end]
        query_start = source.index("bool storage_task_shot_query_batch(")
        query_end = source.index("\n__attribute__((noinline))\nuint8_t storage_task_shot_batch(",
                                query_start)
        query_batch = source[query_start:query_end]
        log_start = source.index("bool storage_task_log_batch(")
        log_end = source.index("\n// Keep steady-state queue scratch", log_start)
        log_batch = source[log_start:log_end]

        calls = ("storage_task_capture_batch(mounted)",
                 "storage_task_shot_batch(mounted)",
                 "storage_task_log_batch(mounted)",
                 "xQueueReceive(s_ota_queue, &s_storage_ota_command, 0)")
        self.assertEqual(sorted(loop.index(call) for call in calls),
                         [loop.index(call) for call in calls])
        self.assertNotIn("coffee_capture_record_t record", loop)
        self.assertNotIn("coffee_shot_event_t event", loop)
        self.assertNotIn("coffee_shot_request_t shot_request", loop)
        self.assertNotIn("LogRequest request", loop)
        shot_order = ("storage_task_shot_event_batch(mounted)",
                      "storage_task_shot_loss_batch(mounted)",
                      "storage_task_shot_query_batch(mounted)")
        self.assertEqual(sorted(shot_batch.index(call) for call in shot_order),
                         [shot_batch.index(call) for call in shot_order])
        self.assertIn("coffee_shot_event_t event = {};", event_batch)
        self.assertNotIn("coffee_shot_request_t", event_batch)
        self.assertIn("process_shot_store_event(event)", event_batch)
        self.assertIn("process_shot_loss_latch()", loss_batch)
        self.assertIn("coffee_shot_request_t shot_request = {};", query_batch)
        self.assertNotIn("coffee_shot_event_t", query_batch)
        self.assertIn("process_shot_request(shot_request)", query_batch)
        self.assertIn("complete_log_request(request)", log_batch)
        self.assertIn("set_job(request.job_id, 3, \"storage is unavailable\")",
                      log_batch)

    def test_ota_candidate_restore_uses_read_only_native_storage_job(self):
        source = read_native_source("data_plane.cpp")
        header = (CORE_DIR / "data_plane.h").read_text(encoding="utf-8")
        binding = read_native_source((CORE_DIR / "coffee_uart.c"))
        cmake = (CORE_DIR / "micropython.cmake").read_text(encoding="utf-8")
        start = source.index("void process_ota_candidate_restore(")
        end = source.index(
            "\n__attribute__((noinline))\nvoid process_ota_confirm_command(", start)
        restore = source[start:end]
        api_start = source.index(
            'extern "C" uint32_t coffee_data_plane_ota_candidate_restore(')
        api_end = source.index(
            '\nextern "C" uint32_t coffee_data_plane_ota_upload_stream(',
            api_start)
        restore_api = source[api_start:api_end]
        dispatch_start = source.index("void process_ota_nonconfirm_command(")
        dispatch_end = source.index("\n// Keep the router thin", dispatch_start)
        dispatch = source[dispatch_start:dispatch_end]
        failure_start = source.index("void candidate_restore_failed(")
        failure_end = source.index("\nvoid process_ota_candidate_restore(", failure_start)
        failure = source[failure_start:failure_end]

        self.assertIn("coffee_data_plane_ota_candidate_restore", header)
        self.assertIn("kOtaCommandCandidateRestore", restore_api)
        self.assertIn("process_ota_candidate_restore(command, mounted)", dispatch)
        self.assertIn("stat(candidate_path", restore)
        self.assertIn("stat(partial_path", restore)
        self.assertIn('"partial_after_reset"', restore)
        self.assertIn('"candidate_missing"', restore)
        self.assertIn("hash_file(candidate_path", restore)
        self.assertIn("ota_file_release_id(candidate_path", restore)
        self.assertIn("s_ota_upload.state = kOtaStaged", restore)
        self.assertNotIn("set_ota_state(", restore + failure)
        for writing_call in ("fopen(", "rename(", "remove(", "mkdir("):
            self.assertNotIn(writing_call, restore)
        self.assertIn("ota_candidate_restore", binding)
        self.assertIn('"ota_candidate_restore"', binding)
        self.assertIn("ota_image_identity.c", cmake)

    def test_ota_image_identity_c_api_links_from_native_cpp_owner(self):
        c_compiler = shutil.which("cc") or shutil.which("clang")
        cpp_compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(c_compiler)
        self.assertIsNotNone(cpp_compiler)
        with tempfile.TemporaryDirectory(prefix="coffee-ota-c-link-") as directory:
            root = Path(directory)
            caller = root / "caller.cpp"
            caller.write_text(
                '#include "ota_image_identity.h"\n'
                'int main() { char release_id[65]; '
                'return coffee_ota_find_release_id(nullptr, nullptr, 0, '
                'release_id) ? 1 : 0; }\n',
                encoding="utf-8")
            object_file = root / "ota_image_identity.o"
            built_c = subprocess.run([
                c_compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), "-c",
                str(CORE_DIR / "ota_image_identity.c"), "-o", str(object_file)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built_c.returncode, 0, built_c.stderr)
            binary = root / "identity-link"
            linked = subprocess.run([
                cpp_compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller), str(object_file),
                "-o", str(binary)], text=True, capture_output=True, check=False)
            self.assertEqual(linked.returncode, 0, linked.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False, timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_control_worker_stack_margin_and_borrowed_frame_event_are_observable(self):
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        transport = (CORE_DIR / "transport_core.c").read_text(encoding="utf-8")
        tx_start = source.index("typedef struct {\n    unsigned direction;\n    unsigned tx_port;")
        tx_end = source.index("} coffee_tx_context_t;", tx_start)
        tx_context = source[tx_start:tx_end]
        frame_start = source.index("static coffee_forward_result_t forward_control_frame(")
        frame_end = source.index("\nstatic bool forward_read_chunk(", frame_start)
        frame = source[frame_start:frame_end]
        lock_start = source.index("static bool lock_target_port(")
        lock_end = source.index("\nstatic void unlock_target_port(", lock_start)
        lock = source[lock_start:lock_end]
        finish_start = source.index("static void finish_target_write(")
        finish_end = source.index("\nstatic coffee_forward_result_t forward_target_chunk(",
                                  finish_start)
        finish = source[finish_start:finish_end]
        sample_start = source.index("static void sample_worker_stack(")
        sample_end = source.index("\nstatic void native_worker(", sample_start)
        sample = source[sample_start:sample_end]
        status_start = source.index("static mp_obj_t coffee_uart_status_dict(")
        status_end = source.index("\nstatic mp_obj_t coffee_uart_status(", status_start)
        status = source[status_start:status_end]
        serialized_start = transport.index(
            "coffee_forward_result_t coffee_forward_serialized_chunk(")
        serialized_end = transport.index("\nvoid coffee_lifecycle_init(", serialized_start)
        serialized = transport[serialized_start:serialized_end]
        worker_start = source.index("static void native_worker(void *arg) {")
        worker_end = source.index("\nstatic int parse_and_validate_start(", worker_start)
        worker = source[worker_start:worker_end]
        reset_start = source.index("static void reset_run_counters(")
        reset_end = source.index("\nstatic bool ensure_supervisor_primitives(", reset_start)
        reset = source[reset_start:reset_end]

        self.assertIn("#define COFFEE_WORKER_STACK_BYTES 5120", source)
        self.assertIn("uint32_t worker_stack_min_free_bytes[COFFEE_TRANSPORT_PORTS]",
                      source)
        self.assertIn("coffee_control_event_t *control_event;", tx_context)
        self.assertNotIn("coffee_control_event_t control_event;", tx_context)
        self.assertIn(".has_control_event = true", frame)
        self.assertIn(".control_event = event", frame)
        self.assertNotIn(".control_event = *event", frame)
        self.assertIn("coffee_forward_serialized_chunk(", frame)
        self.assertIn("coffee_forward_chunk(", serialized)
        self.assertIn("finish(context", serialized)
        self.assertIn("unlock(context)", serialized)
        self.assertLess(serialized.index("coffee_forward_chunk("),
                        serialized.index("finish(context"))
        self.assertIn("if (tx->has_control_event)", lock)
        self.assertIn("coffee_control_authorize_event(", lock)
        self.assertIn("if (tx->has_control_event)", finish)
        self.assertIn("record_control_capture(tx->control_event", finish)
        self.assertIn("uxTaskGetStackHighWaterMark(NULL)", sample)
        self.assertNotIn("mark_worker_fault", sample)
        self.assertIn("worker_stack_min_free_bytes[i] = UINT32_MAX", reset)
        self.assertIn("sample_worker_stack(direction);", worker)
        self.assertIn("MP_QSTR_worker_stack_min_free_bytes", status)

    def test_native_ui_primitive_validation_enforces_complete_bounded_frames(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("bool display_ui_text_valid(")
        end = source.index("constexpr uint8_t kTaskGraphTemperature", start)
        validation_helpers = source[start:end]
        start = source.index("uint32_t display_ui_graph_u32_arg(")
        end = source.index("\nint display_ui_graph_temperature_y(", start)
        graph_validation_helpers = source[start:end]
        start = source.index("bool display_ui_command_valid(")
        end = source.index("\ncoffee_display_timing::Snapshot display_timing_snapshot(", start)
        command_validator = source[start:end]
        start = source.index(
            'extern "C" bool coffee_data_plane_display_ui_validate(')
        end = source.index(
            '\nextern "C" bool coffee_data_plane_display_ui_submit(', start)
        validation_entry = source[start:end]
        witness = r'''
#include "data_plane.h"
#include "display_model.h"
#include <cassert>
#include <cstring>
static bool s_display_ui_storage_available = true;
static int s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static coffee_display_geometry_t s_display_geometry = {0, 240, 320, 1};
''' + validation_helpers + "\n" + graph_validation_helpers + "\n" + \
command_validator + "\n" + validation_entry + r'''
static void set_graph_u32(coffee_display_ui_command_t *command,
                          size_t first, uint32_t value) {
    uint16_t low = static_cast<uint16_t>(value);
    uint16_t high = static_cast<uint16_t>(value >> 16);
    std::memcpy(&command->args[first], &low, sizeof(low));
    std::memcpy(&command->args[first + 1], &high, sizeof(high));
}
int main() {
    coffee_display_ui_command_t frame[COFFEE_DISPLAY_UI_MAX_COMMANDS + 1] = {};
    frame[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    frame[0].color = 0xffff;
    frame[1].opcode = COFFEE_DISPLAY_UI_TEXT;
    frame[1].args[0] = 239;
    frame[1].args[1] = 319;
    std::memcpy(frame[1].payload.text, "ok", 3);
    assert(coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    assert(!coffee_data_plane_display_ui_validate(frame + 1, 1, nullptr));
    frame[1].args[0] = 240;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    frame[1].args[0] = 239;
    frame[1].args[1] = 320;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    frame[1].args[1] = 319;
    frame[1].payload.text[0] = 1;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));

    frame[1] = {};
    frame[1].opcode = COFFEE_DISPLAY_UI_TEXT;
    frame[1].args[0] = 319;
    frame[1].args[1] = 239;
    std::memcpy(frame[1].payload.text, "landscape", 10);
    s_display_geometry = {1, 320, 240, 2};
    assert(coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    assert(!coffee_data_plane_display_ui_validate_for_geometry(
        frame, 2, nullptr, 1));
    frame[1].args[0] = 320;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    frame[1].args[0] = 319;
    frame[1].args[1] = 240;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    s_display_geometry = {0, 240, 320, 1};

    frame[1] = {};
    frame[1].opcode = COFFEE_DISPLAY_UI_ARC;
    frame[1].args[0] = 10; frame[1].args[1] = 10;
    frame[1].args[2] = 33; frame[1].args[3] = 4;
    frame[1].args[4] = 0; frame[1].args[5] = 90;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    frame[1].args[2] = 32;
    frame[1].args[5] = 361;
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));

    for (size_t i = 1; i < COFFEE_DISPLAY_UI_MAX_COMMANDS + 1; ++i)
        frame[i].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    assert(coffee_data_plane_display_ui_validate(
        frame, COFFEE_DISPLAY_UI_MAX_COMMANDS, nullptr));
    assert(!coffee_data_plane_display_ui_validate(
        frame, COFFEE_DISPLAY_UI_MAX_COMMANDS + 1, nullptr));

    coffee_display_ui_graph_t graph = {};
    frame[1] = {};
    frame[1].opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    frame[1].args[0] = 0;
    frame[1].args[1] = -32768;
    set_graph_u32(&frame[1], 2, 40000);
    assert(!coffee_data_plane_display_ui_validate(frame, 2, nullptr));
    assert(coffee_data_plane_display_ui_validate(frame, 2, &graph));
    set_graph_u32(&frame[1], 2, 99);
    assert(!coffee_data_plane_display_ui_validate(frame, 2, &graph));
    set_graph_u32(&frame[1], 2, 100);
    frame[2] = frame[1];
    assert(!coffee_data_plane_display_ui_validate(frame, 3, &graph));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-ui-native-") as directory:
            path = Path(directory) / "display_ui.cpp"
            binary = Path(directory) / "display_ui"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_ui_buffers_allocate_once_from_psram_and_fail_closed(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("bool display_ui_storage_initialize()")
        end = source.index("\n}  // namespace", start)
        initializer = source[start:end]
        start = source.index('extern "C" bool coffee_data_plane_start(void)')
        end = source.index(
            '\nextern "C" void coffee_data_plane_set_identity(', start)
        startup = source[start:end]
        header = (CORE_DIR / "data_plane.h").read_text(encoding="utf-8")
        binding = read_native_source((CORE_DIR / "coffee_uart.c"))
        parser_start = binding.index("static int coffee_display_ui_parse_begin(")
        parser_end = binding.index(
            "\nstatic void coffee_display_ui_parse_end(", parser_start)
        parser = binding[parser_start:parser_end]

        self.assertIn("display_ui_storage_initialize();", startup)
        self.assertNotIn("if (!display_ui_storage_initialize())", startup)
        self.assertIn("display_ui_storage_available", header)
        self.assertIn("STORE_INT(display_ui_storage_available,", binding)
        self.assertIn("coffee_data_plane_display_ui_parser_buffer()", parser)
        self.assertIn("coffee_data_plane_display_ui_graph_parser_buffer()", parser)
        self.assertIn("if (parse_buffer == NULL || graph_buffer == NULL) return -2;",
                      parser)
        self.assertEqual(initializer.count("heap_caps_calloc("), 1)
        publish_start = binding.index("static mp_obj_t coffee_uart_display_ui_publish(")
        publish_end = binding.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_display_ui_publish_obj",
            publish_start)
        self.assertIn("if (parsed < 0) return mp_const_false;",
                      binding[publish_start:publish_end])
        capture_mutex_create = startup.index("xSemaphoreCreateMutex()")
        storage_init = startup.index("display_ui_storage_initialize();")
        self.assertGreater(storage_init, capture_mutex_create)

        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cstdlib>
typedef int portMUX_TYPE;
static portMUX_TYPE s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static const uint32_t MALLOC_CAP_SPIRAM = 0x1U;
static const uint32_t MALLOC_CAP_8BIT = 0x2U;
static coffee_data_plane_status_t s_status = {};
static coffee_display_ui_command_t *s_display_ui_storage = nullptr;
static coffee_display_ui_command_t *s_display_ui_parse_buffer = nullptr;
static coffee_display_ui_command_t *s_display_ui_commands[2] = {};
static coffee_display_ui_graph_t *s_display_ui_graph_storage = nullptr;
static coffee_display_ui_graph_t *s_display_ui_graph_parse_buffer = nullptr;
static coffee_display_ui_graph_t *s_display_ui_graph_commands[2] = {};
static bool s_display_ui_storage_attempted = false;
static bool s_display_ui_storage_available = false;
static bool fail_allocation = true;
static size_t allocation_calls = 0;
static size_t requested_count = 0;
static size_t requested_size = 0;
static uint32_t requested_caps = 0;
static void *heap_caps_calloc(size_t count, size_t size, uint32_t caps) {
    ++allocation_calls;
    requested_count = count;
    requested_size = size;
    requested_caps = caps;
    return fail_allocation ? nullptr : std::calloc(count, size);
}
''' + initializer + r'''
int main() {
    assert(sizeof(coffee_display_ui_command_t) == 46);
    static_assert(sizeof(coffee_display_ui_graph_t) ==
        COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES +
            5U * COFFEE_DISPLAY_UI_GRAPH_BINS,
        "host graph layout matches the production traces");
    assert(!display_ui_storage_initialize());
    assert(allocation_calls == 1);
    assert(requested_count == 1U);
    assert(requested_size == 3U * COFFEE_DISPLAY_UI_MAX_COMMANDS *
        sizeof(coffee_display_ui_command_t) + 3U * sizeof(coffee_display_ui_graph_t));
    assert(requested_size == 46212U);
    static_assert(COFFEE_DISPLAY_UI_MAX_COMMANDS *
        sizeof(coffee_display_ui_command_t) <= 16U * 1024U,
        "mailbox commands remain within the original 16 KiB budget");
    assert(requested_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(s_display_ui_storage == nullptr);
    assert(s_display_ui_parse_buffer == nullptr);
    assert(s_display_ui_commands[0] == nullptr && s_display_ui_commands[1] == nullptr);
    assert(s_display_ui_graph_storage == nullptr);
    assert(s_display_ui_graph_parse_buffer == nullptr);
    assert(s_display_ui_graph_commands[0] == nullptr &&
           s_display_ui_graph_commands[1] == nullptr);
    assert(s_status.display_ui_storage_available == 0);
    assert(s_status.display_ui_errors == 1);
    assert(!display_ui_storage_initialize());
    assert(allocation_calls == 1); // Never retries through default/internal malloc.

    s_display_ui_storage_attempted = false;
    s_status = {};
    fail_allocation = false;
    allocation_calls = 0;
    assert(display_ui_storage_initialize());
    assert(allocation_calls == 1);
    assert(s_display_ui_storage_available);
    assert(s_status.display_ui_storage_available == 1);
    assert(s_display_ui_parse_buffer == s_display_ui_storage);
    assert(s_display_ui_commands[0] ==
        s_display_ui_storage + COFFEE_DISPLAY_UI_MAX_COMMANDS);
    assert(s_display_ui_commands[1] ==
        s_display_ui_storage + 2U * COFFEE_DISPLAY_UI_MAX_COMMANDS);
    assert(s_display_ui_graph_storage == reinterpret_cast<
        coffee_display_ui_graph_t *>(reinterpret_cast<uint8_t *>(
            s_display_ui_storage) + 3U * COFFEE_DISPLAY_UI_MAX_COMMANDS *
            sizeof(coffee_display_ui_command_t)));
    assert(s_display_ui_graph_parse_buffer == s_display_ui_graph_storage);
    assert(s_display_ui_graph_commands[0] == s_display_ui_graph_storage + 1);
    assert(s_display_ui_graph_commands[1] == s_display_ui_graph_storage + 2);
    assert(display_ui_storage_initialize());
    assert(allocation_calls == 1); // One lifetime allocation.
    std::free(s_display_ui_storage);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-ui-psram-") as directory:
            path = Path(directory) / "psram.cpp"
            binary = Path(directory) / "psram"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_data_plane_start_failure_reports_stage_and_internal_heap(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        helper_start = source.index("struct InternalHeapSample {")
        helper_end = source.index(
            "\nQueueHandle_t create_telemetry_queue(", helper_start)
        heap_helpers = source[helper_start:helper_end]
        record_start = source.index(
            "void record_data_plane_start_allocation_failure(")
        record_end = source.index("\nvoid status_error(", record_start)
        helpers = heap_helpers + "\n" + source[record_start:record_end]
        getter_start = source.index(
            'extern "C" void coffee_data_plane_start_error(')
        getter_end = source.index(
            '\nextern "C" bool coffee_data_plane_display_ui_wake(', getter_start)
        getter = source[getter_start:getter_end]
        startup_start = source.index(
            'extern "C" bool coffee_data_plane_start(void)')
        startup_end = source.index(
            '\nextern "C" void coffee_data_plane_set_identity(', startup_start)
        startup = source[startup_start:startup_end]
        header = (CORE_DIR / "data_plane.h").read_text(encoding="utf-8")
        binding = read_native_source((CORE_DIR / "coffee_uart.c"))
        raise_start = binding.index(
            "static void coffee_uart_raise_data_plane_start_error(void)")
        raise_end = binding.index("\nstatic mp_obj_t coffee_uart_start(",
                                 raise_start)
        raise_helper = binding[raise_start:raise_end]
        transport = (ROOT / "firmware/native_transport_profile.py").read_text(
            encoding="utf-8")
        main = (ROOT / "firmware/main.py").read_text(encoding="utf-8")

        for stage in ("display capture mutex", "telemetry queue",
                      "storage log queue", "OTA queue", "storage task",
                      "telemetry task", "display task"):
            self.assertIn(stage, startup)
        self.assertIn("record_data_plane_start_allocation_failure(", startup)
        self.assertIn("coffee_data_plane_start_error(detail, sizeof(detail));",
                      raise_helper)
        self.assertIn('mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s"), detail);',
                      raise_helper)
        self.assertIn("coffee_data_plane_start_error(char *buffer, size_t capacity);",
                      header)
        self.assertIn('raise NativeTransportError("native_data_start_failed", str(exc))',
                      transport)
        self.assertIn('boot_log("main:fatal", message=str(exc)[:120])', main)

        witness = r'''
#include "data_plane.h"
#include "brew_observations.hpp"
#include "coffee_text.h"
#include <cassert>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
typedef int portMUX_TYPE;
static portMUX_TYPE s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static const uint32_t MALLOC_CAP_INTERNAL = 0x1U;
static const uint32_t MALLOC_CAP_8BIT = 0x2U;
static uint32_t heap_free_now = 0;
static uint32_t heap_largest_now = 0;
static uint32_t heap_caps_get_free_size(uint32_t caps) {
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return heap_free_now;
}
static uint32_t heap_caps_get_largest_free_block(uint32_t caps) {
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return heap_largest_now;
}
static char s_data_plane_start_error[144] = {};
static void coffee_startup_diagnostics_fail(const char *, const char *,
                                            const char *) {}
struct mp_obj_type_t {};
static const mp_obj_type_t mp_type_OSError = {};
static char s_raised_message[144] = {};
#define MP_ERROR_TEXT(message) message
static void mp_raise_msg(const mp_obj_type_t *, const char *message) {
    std::snprintf(s_raised_message, sizeof(s_raised_message), "%s", message);
}
static void mp_raise_msg_varg(const mp_obj_type_t *, const char *format, ...) {
    va_list args;
    va_start(args, format);
    std::vsnprintf(s_raised_message, sizeof(s_raised_message), format, args);
    va_end(args);
}
''' + helpers + '\n' + getter + r'''
''' + raise_helper + r'''
int main() {
    heap_free_now = 51300U;
    heap_largest_now = 28672U;
    const InternalHeapSample before = internal_heap_sample();
    heap_free_now = 47000U;
    heap_largest_now = 24576U;
    const InternalHeapSample after = internal_heap_sample();
    record_data_plane_start_allocation_failure("telemetry PSRAM buffer", before, after);
    char message[144] = {};
    coffee_data_plane_start_error(message, sizeof(message));
    assert(std::strlen(message) <= 120U);
    assert(std::strstr(message, "telemetry PSRAM buffer") != nullptr);
    assert(std::strstr(message, "internal free 51300->47000") != nullptr);
    assert(std::strstr(message, "largest 28672->24576") != nullptr);
    coffee_uart_raise_data_plane_start_error();
    assert(std::strcmp(s_raised_message, message) == 0);
    char short_message[8] = {};
    coffee_data_plane_start_error(short_message, sizeof(short_message));
    assert(short_message[sizeof(short_message) - 1] == '\0');
    record_data_plane_start_allocation_failure("telemetry static queue", before, after);
    coffee_data_plane_start_error(message, sizeof(message));
    assert(std::strlen(message) <= 120U);
    assert(std::strstr(message, "telemetry static queue") != nullptr);
    s_data_plane_start_error[0] = '\0';
    coffee_uart_raise_data_plane_start_error();
    assert(std::strcmp(s_raised_message,
        "native data-plane worker allocation failed") == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-data-plane-start-") as directory:
            path = Path(directory) / "start_failure.cpp"
            binary = Path(directory) / "start_failure"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_telemetry_queue_uses_psram_items_with_static_internal_control(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        helper_start = source.index("QueueHandle_t create_telemetry_queue(")
        helper_end = source.index(
            "\nQueueHandle_t create_shot_event_queue(", helper_start)
        input_start = source.index("enum TelemetryInputKind : uint8_t {")
        input_end = source.index("\nQueueHandle_t s_telemetry_queue",
                                 input_start)
        helpers = source[input_start:input_end] + source[helper_start:helper_end]
        startup_start = source.index(
            'extern "C" bool coffee_data_plane_start(void)')
        startup_end = source.index(
            '\nextern "C" void coffee_data_plane_set_identity(', startup_start)
        startup = source[startup_start:startup_end]

        self.assertIn("DRAM_ATTR StaticQueue_t s_telemetry_queue_control = {};",
                      source)
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", helpers)
        self.assertIn("telemetry = create_telemetry_queue(&telemetry_failure_stage);",
                      startup)
        self.assertIn("if (telemetry != nullptr) delete_telemetry_queue(telemetry);",
                      startup)
        self.assertNotIn("xQueueCreate(kCaptureQueueDepth", startup)
        self.assertIn("xQueueSend(s_telemetry_queue, &input, 0)", source)
        self.assertIn("constexpr size_t kCaptureQueueDepth = 128;", source)

        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
typedef void *QueueHandle_t;
typedef struct { uint32_t marker; } StaticQueue_t;
static const size_t kCaptureQueueDepth = 128;
static const uint32_t MALLOC_CAP_SPIRAM = 0x1U;
static const uint32_t MALLOC_CAP_8BIT = 0x2U;
static StaticQueue_t s_telemetry_queue_control = {};
static uint8_t *s_telemetry_queue_storage = nullptr;
static int s_fake_queue = 0;
static bool fail_psram = false;
static bool fail_static_queue = false;
static size_t allocation_calls = 0;
static size_t free_calls = 0;
static size_t static_queue_calls = 0;
static size_t last_allocation_bytes = 0;
static size_t last_queue_depth = 0;
static size_t last_item_size = 0;
static uint32_t last_caps = 0;
static StaticQueue_t *last_control = nullptr;
static void *heap_caps_malloc(size_t bytes, uint32_t caps) {
    ++allocation_calls;
    last_allocation_bytes = bytes;
    last_caps = caps;
    return fail_psram ? nullptr : std::malloc(bytes);
}
static void heap_caps_free(void *pointer) {
    assert(pointer != nullptr);
    ++free_calls;
    std::free(pointer);
}
static QueueHandle_t xQueueCreateStatic(size_t depth, size_t item_size,
                                        uint8_t *storage,
                                        StaticQueue_t *control) {
    ++static_queue_calls;
    last_queue_depth = depth;
    last_item_size = item_size;
    last_control = control;
    assert(storage != nullptr);
    if (fail_static_queue) return nullptr;
    control->marker = 77U;
    return &s_fake_queue;
}
static void vQueueDelete(QueueHandle_t queue) {
    assert(queue == &s_fake_queue);
    assert(s_telemetry_queue_storage != nullptr);
    assert(s_telemetry_queue_control.marker == 77U);
}
''' + helpers + r'''
int main() {
    assert(kCaptureQueueDepth == 128U);

    const char *failure_stage = nullptr;
    fail_psram = true;
    assert(create_telemetry_queue(&failure_stage) == nullptr);
    assert(std::strcmp(failure_stage, "telemetry PSRAM buffer") == 0);
    assert(static_queue_calls == 0U && free_calls == 0U);

    fail_psram = false;
    fail_static_queue = true;
    assert(create_telemetry_queue(&failure_stage) == nullptr);
    assert(std::strcmp(failure_stage, "telemetry static queue") == 0);
    assert(allocation_calls == 2U && static_queue_calls == 1U);
    assert(free_calls == 1U && s_telemetry_queue_storage == nullptr);
    assert(s_telemetry_queue_control.marker == 0U);

    fail_static_queue = false;
    QueueHandle_t queue = create_telemetry_queue(&failure_stage);
    assert(queue == &s_fake_queue && failure_stage == nullptr);
    assert(last_allocation_bytes ==
           kCaptureQueueDepth * sizeof(TelemetryInput));
    assert(last_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(last_queue_depth == 128U &&
           last_item_size == sizeof(TelemetryInput));
    assert(last_control == &s_telemetry_queue_control);
    assert(s_telemetry_queue_storage != nullptr);

    uint8_t *live_storage = s_telemetry_queue_storage;
    assert(create_telemetry_queue(&failure_stage) == nullptr);
    assert(std::strcmp(failure_stage, "telemetry queue active") == 0);
    assert(s_telemetry_queue_storage == live_storage);
    assert(allocation_calls == 3U);

    delete_telemetry_queue(queue);
    assert(s_telemetry_queue_storage == nullptr);
    assert(s_telemetry_queue_control.marker == 0U);
    assert(free_calls == 2U);

    queue = create_telemetry_queue(&failure_stage);
    assert(queue == &s_fake_queue && failure_stage == nullptr);
    assert(allocation_calls == 4U);
    delete_telemetry_queue(queue);
    assert(free_calls == 3U);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-telemetry-queue-") as directory:
            path = Path(directory) / "telemetry_queue.cpp"
            binary = Path(directory) / "telemetry_queue"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_ui_mailbox_versions_content_and_refreshes_identical_frames(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("bool display_ui_text_valid(")
        end = source.index("constexpr uint8_t kTaskGraphTemperature", start)
        validation_helpers = source[start:end]
        start = source.index("uint32_t display_ui_graph_u32_arg(")
        end = source.index("\nint display_ui_graph_temperature_y(", start)
        graph_validation_helpers = source[start:end]
        start = source.index("bool display_ui_command_valid(")
        end = source.index("\ncoffee_display_timing::Snapshot display_timing_snapshot(", start)
        command_validator = source[start:end]
        start = source.index(
            'extern "C" bool coffee_data_plane_display_ui_validate(')
        end = source.index(
            '\nextern "C" bool coffee_data_plane_display_model(', start)
        mailbox_functions = source[start:end]
        witness = r'''
#include "data_plane.h"
#include "display_model.h"
#include "display_timing.h"
#include <cassert>
#include <cstring>
typedef struct { bool locked; } FakeSemaphore;
typedef FakeSemaphore *SemaphoreHandle_t;
typedef int portMUX_TYPE;
static const int pdTRUE = 1;
#define portMAX_DELAY 0xffffffffU
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static bool s_display_ui_storage_available = true;
static int xSemaphoreTake(SemaphoreHandle_t mutex, int timeout) {
    assert(timeout == 0 || static_cast<uint32_t>(timeout) == portMAX_DELAY);
    if (mutex->locked) return 0;
    mutex->locked = true;
    return pdTRUE;
}
static void xSemaphoreGive(SemaphoreHandle_t mutex) { mutex->locked = false; }
static FakeSemaphore fake_mutex = {};
static SemaphoreHandle_t s_display_ui_mutex = &fake_mutex;
static coffee_display_ui_command_t
    s_display_ui_storage[3 * COFFEE_DISPLAY_UI_MAX_COMMANDS] = {};
static coffee_display_ui_command_t *s_display_ui_commands[2] = {
    s_display_ui_storage + COFFEE_DISPLAY_UI_MAX_COMMANDS,
    s_display_ui_storage + (2 * COFFEE_DISPLAY_UI_MAX_COMMANDS)};
static coffee_display_ui_graph_t s_display_ui_graph_storage[3] = {};
static coffee_display_ui_graph_t *s_display_ui_graph_commands[2] = {
    &s_display_ui_graph_storage[1], &s_display_ui_graph_storage[2]};
static uint16_t s_display_ui_command_counts[2] = {};
static uint8_t s_display_ui_active_buffer = 0;
static bool s_display_ui_available = false;
static coffee_data_plane_status_t s_status = {};
static int s_lock = 0;
static coffee_display_geometry_t s_display_geometry = {1, 320, 240, 1};
static uint32_t s_display_ui_geometry_generations[2] = {};
static uint64_t fake_now_us = 1233;
static uint64_t now_us() { return ++fake_now_us; }
''' + validation_helpers + "\n" + graph_validation_helpers + "\n" + \
command_validator + "\n" + mailbox_functions + r'''
static void set_graph_u32(coffee_display_ui_command_t *command,
                          size_t first, uint32_t value) {
    uint16_t low = static_cast<uint16_t>(value);
    uint16_t high = static_cast<uint16_t>(value >> 16);
    std::memcpy(&command->args[first], &low, sizeof(low));
    std::memcpy(&command->args[first + 1], &high, sizeof(high));
}
int main() {
    const coffee_display_ui_command_t *commands = nullptr;
    const coffee_display_ui_graph_t *graph = nullptr;
    size_t count = 0;
    uint32_t generation = 0;
    coffee_display_ui_command_t first[2] = {};
    first[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    first[0].color = 11;
    first[1].opcode = COFFEE_DISPLAY_UI_TEXT;
    first[1].args[0] = 20;
    first[1].args[1] = 30;
    std::memcpy(first[1].payload.text, "old", 4);
    coffee_display_ui_command_t same[2] = {first[0], first[1]};
    s_display_ui_storage_available = false;
    assert(!coffee_data_plane_display_ui_validate(first, 2, nullptr));
    assert(!coffee_data_plane_display_ui_submit(first, 2, nullptr));
    assert(!fake_mutex.locked);
    s_display_ui_storage_available = true;
    assert(!coffee_data_plane_display_ui_acquire(&commands, &count, &graph,
                                                &generation));
    assert(!fake_mutex.locked); // Before the first frame, no uninitialized buffer is exposed.
    assert(coffee_data_plane_display_ui_submit(first, 2, nullptr));
    assert(s_status.display_ui_generation == 1);
    assert(s_status.display_ui_command_count == 2);
    assert(s_status.display_ui_last_publish_us == 1234);
    const uint8_t first_buffer = s_display_ui_active_buffer;

    // Mutating caller memory cannot change the active mailbox. Republishing
    // the original normalized bytes refreshes freshness without a new content
    // generation, buffer flip, or redraw trigger.
    first[0].color = 99;
    assert(coffee_data_plane_display_ui_submit(same, 2, nullptr));
    assert(s_status.display_ui_generation == 1);
    assert(s_status.display_ui_last_publish_us == 1235);
    assert(s_display_ui_active_buffer == first_buffer);
    assert(s_status.display_ui_available == 1);

    // Publication time remains diagnostic; availability owns stale state.
    const uint64_t stale_at = s_status.display_ui_last_publish_us + 1000001;
    assert(!coffee_display_timing::ui_stale(true,
        s_status.display_ui_last_publish_us, stale_at));
    fake_now_us = stale_at - 1;
    s_status.display_ui_stale = 1;
    assert(coffee_data_plane_display_ui_submit(same, 2, nullptr));
    assert(s_status.display_ui_generation == 1);
    assert(s_status.display_ui_last_publish_us == stale_at);
    assert(s_status.display_ui_stale == 0);
    assert(!coffee_display_timing::ui_stale(true,
        s_status.display_ui_last_publish_us, stale_at));

    assert(coffee_data_plane_display_ui_acquire(&commands, &count, &graph,
                                                &generation));
    assert(count == 2 && generation == 1 && commands[0].color == 11);
    assert(std::strcmp(commands[1].payload.text, "old") == 0);

    // Text is command content: changing it increments the generation and
    // publishes a complete new buffer.
    std::memcpy(same[1].payload.text, "new", 4);
    const uint64_t before_busy_publish = s_status.display_ui_last_publish_us;
    coffee_display_ui_command_t third = {};
    third.opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    third.color = 33;
    assert(!coffee_data_plane_display_ui_submit(&third, 1, nullptr));
    assert(commands[0].color == 11);
    assert(s_status.display_ui_generation == 1);
    assert(s_status.display_ui_last_publish_us == before_busy_publish);
    coffee_data_plane_display_ui_release();

    assert(coffee_data_plane_display_ui_submit(same, 2, nullptr));
    assert(s_status.display_ui_generation == 2);
    assert(s_status.display_ui_last_publish_us == before_busy_publish + 1);
    assert(coffee_data_plane_display_ui_acquire(&commands, &count, &graph,
                                                &generation));
    assert(count == 2 && generation == 2 && commands[1].payload.text[0] == 'n');
    coffee_data_plane_display_ui_release();

    // A changed frame length is also a content revision.
    assert(coffee_data_plane_display_ui_submit(&third, 1, nullptr));
    assert(s_status.display_ui_generation == 3);
    assert(s_status.display_ui_command_count == 1);
    assert(coffee_data_plane_display_ui_acquire(&commands, &count, &graph,
                                                &generation));
    assert(count == 1 && generation == 3 && commands[0].color == 33);
    coffee_data_plane_display_ui_release();

    coffee_display_ui_command_t graph_frame[2] = {};
    graph_frame[0].opcode = COFFEE_DISPLAY_UI_FILL_SCREEN;
    graph_frame[0].color = 11;
    graph_frame[1].opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    graph_frame[1].args[0] = 0x0f;
    graph_frame[1].args[1] = 940;
    set_graph_u32(&graph_frame[1], 2, 40000);
    set_graph_u32(&graph_frame[1], 4, 15000);
    coffee_display_ui_graph_t graph_input = {};
    graph_input.trace[0] = 23;
    assert(coffee_data_plane_display_ui_submit(graph_frame, 2, &graph_input));
    assert(s_status.display_ui_generation == 4);
    assert(coffee_data_plane_display_ui_acquire(&commands, &count, &graph,
                                                &generation));
    assert(count == 2 && generation == 4 && graph != nullptr);
    assert(graph->trace[0] == 23);
    graph_input.trace[0] = 24;
    assert(!coffee_data_plane_display_ui_submit(graph_frame, 2, &graph_input));
    assert(graph->trace[0] == 23); // The acquired frame pins its sidecar too.
    coffee_data_plane_display_ui_release();
    graph_input.trace[0] = 23;
    assert(coffee_data_plane_display_ui_submit(graph_frame, 2, &graph_input));
    assert(s_status.display_ui_generation == 4);
    graph_input.trace[0] = 24;
    assert(coffee_data_plane_display_ui_submit(graph_frame, 2, &graph_input));
    assert(s_status.display_ui_generation == 5);
    assert(coffee_data_plane_display_ui_acquire(&commands, &count, &graph,
                                                &generation));
    assert(count == 2 && generation == 5 && graph->trace[0] == 24);
    coffee_data_plane_display_ui_release();

    // A frame composed for the old dimensions cannot survive a rotation.
    s_display_geometry = {0, 240, 320, 2};
    assert(!coffee_data_plane_display_ui_acquire(
        &commands, &count, &graph, &generation));
    assert(!fake_mutex.locked);
    assert(!coffee_data_plane_display_ui_submit_for_geometry(
        same, 2, nullptr, 1));
    assert(coffee_data_plane_display_ui_submit_for_geometry(
        same, 2, nullptr, 2));
    uint32_t geometry_generation = 0;
    assert(coffee_data_plane_display_ui_acquire_for_geometry(
        &commands, &count, &graph, &generation, &geometry_generation));
    assert(geometry_generation == 2 && commands[1].payload.text[0] == 'n');
    coffee_data_plane_display_ui_release();
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-ui-mailbox-") as directory:
            path = Path(directory) / "mailbox.cpp"
            binary = Path(directory) / "mailbox"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_ui_interpreter_maps_every_primitive_to_m5_canvas(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("void display_ui_apply(")
        end = source.index("\ncoffee_log_file_t s_files", start)
        apply_code = source[start:end]
        witness = r'''
#include "data_plane.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
struct TestFont { int value; };
namespace fonts {
TestFont Font0={0}, DejaVu9={1}, DejaVu12={2}, DejaVu18={3}, DejaVu40={4};
TestFont DejaVu24={24}, DejaVu56={56};
}
class M5Canvas {
public:
    int call=0, font=-1, x=0, y=0, x1=0, y1=0, r=0, ry=0, start=0, end=0;
    bool enabled=false;
    float size=0;
    uint16_t color=0, background=0;
    char text[24]={};
    void fillScreen(uint16_t c) { call=1; color=c; }
    void setTextWrap(bool v) { call=2; enabled=v; }
    void setTextColor(uint16_t f,uint16_t b) { call=3;color=f;background=b; }
    void setFont(const TestFont *v) { call=4;font=v->value; }
    void setTextSize(float v) { call=5;size=v; }
    void drawString(const char *v,int a,int b) { call=6;snprintf(text,sizeof(text),"%s",v);x=a;y=b; }
    void drawRightString(const char *v,int a,int b) { call=7;snprintf(text,sizeof(text),"%s",v);x=a;y=b; }
    void drawLine(int a,int b,int c,int d,uint16_t e) { call=8;x=a;y=b;x1=c;y1=d;color=e; }
    void drawSmoothLine(int a,int b,int c,int d,uint16_t e) { call=12;x=a;y=b;x1=c;y1=d;color=e; }
    void drawCircle(int a,int b,int c,uint16_t d) { call=9;x=a;y=b;r=c;color=d; }
    void fillCircle(int a,int b,int c,uint16_t d) { call=10;x=a;y=b;r=c;color=d; }
    void drawArc(int a,int b,int c,int d,int e,int f,uint16_t g) {
        call=11;x=a;y=b;r=c;ry=d;start=e;end=f;color=g;
    }
};
void display_ui_draw_task_graph(M5Canvas &,
    const coffee_display_ui_command_t &, const coffee_display_ui_graph_t &) {}
void display_ui_apply(M5Canvas &, const coffee_display_ui_command_t &,
                      const coffee_display_ui_graph_t * = nullptr);
''' + apply_code + r'''
int main() {
    M5Canvas canvas;
    coffee_display_ui_command_t c = {};
    c.opcode=COFFEE_DISPLAY_UI_FILL_SCREEN;c.color=42;display_ui_apply(canvas,c);
    assert(canvas.call==1 && canvas.color==42);
    c={};c.opcode=COFFEE_DISPLAY_UI_TEXT_WRAP;c.args[0]=1;display_ui_apply(canvas,c);
    assert(canvas.call==2 && canvas.enabled);
    c={};c.opcode=COFFEE_DISPLAY_UI_TEXT_COLOR;c.color=11;c.background_color=12;display_ui_apply(canvas,c);
    assert(canvas.call==3 && canvas.color==11 && canvas.background==12);
    c={};c.opcode=COFFEE_DISPLAY_UI_FONT;c.font=COFFEE_DISPLAY_UI_FONT_DEJAVU40;display_ui_apply(canvas,c);
    assert(canvas.call==4 && canvas.font==4);
    assert(coffee_display_ui_font_name("DejaVu56",8,&c.font));
    display_ui_apply(canvas,c);
    assert(canvas.font==56);
    assert(coffee_display_ui_font_name("DejaVu24",8,&c.font));
    display_ui_apply(canvas,c);
    assert(canvas.font==24);
    assert(!coffee_display_ui_font_name("DejaVu24x",9,&c.font));
    c={};c.opcode=COFFEE_DISPLAY_UI_TEXT_SIZE;c.args[0]=1500;display_ui_apply(canvas,c);
    assert(canvas.call==5 && fabsf(canvas.size-1.5f)<0.001f);
    c={};c.opcode=COFFEE_DISPLAY_UI_TEXT;strcpy(c.payload.text,"left");c.args[0]=8;c.args[1]=6;display_ui_apply(canvas,c);
    assert(canvas.call==6 && strcmp(canvas.text,"left")==0 && canvas.x==8 && canvas.y==6);
    c.opcode=COFFEE_DISPLAY_UI_TEXT_RIGHT;display_ui_apply(canvas,c);
    assert(canvas.call==7);
    c={};c.opcode=COFFEE_DISPLAY_UI_LINE;c.args[0]=1;c.args[1]=2;c.args[2]=3;c.args[3]=4;c.color=5;display_ui_apply(canvas,c);
    assert(canvas.call==8 && canvas.x==1 && canvas.y==2 && canvas.x1==3 && canvas.y1==4 && canvas.color==5);
    c.args[4]=1;display_ui_apply(canvas,c);
    assert(canvas.call==12 && canvas.x==1 && canvas.y==2 && canvas.x1==3 && canvas.y1==4 && canvas.color==5);
    c={};c.opcode=COFFEE_DISPLAY_UI_CIRCLE;c.args[0]=6;c.args[1]=7;c.args[2]=8;c.color=9;display_ui_apply(canvas,c);
    assert(canvas.call==9 && canvas.x==6 && canvas.y==7 && canvas.r==8 && canvas.color==9);
    c.opcode=COFFEE_DISPLAY_UI_FILL_CIRCLE;display_ui_apply(canvas,c);assert(canvas.call==10);
    c={};c.opcode=COFFEE_DISPLAY_UI_ARC;c.args[0]=10;c.args[1]=11;c.args[2]=12;c.args[3]=13;c.args[4]=14;c.args[5]=15;c.color=16;
    display_ui_apply(canvas,c);
    assert(canvas.call==11 && canvas.x==10 && canvas.y==11 && canvas.r==12 && canvas.ry==13 && canvas.start==14 && canvas.end==15 && canvas.color==16);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-ui-interpreter-") as directory:
            path = Path(directory) / "interpreter.cpp"
            binary = Path(directory) / "interpreter"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_pump_status_marshalling_region_compiles_and_reports_preinfusion(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index("static const char *pump_strength_readiness_name(")
        end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_pump_strength_status_obj",
            start)
        region = source[start:end]
        qstrs = sorted(set(re.findall(r"MP_QSTR_([A-Za-z0-9_]+)", region)))
        qstr_definitions = "\n".join(
            "#define MP_QSTR_%s %d" % (name, index + 1)
            for index, name in enumerate(qstrs))
        witness = r'''
#include "pump_strength_status.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t mp_obj_t;
struct FakeValue {
    uint8_t kind;
    uint64_t integer;
    double real;
    bool boolean;
    char text[128];
    int keys[128];
    mp_obj_t values[128];
    size_t count;
};
enum { FAKE_NONE, FAKE_DICT, FAKE_INT, FAKE_BOOL, FAKE_FLOAT, FAKE_STRING };
static FakeValue none_value = {};
static FakeValue values[256];
static size_t value_count;
static coffee_pump_strength_status_t status_fixture = {};
#define mp_const_none ((mp_obj_t)(uintptr_t)&none_value)
''' + qstr_definitions + r'''
static FakeValue *make_value(uint8_t kind) {
    assert(value_count < sizeof(values) / sizeof(values[0]));
    FakeValue *value = &values[value_count++];
    *value = {};
    value->kind = kind;
    return value;
}
static FakeValue *as_value(mp_obj_t object) {
    return reinterpret_cast<FakeValue *>(static_cast<uintptr_t>(object));
}
static mp_obj_t mp_obj_new_dict(size_t) {
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(
        make_value(FAKE_DICT)));
}
static mp_obj_t mp_obj_new_tuple(size_t, mp_obj_t *) {
    return mp_obj_new_dict(0);
}
static mp_obj_t mp_obj_new_int_from_uint(uint32_t number) {
    FakeValue *value = make_value(FAKE_INT); value->integer = number;
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static mp_obj_t mp_obj_new_int_from_ull(uint64_t number) {
    FakeValue *value = make_value(FAKE_INT); value->integer = number;
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static mp_obj_t mp_obj_new_int(int32_t number) {
    FakeValue *value = make_value(FAKE_INT);
    value->integer = static_cast<uint64_t>(static_cast<int64_t>(number));
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static mp_obj_t mp_obj_new_bool(bool boolean) {
    FakeValue *value = make_value(FAKE_BOOL); value->boolean = boolean;
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static mp_obj_t mp_obj_new_float(float real) {
    FakeValue *value = make_value(FAKE_FLOAT); value->real = real;
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static mp_obj_t mp_obj_new_str(const char *text, size_t length) {
    FakeValue *value = make_value(FAKE_STRING);
    const size_t copied = length < sizeof(value->text) - 1 ? length :
        sizeof(value->text) - 1;
    memcpy(value->text, text, copied); value->text[copied] = '\0';
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(value));
}
static void dict_store(mp_obj_t dictionary, int key, mp_obj_t object) {
    FakeValue *dict = as_value(dictionary);
    assert(dict->kind == FAKE_DICT && dict->count < 128);
    dict->keys[dict->count] = key;
    dict->values[dict->count++] = object;
}
extern "C" bool coffee_data_plane_pump_strength_status(
        coffee_pump_strength_status_t *status) {
    *status = status_fixture;
    return true;
}
''' + region + r'''
static FakeValue *field(mp_obj_t dictionary, int key) {
    FakeValue *dict = as_value(dictionary);
    for (size_t index = 0; index < dict->count; ++index)
        if (dict->keys[index] == key) return as_value(dict->values[index]);
    return nullptr;
}
int main() {
    status_fixture.flow_learning_state.valid = 1;
    status_fixture.flow_learning_state.covariance_nn = 0.5f;
    status_fixture.flow_learning_state.covariance_nk = 0.01f;
    status_fixture.flow_learning_state.covariance_kk = 0.1f;
    snprintf(status_fixture.flow_learning_completed_shot_id,
        sizeof(status_fixture.flow_learning_completed_shot_id), "done-shot");
    status_fixture.flow_learning_completed_revision = 7U;
    status_fixture.preinfusion_enabled = 1;
    status_fixture.preinfusion_phase = COFFEE_PREINFUSION_BLOOM;
    status_fixture.preinfusion_failure_reason =
        COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT;
    status_fixture.preinfusion_stop_request_failed = 1;
    status_fixture.preinfusion_start_percent = 26;
    status_fixture.preinfusion_target_pressure_mbar = 3000;
    mp_obj_t dictionary = coffee_uart_pump_strength_status();
    FakeValue *phase = field(dictionary, MP_QSTR_preinfusion_phase);
    FakeValue *failure = field(dictionary, MP_QSTR_preinfusion_failure_reason);
    FakeValue *target = field(dictionary,
        MP_QSTR_preinfusion_target_pressure_mbar);
    FakeValue *stop_failed = field(dictionary,
        MP_QSTR_preinfusion_stop_request_failed);
    FakeValue *flow_learning = field(dictionary, MP_QSTR_flow_learning_state);
    FakeValue *covariance_nn = flow_learning == nullptr ? nullptr :
        field(static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(flow_learning)),
              MP_QSTR_covariance_nn);
    FakeValue *completed_shot = field(dictionary,
        MP_QSTR_flow_learning_completed_shot_id);
    FakeValue *completed_revision = field(dictionary,
        MP_QSTR_flow_learning_completed_revision);
    assert(phase != nullptr && phase->kind == FAKE_STRING &&
           strcmp(phase->text, "bloom") == 0);
    assert(failure != nullptr && failure->kind == FAKE_STRING &&
           strcmp(failure->text, "pressure_timeout") == 0);
    assert(target != nullptr && target->kind == FAKE_INT &&
           target->integer == 3000);
    assert(stop_failed != nullptr && stop_failed->kind == FAKE_BOOL &&
           stop_failed->boolean);
    assert(flow_learning != nullptr && flow_learning->kind == FAKE_DICT &&
           covariance_nn != nullptr && covariance_nn->kind == FAKE_FLOAT &&
           covariance_nn->real == 0.5);
    assert(completed_shot != nullptr && completed_shot->kind == FAKE_STRING &&
           strcmp(completed_shot->text, "done-shot") == 0 &&
           completed_revision != nullptr && completed_revision->kind == FAKE_INT &&
           completed_revision->integer == 7U);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-pump-status-marshal-") as directory:
            path = Path(directory) / "pump_status.cpp"
            binary = Path(directory) / "pump_status"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), str(path), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_uart_recipe_marshalling_accepts_only_supported_bloom_duration(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index("static void shot_recipe_fields(")
        end = source.index("\nstatic mp_obj_t coffee_uart_recipe_create", start)
        region = source[start:end]
        witness = r'''
#include "shot_store.h"
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t mp_obj_t;
struct FakeObject { uint32_t integer; float real; const char *text; };
static FakeObject truth = {}, falsity = {};
#define mp_const_true ((mp_obj_t)(uintptr_t)&truth)
#define mp_const_false ((mp_obj_t)(uintptr_t)&falsity)
#define MP_ERROR_TEXT(text) text
struct ValueError {};
static FakeObject *object(mp_obj_t value) {
    return reinterpret_cast<FakeObject *>(static_cast<uintptr_t>(value));
}
static float shot_real(mp_obj_t value) { return object(value)->real; }
static float shot_optional_real(mp_obj_t value) { return shot_real(value); }
static uint32_t shot_uint32(mp_obj_t value, uint32_t, uint32_t) {
    return object(value)->integer;
}
static void shot_copy_text(char *output, size_t capacity, mp_obj_t value,
                           const char *) {
    const char *text = object(value)->text;
    snprintf(output, capacity, "%s", text == nullptr ? "" : text);
}
static void mp_raise_ValueError(const char *) { throw ValueError{}; }
''' + region + r'''
static FakeObject strings[] = {{0, 0.0f, "Shot"},
    {0, 0.0f, "espresso"}, {0, 0.0f, "beans"},
    {0, 18.0f, nullptr}, {9, 9.0f, nullptr}, {0, 0.0f, "E"},
    {0, 28.0f, nullptr}, {0, 36.0f, nullptr},
    {0, 94.0f, nullptr}, {75, 75.0f, nullptr},
    {1, 0.0f, nullptr}, {26, 26.0f, nullptr},
    {3000, 3000.0f, nullptr}, {0, 0.1f, nullptr},
    {0, 5.0f, nullptr}};
int main() {
    mp_obj_t args[15] = {};
    for (size_t index = 0; index < 10; ++index)
        args[index] = static_cast<mp_obj_t>(
            reinterpret_cast<uintptr_t>(&strings[index]));
    args[10] = mp_const_true;
    args[11] = static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(&strings[11]));
    args[12] = static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(&strings[12]));
    args[13] = static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(&strings[13]));
    coffee_shot_recipe_input_t recipe = {};
    shot_recipe_fields(&recipe, args, 0, true, true, 10);
    assert(!recipe.preinfusion_enabled &&
           recipe.preinfusion_start_percent == 30 &&
           recipe.preinfusion_target_pressure_mbar == 3000 &&
           recipe.bloom_duration_s == 5.0f);
    shot_recipe_fields(&recipe, args, 0, true, true, 14);
    assert(recipe.preinfusion_enabled &&
           recipe.preinfusion_start_percent == 26 &&
           recipe.preinfusion_target_pressure_mbar == 3000 &&
           recipe.bloom_duration_s == 0.1f &&
           recipe.pressurized_bloom_duration_s == 0.0f);
    args[14] = static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(&strings[14]));
    shot_recipe_fields(&recipe, args, 0, true, true, 15);
    assert(recipe.pressurized_bloom_duration_s == 5.0f);
    strings[13].real = 0.099f;
    bool rejected = false;
    try { shot_recipe_fields(&recipe, args, 0, true, true, 14); }
    catch (const ValueError &) { rejected = true; }
    assert(rejected);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-uart-recipe-marshal-") as directory:
            path = Path(directory) / "recipe_fields.cpp"
            binary = Path(directory) / "recipe_fields"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), str(path), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_display_graph_parser_copies_trace_and_preserves_u32_metadata(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        start = source.index("static bool coffee_display_ui_name_is(")
        ready_start = source.index("\nstatic double coffee_ready_number(", start)
        bound_start = source.index(
            "\nstatic bool coffee_display_ui_bound_color(", ready_start)
        parse_start = source.index(
            "\nstatic bool coffee_display_ui_parse_command(", bound_start)
        end = source.index("\nstatic int coffee_display_ui_parse_begin(", parse_start)
        parser = source[start:ready_start] + source[bound_start:end]
        witness = r'''
#include "data_plane.h"
#include "display_ui_contract.h"
#include "display_model.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <math.h>
typedef uintptr_t mp_obj_t;
typedef intptr_t mp_int_t;
enum FakeKind { FAKE_INT, FAKE_BOXED_INT, FAKE_BYTES, FAKE_STR, FAKE_LIST,
                FAKE_TUPLE, FAKE_FLOAT, FAKE_OTHER, FAKE_TRUE, FAKE_FALSE };
struct mp_obj_type_t { FakeKind kind; };
typedef uint8_t byte;
static const mp_obj_type_t mp_type_bytes = {FAKE_BYTES};
static const mp_obj_type_t mp_type_list = {FAKE_LIST};
static const mp_obj_type_t mp_type_tuple = {FAKE_TUPLE};
static const mp_obj_type_t mp_type_int = {FAKE_BOXED_INT};
struct FakeObject {
    FakeKind kind;
    mp_int_t integer;
    const uint8_t *data;
    size_t length;
    const char *text;
    mp_obj_t *items;
    size_t len;
    double floating;
};
typedef FakeObject mp_obj_list_t;
typedef FakeObject mp_obj_tuple_t;
struct mp_buffer_info_t { void *buf; size_t len; };
static FakeObject true_object = {};
static FakeObject false_object = {};
static FakeObject *fake(mp_obj_t object) {
    return reinterpret_cast<FakeObject *>(static_cast<uintptr_t>(object));
}
#define mp_const_true ((mp_obj_t)(uintptr_t)&true_object)
#define mp_const_false ((mp_obj_t)(uintptr_t)&false_object)
#define MP_BUFFER_READ 1
#define MP_OBJ_TO_PTR(object) reinterpret_cast<FakeObject *>(static_cast<uintptr_t>(object))
static bool mp_obj_is_small_int(mp_obj_t object) {
    return object != 0 && fake(object)->kind == FAKE_INT;
}
static mp_int_t mp_obj_get_int(mp_obj_t object) { return fake(object)->integer; }
static bool mp_obj_is_type(mp_obj_t object, const mp_obj_type_t *type) {
    return object != 0 && fake(object)->kind == type->kind;
}
static bool mp_obj_is_exact_type(mp_obj_t object, const mp_obj_type_t *type) {
    return object != 0 && fake(object)->kind == type->kind;
}
static int mp_obj_int_sign(mp_obj_t object) {
    assert(object != 0 && fake(object)->kind == FAKE_BOXED_INT);
    return fake(object)->integer < 0 ? -1 : fake(object)->integer > 0 ? 1 : 0;
}
static bool mp_obj_int_to_bytes_impl(mp_obj_t object, bool big_endian,
                                     size_t size, byte *output) {
    assert(object != 0 && fake(object)->kind == FAKE_BOXED_INT);
    if (size == 0 || size > sizeof(uint64_t)) return false;
    const int64_t signed_value = fake(object)->integer;
    if (signed_value < 0) return false;
    const uint64_t value = static_cast<uint64_t>(signed_value);
    const uint64_t maximum = size == sizeof(uint64_t) ? UINT64_MAX :
        ((UINT64_C(1) << (size * 8U)) - 1U);
    if (value > maximum) return false;
    for (size_t index = 0; index < size; ++index) {
        const size_t shift_index = big_endian ? size - index - 1U : index;
        output[index] = static_cast<byte>((value >> (shift_index * 8U)) & 0xffU);
    }
    return true;
}
static bool mp_obj_is_str(mp_obj_t object) {
    return object != 0 && fake(object)->kind == FAKE_STR;
}
static bool mp_obj_is_float(mp_obj_t object) {
    return object != 0 && fake(object)->kind == FAKE_FLOAT;
}
static double mp_obj_get_float(mp_obj_t object) {
    return fake(object)->floating;
}
static const char *mp_obj_str_get_data(mp_obj_t object, size_t *length) {
    assert(mp_obj_is_str(object));
    *length = fake(object)->length;
    return fake(object)->text;
}
static const char *mp_obj_str_get_str(mp_obj_t object) {
    assert(mp_obj_is_str(object));
    return fake(object)->text;
}
static void mp_get_buffer_raise(mp_obj_t object, mp_buffer_info_t *buffer,
                                int flags) {
    assert(flags == MP_BUFFER_READ && fake(object)->kind == FAKE_BYTES);
    buffer->buf = const_cast<uint8_t *>(fake(object)->data);
    buffer->len = fake(object)->length;
}
''' + parser + r'''
static mp_obj_t wrap(FakeObject *object) {
    return static_cast<mp_obj_t>(reinterpret_cast<uintptr_t>(object));
}
static uint32_t u32_arg(const coffee_display_ui_command_t &command,
                        size_t low_index) {
    const int16_t *args = low_index < 6 ? command.args :
        command.payload.graph_args + (low_index - 6U);
    const size_t index = low_index < 6 ? low_index : 0;
    return static_cast<uint16_t>(args[index]) |
        (static_cast<uint32_t>(static_cast<uint16_t>(
            args[index + 1])) << 16);
}
int main() {
    uint8_t trace[COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES];
    uint8_t pump[COFFEE_DISPLAY_UI_GRAPH_BINS];
    uint8_t pressure[COFFEE_DISPLAY_UI_GRAPH_BINS];
    for (size_t i = 0; i < sizeof(trace); ++i) trace[i] = i % 251;
    for (size_t i = 0; i < sizeof(pump); ++i) pump[i] = i % 101;
    for (size_t i = 0; i < sizeof(pressure); ++i) pressure[i] = i % 161;
    FakeObject name = {}; name.kind=FAKE_STR; name.text="drawTaskGraph";
    name.length=std::strlen(name.text);
    FakeObject trace_object = {}; trace_object.kind=FAKE_BYTES;
    trace_object.data=trace; trace_object.length=sizeof(trace);
    FakeObject pump_object = {}; pump_object.kind=FAKE_BYTES;
    pump_object.data=pump; pump_object.length=sizeof(pump);
    FakeObject pressure_object = {}; pressure_object.kind=FAKE_BYTES;
    pressure_object.data=pressure; pressure_object.length=sizeof(pressure);
    FakeObject mask = {}; mask.kind=FAKE_INT; mask.integer=16;
    FakeObject target = {}; target.kind=FAKE_INT; target.integer=-32768;
    FakeObject target_ms = {}; target_ms.kind=FAKE_INT; target_ms.integer=600000;
    FakeObject observed_ms = {}; observed_ms.kind=FAKE_INT; observed_ms.integer=12345;
    FakeObject bloom_start = {}; bloom_start.kind=FAKE_INT; bloom_start.integer=4500;
    FakeObject bloom_end = {}; bloom_end.kind=FAKE_INT; bloom_end.integer=9500;
    FakeObject bloom_enabled = {}; bloom_enabled.kind=FAKE_INT; bloom_enabled.integer=1;
    FakeObject pump_start = {}; pump_start.kind=FAKE_INT; pump_start.integer=5000;
    FakeObject pump_start_enabled = {}; pump_start_enabled.kind=FAKE_INT;
    pump_start_enabled.integer=1;
    mp_obj_t items[13] = {wrap(&name), wrap(&trace_object), wrap(&pump_object),
        wrap(&pressure_object), wrap(&mask), wrap(&target), wrap(&target_ms),
        wrap(&observed_ms), wrap(&bloom_start), wrap(&bloom_end),
        wrap(&bloom_enabled), wrap(&pump_start), wrap(&pump_start_enabled)};
    FakeObject list = {}; list.kind=FAKE_LIST; list.items=items; list.len=13;
    coffee_display_ui_command_t command = {};
    coffee_display_ui_graph_t graph = {};
    assert(coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    assert(command.opcode == COFFEE_DISPLAY_UI_TASK_GRAPH);
    assert(command.args[0] == 16 && command.args[1] == -32768);
    assert(u32_arg(command, 2) == 600000U);
    assert(u32_arg(command, 4) == 12345U);
    assert(u32_arg(command, 6) == 4500U && u32_arg(command, 8) == 9500U &&
           command.payload.graph_args[4] == 1);
    assert(u32_arg(command, 11) == 5000U &&
           command.payload.graph_args[7] == 1);
    assert(std::memcmp(graph.trace, trace, sizeof(trace)) == 0);
    assert(std::memcmp(graph.pump_trace, pump, sizeof(pump)) == 0);
    assert(std::memcmp(graph.pressure_trace, pressure, sizeof(pressure)) == 0);

    FakeObject draw_value_name = {}; draw_value_name.kind=FAKE_STR;
    draw_value_name.text="drawValue"; draw_value_name.length=9;
    FakeObject temperature_field = {}; temperature_field.kind=FAKE_STR;
    temperature_field.text="temperature"; temperature_field.length=11;
    FakeObject temperature_format = {}; temperature_format.kind=FAKE_STR;
    temperature_format.text="%.1f C"; temperature_format.length=6;
    FakeObject temperature_missing = {}; temperature_missing.kind=FAKE_STR;
    temperature_missing.text="--.- C"; temperature_missing.length=6;
    FakeObject value_x = {}; value_x.kind=FAKE_INT; value_x.integer=8;
    FakeObject value_y = {}; value_y.kind=FAKE_INT; value_y.integer=37;
    mp_obj_t draw_value_items[7] = {wrap(&draw_value_name),
        wrap(&temperature_field), wrap(&temperature_format),
        wrap(&temperature_missing), wrap(&value_x), wrap(&value_y),
        mp_const_false};
    FakeObject draw_value_list = {}; draw_value_list.kind=FAKE_LIST;
    draw_value_list.items=draw_value_items; draw_value_list.len=7;
    assert(coffee_display_ui_parse_command(wrap(&draw_value_list), &command, &graph));
    assert(command.opcode == COFFEE_DISPLAY_UI_TEXT);
    assert(command.binding == COFFEE_DISPLAY_FIELD_temperature);
    assert(command.args[0] == 8 && command.args[1] == 37);
    assert(std::strcmp(command.payload.text, "%.1f C") == 0);
    assert(std::strcmp(reinterpret_cast<const char *>(command.args + 2), "--.- C") == 0);

    FakeObject when_name = {}; when_name.kind=FAKE_STR;
    when_name.text="when"; when_name.length=4;
    FakeObject brew_field = {}; brew_field.kind=FAKE_STR;
    brew_field.text="brew"; brew_field.length=4;
    mp_obj_t when_items[3] = {wrap(&when_name), wrap(&brew_field), mp_const_true};
    FakeObject when_list = {}; when_list.kind=FAKE_LIST;
    when_list.items=when_items; when_list.len=3;
    assert(coffee_display_ui_parse_command(wrap(&when_list), &command, &graph));
    assert(command.opcode == COFFEE_DISPLAY_UI_WHEN);
    assert(command.binding == COFFEE_DISPLAY_FIELD_brew && command.args[1] == 1);

    FakeObject set_color_name = {}; set_color_name.kind=FAKE_STR;
    set_color_name.text="setTextColor"; set_color_name.length=12;
    FakeObject lcc_field = {}; lcc_field.kind=FAKE_STR;
    lcc_field.text="lcc"; lcc_field.length=3;
    FakeObject accent_color = {}; accent_color.kind=FAKE_INT;
    accent_color.integer=0x9f18;
    FakeObject muted_color = {}; muted_color.kind=FAKE_INT;
    muted_color.integer=0xa5d6;
    mp_obj_t bound_color_items[3] = {wrap(&lcc_field), wrap(&accent_color),
                                     wrap(&muted_color)};
    FakeObject bound_color = {}; bound_color.kind=FAKE_LIST;
    bound_color.items=bound_color_items; bound_color.len=3;
    FakeObject background = {}; background.kind=FAKE_INT;
    background.integer=0x10a2;
    mp_obj_t set_color_items[3] = {wrap(&set_color_name), wrap(&bound_color),
                                   wrap(&background)};
    FakeObject set_color_list = {}; set_color_list.kind=FAKE_LIST;
    set_color_list.items=set_color_items; set_color_list.len=3;
    assert(coffee_display_ui_parse_command(wrap(&set_color_list), &command, &graph));
    assert(command.opcode == COFFEE_DISPLAY_UI_TEXT_COLOR);
    assert(command.binding == COFFEE_DISPLAY_FIELD_lcc);
    assert(command.color == 0x9f18 && command.alternate_color == 0xa5d6);
    assert(command.background_color == 0x10a2);
    FakeObject line_name = {}; line_name.kind=FAKE_STR;
    line_name.text="drawSmoothLine"; line_name.length=strlen(line_name.text);
    mp_obj_t line_items[] = {wrap(&line_name), wrap(&value_x), wrap(&value_y),
        wrap(&value_y), wrap(&value_x), wrap(&bound_color)};
    FakeObject line = {}; line.kind=FAKE_LIST; line.items=line_items; line.len=6;
    assert(coffee_display_ui_parse_command(wrap(&line), &command, &graph));
    assert(command.opcode==COFFEE_DISPLAY_UI_LINE && command.args[4]==1);
    assert(command.binding==COFFEE_DISPLAY_FIELD_lcc && command.color==0x9f18);

    FakeObject fill_name = {}; fill_name.kind=FAKE_STR;
    fill_name.text="fillScreen"; fill_name.length=10;
    FakeObject boxed_palette_color = {}; boxed_palette_color.kind=FAKE_BOXED_INT;
    boxed_palette_color.integer=61373;
    mp_obj_t fill_items[2] = {wrap(&fill_name), wrap(&boxed_palette_color)};
    FakeObject fill_list = {}; fill_list.kind=FAKE_LIST;
    fill_list.items=fill_items; fill_list.len=2;
    assert(coffee_display_ui_parse_command(wrap(&fill_list), &command, &graph));
    assert(command.opcode == COFFEE_DISPLAY_UI_FILL_SCREEN &&
           command.color == 61373);

    boxed_palette_color.integer=65536;
    assert(!coffee_display_ui_parse_command(wrap(&fill_list), &command, &graph));
    boxed_palette_color.integer=-1;
    assert(!coffee_display_ui_parse_command(wrap(&fill_list), &command, &graph));
    fill_items[1] = mp_const_true;
    assert(!coffee_display_ui_parse_command(wrap(&fill_list), &command, &graph));

    accent_color.kind=FAKE_BOXED_INT;
    accent_color.integer=61373;
    muted_color.kind=FAKE_BOXED_INT;
    muted_color.integer=12841;
    assert(coffee_display_ui_parse_command(wrap(&set_color_list), &command, &graph));
    assert(command.binding == COFFEE_DISPLAY_FIELD_lcc &&
           command.color == 61373 && command.alternate_color == 12841);

    FakeObject legacy_mask = {}; legacy_mask.kind=FAKE_INT;
    legacy_mask.integer=15;
    mp_obj_t legacy_items[7] = {wrap(&name), wrap(&trace_object),
        wrap(&pump_object), wrap(&legacy_mask), wrap(&target),
        wrap(&target_ms), wrap(&observed_ms)};
    FakeObject legacy_list = {}; legacy_list.kind=FAKE_LIST;
    legacy_list.items=legacy_items; legacy_list.len=7;
    assert(coffee_display_ui_parse_command(wrap(&legacy_list), &command, &graph));
    assert(command.opcode == COFFEE_DISPLAY_UI_TASK_GRAPH &&
           command.args[0] == 15 && command.args[1] == -32768);
    assert(u32_arg(command, 2) == 600000U &&
           u32_arg(command, 4) == 12345U);
    for (uint8_t value : graph.pressure_trace) assert(value == 254);
    list.len = 8;
    assert(coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    assert(u32_arg(command, 2) == 600000U &&
           u32_arg(command, 4) == 12345U &&
           command.payload.graph_args[4] == 0);
    list.len = 11;
    assert(coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    assert(command.payload.graph_args[7] == 0);
    list.len = 13;
    legacy_mask.integer=32;
    assert(!coffee_display_ui_parse_command(wrap(&legacy_list), &command, &graph));
    legacy_mask.integer=15;
    legacy_list.len=6;
    assert(!coffee_display_ui_parse_command(wrap(&legacy_list), &command, &graph));

    FakeObject malformed_trace = {}; malformed_trace.kind=FAKE_BYTES;
    malformed_trace.data=trace; malformed_trace.length=sizeof(trace)-1;
    items[1] = wrap(&malformed_trace);
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    items[1] = wrap(&trace_object);
    FakeObject malformed_pressure = {}; malformed_pressure.kind=FAKE_BYTES;
    malformed_pressure.data=pressure; malformed_pressure.length=sizeof(pressure)-1;
    items[3] = wrap(&malformed_pressure);
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    items[3] = wrap(&pressure_object);
    mask.integer = 32;
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    mask.integer = 0;
    target.integer = 1501;
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    target.integer = -32768;
    target_ms.integer = 0x40000000;
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    target_ms.integer = 100;
    list.len = 9;
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    list.len = 11;
    bloom_end.integer = 4500;
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    bloom_end.integer = 9500;
    bloom_enabled.integer = 2;
    assert(!coffee_display_ui_integer(wrap(&bloom_enabled), 0, 1,
                                      &command.payload.graph_args[4]));
    assert(!coffee_display_ui_parse_task_graph(items, 11, &command, &graph));
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    bloom_enabled.integer = 1;
    name.text = "drawTaskGrap";
    name.length = std::strlen(name.text);
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, &graph));
    name.text = "drawTaskGraph";
    name.length = std::strlen(name.text);
    assert(!coffee_display_ui_parse_command(wrap(&list), &command, nullptr));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-graph-parser-") as directory:
            path = Path(directory) / "graph_parser.cpp"
            binary = Path(directory) / "graph_parser"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_task_graph_geometry_masks_gaps_and_continuous_flow_extent(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("constexpr uint8_t kTaskGraphTemperature")
        end = source.index("\nbool display_ui_command_valid(", start)
        graph_renderer = source[start:end]
        start = source.index("void display_ui_apply(")
        end = source.index("\ncoffee_log_file_t s_files", start)
        apply_code = source[start:end]
        render = (CORE_DIR / "display_render.hpp").read_text(encoding="utf-8")
        start = render.index("int display_chart_emit(")
        chart_emit = render[start:render.index("\nstatic void fit_plan_text(", start)]
        start = render.index("void display_live_graph(")
        live_graph = chart_emit + render[start:render.index("\nvoid display_extraction_windows(", start)]
        witness = r'''
#include "data_plane.h"
#include "display_model.h"
#include "display_shot_plot.hpp"
#include "ready_graph.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include "coffee_text.h"
#include <cstring>
#include <vector>
struct TestFont { int value; };
namespace fonts {
TestFont Font0={0}, DejaVu9={9}, DejaVu12={12}, DejaVu18={18}, DejaVu40={40};
TestFont DejaVu24={24}, DejaVu56={56};
}
struct DrawCall {
    int kind, x1, y1, x2, y2, radius;
    uint16_t color;
    int font;
    char text[24];
};
class M5Canvas {
public:
    explicit M5Canvas(int width = COFFEE_DISPLAY_PORTRAIT_WIDTH,
                      int height = COFFEE_DISPLAY_PORTRAIT_HEIGHT) :
        canvas_width(width), canvas_height(height) {}
    std::vector<DrawCall> calls;
    int width() const { return canvas_width; }
    int height() const { return canvas_height; }
    void fillScreen(uint16_t) {}
    void setTextWrap(bool) {}
    void setTextSize(float) {}
    void drawLine(int x1, int y1, int x2, int y2, uint16_t color) {
        calls.push_back({1, x1, y1, x2, y2, 0, color, 0, {0}});
    }
    void drawSmoothLine(int x1, int y1, int x2, int y2, uint16_t color) {
        calls.push_back({6, x1, y1, x2, y2, 0, color, 0, {0}});
    }
    void fillRect(int x, int y, int width, int height, uint16_t color) {
        calls.push_back({5, x, y, x + width, y + height, 0, color, 0, {0}});
    }
    void fillCircle(int x, int y, int radius, uint16_t color) {
        calls.push_back({2, x, y, x, y, radius, color, 0, {0}});
    }
    void setFont(const TestFont *font) { current_font = font->value; }
    int textWidth(const char *text) const { return std::strlen(text) * 6; }
    void setTextColor(uint16_t foreground, uint16_t) {
        text_color = foreground;
    }
    void drawCircle(int, int, int, uint16_t) {}
    void drawArc(int, int, int, int, int, int, uint16_t) {}
    void drawString(const char *text, int x, int y) {
        DrawCall call = {3, x, y, x, y, 0, text_color, current_font, {0}};
        std::snprintf(call.text, sizeof(call.text), "%s", text);
        calls.push_back(call);
    }
    void drawRightString(const char *text, int x, int y) {
        DrawCall call = {4, x, y, x, y, 0, text_color, current_font, {0}};
        std::snprintf(call.text, sizeof(call.text), "%s", text);
        calls.push_back(call);
    }
private:
    uint16_t text_color = 0;
    int current_font = 0;
    int canvas_width;
    int canvas_height;
};
''' + graph_renderer + "\n" + apply_code + "\n" + live_graph + r'''
static void set_u32(coffee_display_ui_command_t *command,
                    size_t low_index, uint32_t value) {
    int16_t *args = low_index < 6 ? command->args :
        command->payload.graph_args + (low_index - 6U);
    const size_t index = low_index < 6 ? low_index : 0;
    uint16_t low = static_cast<uint16_t>(value);
    uint16_t high = static_cast<uint16_t>(value >> 16);
    std::memcpy(&args[index], &low, sizeof(low));
    std::memcpy(&args[index + 1], &high, sizeof(high));
}
static void set_missing(coffee_display_ui_graph_t *graph) {
    for (size_t i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i) {
        graph->trace[i * 4] = 0xff;
        graph->trace[i * 4 + 1] = 0xff;
        graph->trace[i * 4 + 2] = 255;
        graph->trace[i * 4 + 3] = 255;
        graph->pump_trace[i] = 255;
        graph->pressure_trace[i] = 255;
    }
}
static bool has_color(const M5Canvas &canvas, uint16_t color) {
    for (const DrawCall &call : canvas.calls)
        if ((call.kind == 1 || call.kind == 2 || call.kind == 5) &&
            call.color == color)
            return true;
    return false;
}
static bool has_fill(const M5Canvas &canvas, uint16_t color,
                     int x1, int y1, int x2, int y2) {
    for (const DrawCall &call : canvas.calls)
        if (call.kind == 5 && call.color == color && call.x1 == x1 &&
            call.y1 == y1 && call.x2 == x2 && call.y2 == y2) return true;
    return false;
}
static bool has_line(const M5Canvas &canvas, uint16_t color,
                     int x1, int y1, int x2, int y2) {
    for (const DrawCall &call : canvas.calls)
        if (call.kind == 1 && call.color == color &&
            call.x1 == x1 && call.y1 == y1 &&
            call.x2 == x2 && call.y2 == y2) return true;
    return false;
}
static bool has_dot(const M5Canvas &canvas, uint16_t color,
                    int x, int y) {
    for (const DrawCall &call : canvas.calls)
        if (call.kind == 2 && call.color == color &&
            call.x1 == x && call.y1 == y) return true;
    return false;
}
static void assert_canvas_bounds(const M5Canvas &canvas) {
    for (const DrawCall &call : canvas.calls) {
        assert(call.x1 >= 0 && call.x1 < canvas.width());
        assert(call.y1 >= 0 && call.y1 < canvas.height());
        if (call.kind == 1) {
            assert(call.x2 >= 0 && call.x2 < canvas.width());
            assert(call.y2 >= 0 && call.y2 < canvas.height());
        }
    }
}
int main() {
    coffee_display_ui_command_t command = {};
    command.opcode = COFFEE_DISPLAY_UI_TASK_GRAPH;
    command.args[1] = 940;
    set_u32(&command, 2, 40000);
    set_u32(&command, 4, 40000);
    coffee_display_ui_graph_t graph = {};
    set_missing(&graph);

    // Every mask value, including zero, gates only its matching plotted line.
    for (size_t i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i) {
        graph.trace[i * 4] = 172; // 94.0 C
        graph.trace[i * 4 + 1] = 3;
        graph.trace[i * 4 + 2] = 50;
        graph.trace[i * 4 + 3] = 125;
        graph.pump_trace[i] = 50;
        graph.pressure_trace[i] = 60;
    }
    const uint8_t bits[] = {1, 2, 4, 8, 16};
    const uint16_t colors[] = {kTaskGraphTemperatureColor,
        kTaskGraphHeatColor, kTaskGraphPumpColor, kTaskGraphFlowColor,
        kTaskGraphPressureColor};
    // The shot strip and both review lanes use observed time. A hard-coded
    // nominal graph span used to disagree with the history touch positions.
    for (bool landscape : {false, true}) {
        const int width = landscape ? 320 : 240, height = landscape ? 240 : 320;
        // A 50 s live shot has a 60 s viewport. Feed the same normalized
        // readings through the rolling-minute and shot adapters. The thermal
        // graph used to omit the grid and draw a thinner line.
        M5Canvas ready(width, height), brewing(width, height);
        coffee_display_frame_t live_frame = {};
        coffee_display_graph_clear(&live_frame.graph);
        live_frame.view = COFFEE_DISPLAY_BREW;
        live_frame.span_ms = (COFFEE_DISPLAY_UI_GRAPH_BINS - 1) * 1000;
        live_frame.observed_ms = 50000;
        double temperatures[60];
        for (int i = 0; i < 60; ++i) {
            temperatures[i] = NAN;
            if (i == 12 || i >= 50) continue;
            temperatures[i] = 92 + i % 7;
            live_frame.graph.pressure_trace[i] = 10 * (2 + i % 7);
        }
        coffee_ready_graph_emit(temperatures, 60, nullptr, 0, 95, width, height,
                                display_chart_emit, &ready);
        display_live_graph(brewing, live_frame);
        for (uint16_t color : {kDisplayGrid, kDisplayBlue}) {
            assert(has_color(ready, color) && has_color(brewing, color));
            for (const auto *source : {&ready, &brewing}) {
                const auto &other = source == &ready ? brewing : ready;
                for (const auto &call : source->calls)
                    if (call.color == color && call.kind == 1)
                        assert(has_line(other, color, call.x1, call.y1, call.x2, call.y2));
            }
        }
        assert_canvas_bounds(ready);
        assert_canvas_bounds(brewing);

        // A 36 g / 50 s objective should already be visible at 4 g. The
        // recording starts 4 s before the shot. Dashes belong at 54 s
        // on this recording, with a little room beyond both guides.
        const auto area = coffee_display_chart_layout(width, height, false);
        auto guided = live_frame;
        guided.pump_start_ms = 4000;
        guided.observed_ms = 31000;
        guided.value[COFFEE_DISPLAY_FIELD_profile_pump] = COFFEE_PROFILE_PUMP_TIME;
        guided.graph.weight_trace[30] = 8;
        guided.goal = {50000, 0, 36, NAN};
        auto check_guides = [&](int span, int deadline, int goal_y) {
            M5Canvas plot(width, height);
            display_live_graph(plot, guided);
            const int x = area.left + (deadline * area.width + span / 2) / span;
            assert(has_line(plot, kDisplayTarget, x, area.top, x, area.top + 4));
            assert(has_line(plot, kDisplayTarget, x, area.top + 9, x, area.top + 13));
            assert(has_line(plot, kDisplayTarget, area.left, goal_y, area.left + 4, goal_y));
            assert(has_line(plot, kDisplayTarget, area.left + 9, goal_y, area.left + 13, goal_y));
            assert_canvas_bounds(plot);
        };
        const int goal_y = area.top + area.height - (int)(.9 * area.height + .5);
        check_guides(60000, 54000, goal_y);
        // 9 bar must be on the scale even before the ramp gets close.
        guided.value[COFFEE_DISPLAY_FIELD_profile_pump] = COFFEE_PROFILE_PUMP_PRESSURE;
        guided.goal = {25199, 0, 9, NAN};
        guided.observed_ms = 20650;
        check_guides(33000, 29199, goal_y);
        guided.graph.pressure_trace[20] = 123;
        check_guides(33000, 29199, area.top + area.height - (int)(9. * area.height / 13 + .5));

        coffee_display_graph_clear(&guided.graph);
        guided.goal = {0, 0, 92, 89};
        guided.pump_start_ms = 0;
        guided.observed_ms = 4000;
        guided.value[COFFEE_DISPLAY_FIELD_shot_loading] = 1;
        guided.value[COFFEE_DISPLAY_FIELD_stage_fraction] = .5;
        guided.graph.trace[0] = 0x20; // 80 C
        guided.graph.trace[1] = 3;
        guided.graph.trace[4] = guided.graph.trace[5] = 255; // explicit gap
        guided.graph.trace[8] = 0x66; // 87 C
        guided.graph.trace[9] = 3;
        M5Canvas loading(width, height);
        display_live_graph(loading, guided);
        assert(has_fill(loading, kDisplayStages[kDisplayHeatLoading].ink,
            8, area.footer_y, 8 + (width - 18) / 2, area.footer_y + 8));
        unsigned readings = 0;
        for (const auto &call : loading.calls) {
            if (call.color != kDisplayBlue) continue;
            assert(call.kind != 1);
            if (call.kind == 2) ++readings;
        }
        assert(readings == 2 && has_color(loading, kDisplayTarget));
        assert_canvas_bounds(loading);

        M5Canvas phases(width, height);
        coffee_display_frame_t frame = {};
        frame.view = COFFEE_DISPLAY_HISTORY;
        frame.graph = graph;
        frame.span_ms = 40000;
        frame.observed_ms = 29300;
        frame.pump_start_ms = 12300;
        frame.value[COFFEE_DISPLAY_FIELD_preheat_time] = 12.3;
        frame.value[COFFEE_DISPLAY_FIELD_preinfusion_time] = 3.2;
        frame.value[COFFEE_DISPLAY_FIELD_brewing_time] = 12.3;
        frame.value[COFFEE_DISPLAY_FIELD_finishing_time] = 1.5;
        display_live_graph(phases, frame);
        const auto layout = coffee_display_chart_layout(width, height, true);
        const int boundaries[] = {0, 12300, 15500, 27800, 29300};
        for (unsigned i = 0; i < 4; ++i) {
            const DrawCall &band = phases.calls[i * 2], &strip = phases.calls[i * 2 + 1];
            assert(band.kind == 5 && strip.kind == 5 && strip.y1 == layout.footer_y);
            assert(band.x1 == layout.left + (boundaries[i] * layout.width + 14650) / 29300);
            assert(band.x2 == layout.left + (boundaries[i + 1] * layout.width + 14650) / 29300);
            assert(strip.x1 == band.x1 && strip.x2 <= band.x2);
            if (i) assert(band.color != phases.calls[(i - 1) * 2].color);
        }
        assert_canvas_bounds(phases);
        frame.stage_count = 16;
        frame.stage_entries = 3;
        frame.stage_start_ms[1] = 2;
        frame.stage_start_ms[2] = 7500;
        frame.stage_end_ms = 15800;
        frame.inspected_stage_plus_one = 3;
        M5Canvas staged(width, height);
        display_live_graph(staged, frame);
        // Check the final pixels. A nonempty rectangle can still disappear
        // when a neighbouring stage rounds to the very same start pixel.
        auto strip_color = [&](int x) {
            uint16_t color = 0;
            for (const auto &call : staged.calls)
                if (call.kind == 5 && call.y1 == layout.footer_y &&
                    x >= call.x1 && x < call.x2) color = call.color;
            return color;
        };
        int first = layout.left + (12300 * layout.width + 14650) / 29300;
        assert(strip_color(first) && strip_color(first) != strip_color(first + 1));
        int selected = layout.left + (19800 * layout.width + 14650) / 29300;
        assert(strip_color(selected) && strip_color(selected) != strip_color(first + 1));
        assert(!strip_color(layout.left + layout.width - 1));
        assert_canvas_bounds(staged);
        frame.stage_entries = 7;
        frame.inspected_stage_plus_one = 0;
        for (unsigned i = 0; i < frame.stage_entries; ++i) frame.stage_start_ms[i] = i * 2000;
        staged.calls.clear();
        display_live_graph(staged, frame);
        uint16_t strip_colors[7], bands[7];
        for (int i = 0; i < 7; ++i) {
            const int x = layout.left + ((13300 + i * 2000) * layout.width + 14650) / 29300;
            strip_colors[i] = strip_color(x);
            bands[i] = 0;
            for (const auto &call : staged.calls)
                if (call.kind == 5 && call.y1 == layout.top && call.x1 <= x && x < call.x2)
                    bands[i] = call.color;
            assert(strip_colors[i] && bands[i] && strip_colors[i] != bands[i]);
            for (int j = 0; j < i && i < 6; ++j)
                assert(strip_colors[i] != strip_colors[j] && bands[i] != bands[j]);
        }
        assert(strip_colors[6] == strip_colors[0] && bands[6] == bands[0]);
        frame.view = COFFEE_DISPLAY_BREW;
        frame.value[COFFEE_DISPLAY_FIELD_finishing_time] = NAN;
        frame.value[COFFEE_DISPLAY_FIELD_stage_fraction] = .15;
        for (int pump = 0; pump <= COFFEE_PROFILE_PUMP_TIME; ++pump) {
            frame.value[COFFEE_DISPLAY_FIELD_profile_pump] = pump;
            M5Canvas live(width, height);
            display_live_graph(live, frame);
            unsigned segments = 0;
            for (const auto &call : live.calls)
                if (call.kind == 5 && call.y1 == 31) ++segments;
            assert(segments == 17); // 16 stages plus the measured fraction
            assert_canvas_bounds(live);
        }
    }
    for (uint8_t mask = 0; mask <= 31; ++mask) {
        command.args[0] = mask;
        M5Canvas canvas;
        display_ui_apply(canvas, command, &graph);
        assert_canvas_bounds(canvas);
        for (size_t series = 0; series < 5; ++series)
            assert(has_color(canvas, colors[series]) ==
                   ((mask & bits[series]) != 0));
    }

    // Pressure keeps its 0..16 bar data but clips to a separate 0..12 bar axis.
    set_missing(&graph);
    graph.pressure_trace[0] = 100;
    graph.pressure_trace[1] = 254;
    graph.pressure_trace[2] = 120;
    graph.pressure_trace[3] = 255;
    graph.pressure_trace[4] = 150;
    command.args[0] = 16;
    M5Canvas pressure_canvas;
    display_ui_apply(pressure_canvas, command, &graph);
    assert(has_line(pressure_canvas, kTaskGraphPressureColor,
                    40, 183, 43, 168));
    assert(!has_line(pressure_canvas, kTaskGraphPressureColor,
                     43, 168, 47, 168));
    assert(has_dot(pressure_canvas, kTaskGraphPressureColor, 47, 168));
    assert(graph.pressure_trace[4] == 150);
    bool pressure_axis_top = false, pressure_axis_bottom = false;
    bool temperature_axis_top = false;
    for (const DrawCall &call : pressure_canvas.calls) {
        if (call.kind == 3 && call.x1 == 4 && call.y1 == 165 &&
            call.font == 0 &&
            call.color == kTaskGraphTemperatureColor)
            temperature_axis_top = true;
        if (call.kind == 3 && call.x1 == 4 && call.y1 == 177 &&
            call.font == 0 && call.x1 + 6 * static_cast<int>(std::strlen(call.text)) <= 40 &&
            call.color == kTaskGraphPressureAxisColor &&
            std::strcmp(call.text, "12bar") == 0) pressure_axis_top = true;
        if (call.kind == 3 && call.x1 == 4 && call.y1 == 263 &&
            call.font == 0 && call.color == kTaskGraphPressureAxisColor &&
            std::strcmp(call.text, "0bar") == 0) pressure_axis_bottom = true;
    }
    assert(temperature_axis_top && pressure_axis_top && pressure_axis_bottom);

    command.args[0] = 0;
    M5Canvas landscape_without_pressure(320, 240);
    display_ui_apply(landscape_without_pressure, command, &graph);
    assert(has_line(landscape_without_pressure, kTaskGraphLineColor,
                    48, 158, 272, 158));
    bool pressure_label_without_axis = false, flow_label_without_axis = false;
    for (const DrawCall &call : landscape_without_pressure.calls) {
        pressure_label_without_axis |= call.kind == 3 &&
            std::strcmp(call.text, "12bar") == 0;
        flow_label_without_axis |= call.kind == 3 &&
            std::strcmp(call.text, "2.5g/s") == 0;
    }
    assert(!pressure_label_without_axis && !flow_label_without_axis);
    command.args[0] = 16;
    M5Canvas landscape_with_pressure(320, 240);
    display_ui_apply(landscape_with_pressure, command, &graph);
    assert(has_line(landscape_with_pressure, kTaskGraphLineColor,
                    48, 158, 272, 158));
    assert_canvas_bounds(landscape_with_pressure);

    set_u32(&command, 2, 40000);
    set_u32(&command, 6, 10000);
    set_u32(&command, 8, 20000);
    command.payload.graph_args[4] = 1;
    assert(display_ui_graph_u32_arg(command, 6) == 10000U &&
           display_ui_graph_u32_arg(command, 8) == 20000U &&
           command.payload.graph_args[4] == 1);
    assert(display_ui_graph_u32_arg(command, 2) == 40000U);
    coffee_display_graph_layout_t portrait_layout = {};
    assert(coffee_display_graph_layout_for_canvas(240, 320, true,
                                                  &portrait_layout));
    M5Canvas portrait_bloom(240, 320);
    display_ui_apply(portrait_bloom, command, &graph);
    const int portrait_bloom_left = portrait_layout.left +
        static_cast<int>((static_cast<uint64_t>(portrait_layout.width) *
            10000U + 20000U) / 40000U);
    const int portrait_bloom_right = portrait_layout.left +
        static_cast<int>((static_cast<uint64_t>(portrait_layout.width) *
            20000U + 20000U) / 40000U);
    assert(has_fill(portrait_bloom, kTaskGraphBloomColor,
        portrait_bloom_left, portrait_layout.top, portrait_bloom_right,
        portrait_layout.top + portrait_layout.height));
    assert_canvas_bounds(portrait_bloom);
    coffee_display_graph_layout_t landscape_layout = {};
    assert(coffee_display_graph_layout_for_canvas(320, 240, true,
                                                  &landscape_layout));
    M5Canvas landscape_bloom(320, 240);
    display_ui_apply(landscape_bloom, command, &graph);
    const int landscape_bloom_left = landscape_layout.left +
        static_cast<int>((static_cast<uint64_t>(landscape_layout.width) *
            10000U + 20000U) / 40000U);
    const int landscape_bloom_right = landscape_layout.left +
        static_cast<int>((static_cast<uint64_t>(landscape_layout.width) *
            20000U + 20000U) / 40000U);
    assert(has_fill(landscape_bloom, kTaskGraphBloomColor,
        landscape_bloom_left, landscape_layout.top, landscape_bloom_right,
        landscape_layout.top + landscape_layout.height));
    assert_canvas_bounds(landscape_bloom);
    command.payload.graph_args[4] = 0;
    M5Canvas no_bloom(320, 240);
    display_ui_apply(no_bloom, command, &graph);
    assert(!has_color(no_bloom, kTaskGraphBloomColor));

    // Pump 0/50/100 map to the shared 0..100 percent axis.
    set_missing(&graph);
    for (uint8_t &value : graph.pump_trace) value = 254;
    graph.pump_trace[0] = 0;
    graph.pump_trace[37] = 50;
    graph.pump_trace[75] = 100;
    command.args[0] = 4;
    M5Canvas pump_canvas;
    display_ui_apply(pump_canvas, command, &graph);
    assert(has_dot(pump_canvas, kTaskGraphPumpColor, 40, 256));
    assert(has_line(pump_canvas, kTaskGraphPumpColor, 40, 256, 113, 212));
    assert(has_line(pump_canvas, kTaskGraphPumpColor, 113, 212, 188, 168));
    assert_canvas_bounds(pump_canvas);

    // Unobserved bridges stay connected; explicit gaps reset the segment.
    set_missing(&graph);
    graph.trace[0 * 4 + 2] = 0;
    graph.trace[1 * 4 + 2] = 254;
    graph.trace[2 * 4 + 2] = 100;
    graph.trace[3 * 4 + 2] = 255;
    graph.trace[6 * 4 + 2] = 50;
    for (uint8_t &value : graph.pump_trace) value = 254;
    command.args[0] = 2;
    M5Canvas heat_canvas;
    display_ui_apply(heat_canvas, command, &graph);
    assert(has_line(heat_canvas, kTaskGraphHeatColor, 40, 256, 43, 168));
    assert(!has_line(heat_canvas, kTaskGraphHeatColor, 43, 168, 45, 168));
    bool later_heat_dot = false;
    for (const DrawCall &call : heat_canvas.calls)
        if (call.kind == 2 && call.color == kTaskGraphHeatColor &&
            call.x1 == 51 && call.y1 == 212) later_heat_dot = true;
    assert(later_heat_dot);

    set_missing(&graph);
    for (uint8_t &value : graph.pump_trace) value = 254;
    graph.pump_trace[0] = 0;
    graph.pump_trace[1] = 254;
    graph.pump_trace[2] = 100;
    graph.pump_trace[3] = 255;
    graph.pump_trace[6] = 50;
    command.args[0] = 4;
    M5Canvas pump_gap_canvas;
    display_ui_apply(pump_gap_canvas, command, &graph);
    assert(has_line(pump_gap_canvas, kTaskGraphPumpColor, 40, 256, 43, 168));
    assert(!has_line(pump_gap_canvas, kTaskGraphPumpColor, 43, 168, 45, 256));
    assert(has_dot(pump_gap_canvas, kTaskGraphPumpColor, 51, 212));

    set_missing(&graph);
    graph.trace[0] = 132; graph.trace[1] = 3; // 90.0 C
    graph.trace[4] = 254; graph.trace[5] = 255; // Unobserved sentinel.
    graph.trace[8] = 152; graph.trace[9] = 3; // 92.0 C
    graph.trace[12] = 255; graph.trace[13] = 255; // Explicit gap.
    graph.trace[16] = 172; graph.trace[17] = 3; // 94.0 C
    command.args[0] = 1;
    command.args[1] = -32768;
    M5Canvas temperature_gap_canvas;
    display_ui_apply(temperature_gap_canvas, command, &graph);
    assert(has_line(temperature_gap_canvas, kTaskGraphTemperatureColor,
                    40, 234, 43, 212));
    assert(!has_line(temperature_gap_canvas, kTaskGraphTemperatureColor,
                     43, 212, 45, 190));
    assert(has_dot(temperature_gap_canvas, kTaskGraphTemperatureColor,
                   47, 190));

    // Flow fills interior gaps and edge-holds only through the observed span.
    set_missing(&graph);
    for (size_t i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i)
        graph.trace[i * 4 + 3] = 254;
    graph.trace[3] = 0;
    graph.trace[23 * 4 + 3] = 250;
    graph.trace[37 * 4 + 3] = 250; // A valid future point must not extend the line.
    set_u32(&command, 4, 12345);
    command.args[0] = 8;
    M5Canvas flow_canvas;
    display_ui_apply(flow_canvas, command, &graph);
    int flow_lines = 0;
    int flow_rightmost = 0;
    bool flow_slopes = false;
    for (const DrawCall &call : flow_canvas.calls) {
        if (call.kind == 1 && call.color == kTaskGraphFlowColor) {
            ++flow_lines;
            flow_rightmost = std::max(flow_rightmost, call.x2);
            if (call.y1 != call.y2) flow_slopes = true;
        } else if (call.kind == 2 && call.color == kTaskGraphFlowColor) {
            flow_rightmost = std::max(flow_rightmost, call.x1);
        }
    }
    assert(flow_lines > 10 && flow_slopes);
    assert(flow_rightmost == 86); // Exact 12.345 / 40 second plot endpoint.
    assert(has_line(flow_canvas, kTaskGraphFlowColor, 85, 168, 86, 168));

    for (size_t i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i)
        graph.trace[i * 4 + 3] = 254;
    graph.trace[10 * 4 + 3] = 125;
    M5Canvas held_flow_canvas;
    display_ui_apply(held_flow_canvas, command, &graph);
    assert(has_dot(held_flow_canvas, kTaskGraphFlowColor, 40, 212));
    assert(has_line(held_flow_canvas, kTaskGraphFlowColor, 85, 212, 86, 212));

    // Samples beyond the observed endpoint do not count as available data.
    for (size_t i = 0; i < COFFEE_DISPLAY_UI_GRAPH_BINS; ++i)
        graph.trace[i * 4 + 3] = 254;
    graph.trace[37 * 4 + 3] = 250;
    M5Canvas future_only_canvas;
    display_ui_apply(future_only_canvas, command, &graph);
    assert(!has_color(future_only_canvas, kTaskGraphFlowColor));

    // A longer observed duration is clamped to the configured chart span.
    graph.trace[3] = 0;
    graph.trace[75 * 4 + 3] = 250;
    set_u32(&command, 4, 50000);
    M5Canvas clamped_canvas;
    display_ui_apply(clamped_canvas, command, &graph);
    flow_rightmost = 0;
    for (const DrawCall &call : clamped_canvas.calls)
        if ((call.kind == 1 || call.kind == 2) &&
            call.color == kTaskGraphFlowColor)
            flow_rightmost = std::max(flow_rightmost,
                call.kind == 1 ? call.x2 : call.x1);
    assert(flow_rightmost == 188);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-task-graph-renderer-") as directory:
            path = Path(directory) / "graph_renderer.cpp"
            binary = Path(directory) / "graph_renderer"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_portrait_ota_overlay_wraps_text_and_bounds_progress_geometry(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("template <typename Canvas>\nvoid display_ota_draw_text(")
        end = source.index("\nbool take_display_button_wake(", start)
        overlay = source[start:end]
        witness = r'''
#include "data_plane.h"
#include "ota_display.h"
#include <cassert>
#include <cstdio>
#include "coffee_text.h"
#include <cstring>
#include <vector>
struct TestFont { int value; };
namespace fonts {
TestFont DejaVu9={9}, DejaVu12={12}, DejaVu18={18};
}
constexpr uint16_t kDisplayBackground = 1;
constexpr uint16_t kDisplayText = 2;
constexpr uint16_t kDisplayMuted = 3;
constexpr uint16_t kDisplayLine = 4;
constexpr uint16_t kDisplayAccent = 5;
constexpr uint16_t kDisplayError = 6;
struct Call { int kind, x, y, width, height; char text[96]; };
class M5Canvas {
public:
    bool wraps = false;
    std::vector<Call> calls;
    int panel_width = (int)COFFEE_DISPLAY_PORTRAIT_WIDTH;
    int panel_height = (int)COFFEE_DISPLAY_PORTRAIT_HEIGHT;
    int width() const { return panel_width; }
    int height() const { return panel_height; }
    int textWidth(const char *text) const { return std::strlen(text) * 8; }
    void fillSprite(uint16_t) {}
    void setTextWrap(bool value) { wraps = value; }
    void setTextColor(uint16_t, uint16_t) {}
    void setFont(const TestFont *) {}
    void drawString(const char *text, int x, int y) {
        Call call = {1, x, y, 0, 0, {0}};
        std::snprintf(call.text, sizeof(call.text), "%s", text);
        calls.push_back(call);
    }
    void drawRect(int x, int y, int width, int height, uint16_t) {
        calls.push_back({2, x, y, width, height, {0}});
    }
    void fillRect(int x, int y, int width, int height, uint16_t) {
        calls.push_back({3, x, y, width, height, {0}});
    }
};
''' + overlay + r'''
int main() {
    const int panel_width = (int)COFFEE_DISPLAY_PORTRAIT_WIDTH;
    const int panel_height = (int)COFFEE_DISPLAY_PORTRAIT_HEIGHT;
    coffee_ota_upload_status_t status = {};
    status.received_bytes = 512U * 1024U;
    status.size_bytes = 1024U * 1024U;
    coffee_ota_display::View view = coffee_ota_display::make_view(
        coffee_ota_display::kRebooting, 0, nullptr,
        status.received_bytes, status.size_bytes);
    M5Canvas canvas;
    display_ota_overlay(canvas, status, view);
    assert(!canvas.wraps);
    bool saw_body_first = false;
    bool saw_body_second = false;
    bool saw_progress = false;
    for (const Call &call : canvas.calls) {
        if (call.kind == 1) {
            assert(0 <= call.x && call.x < panel_width);
            assert(0 <= call.y && call.y < panel_height);
            assert(canvas.textWidth(call.text) <=
                   panel_width - 24);
            if (std::strcmp(call.text, "Checking and flashing;") == 0)
                saw_body_first = true;
            if (std::strcmp(call.text, "device will restart") == 0)
                saw_body_second = true;
        } else {
            assert(call.x >= 0 && call.y >= 0);
            assert(call.x + call.width <= panel_width);
            assert(call.y + call.height <= panel_height);
            if (call.kind == 2 && call.x == 12 && call.y == 164 &&
                call.width == panel_width - 24) saw_progress = true;
        }
    }
    assert(saw_body_first && saw_body_second && saw_progress);

    std::snprintf(status.error, sizeof(status.error),
        "verification_failed_after_hash_check_and_boot_slot_restore");
    view = coffee_ota_display::make_view(coffee_ota_display::kFailed, 0,
        status.error, 0, 0);
    M5Canvas failed_canvas;
    display_ota_overlay(failed_canvas, status, view);
    size_t error_lines = 0;
    for (const Call &call : failed_canvas.calls) {
        if (call.kind == 1 && call.y >= 216) {
            assert(failed_canvas.textWidth(call.text) <=
                   panel_width - 24);
            ++error_lines;
        }
    }
    assert(error_lines >= 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-portrait-ota-overlay-") as directory:
            path = Path(directory) / "ota_overlay.cpp"
            binary = Path(directory) / "ota_overlay"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), str(path), "-o", str(binary)],
                text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       check=False, timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_native_ui_staleness_tracks_availability_and_keeps_power_timing(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("bool display_ui_stale_at(")
        end = source.index("\nvoid display_ui_apply(", start)
        helper = source[start:end]
        witness = r'''
#include "display_timing.h"
#include <cassert>
#include <cstdint>
''' + helper + r'''
int main() {
    assert(display_ui_stale_at(false, 100, 101));
    assert(!display_ui_stale_at(true, 0, 101));
    assert(!display_ui_stale_at(true, 100, 1000100));
    assert(!display_ui_stale_at(true, 100, 1000101));
    assert(!display_ui_stale_at(true, 200, 100));
    using namespace coffee_display_timing;
    Snapshot timing = {30000100, 100, 100, 1, true, kDefaultSleepSettings};
    assert(power_reason(timing, 0, false, false, 30000) == PowerReason::Uart);
    ++timing.now_us;
    assert(power_reason(timing, 0, false, false, 30000) == PowerReason::Idle);
    assert(power_reason(timing, timing.now_us + 1, false, false, 30000) == PowerReason::Manual);
    assert(power_reason(timing, timing.now_us, false, false, 30000) == PowerReason::Idle);
    assert(power_reason(timing, 0, true, false, 30000) == PowerReason::Ota);
    assert(power_reason(timing, 0, false, true, 30000) == PowerReason::Restoring);
    timing.uart_activity_us = 0;
    assert(power_reason(timing, 0, false, false, 30000) == PowerReason::Idle);
    ScheduleClock clock;
    const time_t midnight = 1765756800; // 2025-12-15 00:00 UTC.
    assert(!clock.allows_sleep(kDefaultSleepSettings, 0));
    assert(!clock.allows_sleep(kDefaultSleepSettings, midnight - 3 * 3600 - 1));
    assert(clock.allows_sleep(kDefaultSleepSettings, midnight - 3 * 3600));
    assert(clock.allows_sleep(kDefaultSleepSettings, midnight + 6 * 3600 - 1));
    assert(!clock.allows_sleep(kDefaultSleepSettings, midnight + 6 * 3600));
    assert(!clock.allows_sleep({false, false, 0, 0}, midnight));
    assert(clock.allows_sleep({true, false, 0, 0}, 0));
    assert(clock.allows_sleep({true, true, 59, 61}, midnight));
    assert(!clock.allows_sleep({true, true, 60, 61}, midnight + 60));
    // The spring clock skips 02:00 and the autumn clock repeats it.
    assert(berlin_minute(1774745999) == 119);
    assert(berlin_minute(1774746000) == 180);
    assert(berlin_minute(1792890000) == 120);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-ui-stale-") as directory:
            path = Path(directory) / "stale.cpp"
            binary = Path(directory) / "stale"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path), "-o", str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_display_binding_accepts_qstr_and_str_but_rejects_bytes(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        name_start = source.index("static bool coffee_display_ui_name_is(")
        name_end = source.index("\nstatic bool coffee_display_ui_integer(", name_start)
        name_helper = source[name_start:name_end]
        text_start = source.index("static bool coffee_display_ui_text(", name_end)
        text_end = source.index("\nstatic bool coffee_display_ui_graph_bytes(", text_start)
        text_helper = source[text_start:text_end]
        witness = r'''
#include "display_ui_contract.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uintptr_t mp_obj_t;
typedef struct { int id; } mp_obj_type_t;
typedef struct {
    const mp_obj_type_t *type;
    const char *data;
    size_t length;
} fake_string_t;
static const mp_obj_type_t mp_type_str = {1};
static const mp_obj_type_t mp_type_bytes = {2};

// Match the pinned obj.h contract: QSTR or exact str; bytes are separate.
static bool mp_obj_is_qstr(mp_obj_t object) { return (object & 7U) == 2U; }
static bool mp_obj_is_exact_type(mp_obj_t object, const mp_obj_type_t *type) {
    return object != 0 && (object & 7U) == 0U &&
        ((const fake_string_t *)(uintptr_t)object)->type == type;
}
#define mp_obj_is_str(object) \
    (mp_obj_is_qstr(object) || mp_obj_is_exact_type(object, &mp_type_str))
#define mp_obj_is_str_or_bytes(object) \
    (mp_obj_is_str(object) || mp_obj_is_exact_type(object, &mp_type_bytes))
#define MP_OBJ_NEW_QSTR(qstr) (((mp_obj_t)(qstr) << 3) | 2U)
#define MP_OBJ_QSTR_VALUE(object) ((object) >> 3)
static const char *mp_obj_str_get_data(mp_obj_t object, size_t *length) {
    if (mp_obj_is_qstr(object)) {
        assert(MP_OBJ_QSTR_VALUE(object) == 1U);
        *length = strlen("drawString");
        return "drawString";
    }
    assert(mp_obj_is_str_or_bytes(object));
    const fake_string_t *value = (const fake_string_t *)(uintptr_t)object;
    *length = value->length;
    return value->data;
}
''' + name_helper + "\n" + text_helper + r'''
int main(void) {
    fake_string_t string = {&mp_type_str, "drawString", 10};
    fake_string_t bytes = {&mp_type_bytes, "drawString", 10};
    mp_obj_t string_object = (mp_obj_t)(uintptr_t)&string;
    mp_obj_t bytes_object = (mp_obj_t)(uintptr_t)&bytes;
    mp_obj_t interned_name = MP_OBJ_NEW_QSTR(1);
    assert(coffee_display_ui_name_is(interned_name, "drawString"));
    assert(coffee_display_ui_name_is(string_object, "drawString"));
    assert(!coffee_display_ui_name_is(bytes_object, "drawString"));

    char output[32] = {};
    assert(coffee_display_ui_text(interned_name, output, sizeof(output)));
    assert(strcmp(output, "drawString") == 0);
    assert(coffee_display_ui_text(string_object, output, sizeof(output)));
    memset(output, 'x', sizeof(output));
    assert(!coffee_display_ui_text(bytes_object, output, sizeof(output)));
    assert(output[0] == 'x');
    const char seven_cups[] = "\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95";
    const char eight_cups[] = "\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95\xe2\x98\x95";
    fake_string_t multibyte_ok = {&mp_type_str, seven_cups, sizeof(seven_cups) - 1};
    fake_string_t multibyte_long = {&mp_type_str, eight_cups, sizeof(eight_cups) - 1};
    assert(coffee_display_ui_text((mp_obj_t)(uintptr_t)&multibyte_ok,
                                 output, 24));
    assert(!coffee_display_ui_text((mp_obj_t)(uintptr_t)&multibyte_long,
                                  output, 24));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-ui-string-api-") as directory:
            path = Path(directory) / "string_api.c"
            binary = Path(directory) / "string_api"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_temperature_display_profile_separates_brew_and_steam_targets(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("struct TemperatureDisplayProfile {")
        end = source.index("\nstruct TelemetryState {", start)
        profile_code = source[start:end]
        witness = r'''
#include <cassert>
#include <cmath>
''' + profile_code + r'''
int main() {
    const TemperatureDisplayProfile unknown =
        temperature_display_profile(94.0f, 141.5f, false, true);
    assert(unknown.effective_target_c == 94.0f);
    assert(unknown.display_offset_c == 10.0f);
    assert(!unknown.steam_active);

    const TemperatureDisplayProfile brew =
        temperature_display_profile(96.5f, 141.5f, true, false);
    assert(brew.effective_target_c == 96.5f);
    assert(brew.display_offset_c == 10.0f);
    assert(!brew.steam_active);

    const TemperatureDisplayProfile steam =
        temperature_display_profile(94.0f, 141.5f, true, true);
    assert(steam.effective_target_c == 141.5f);
    assert(steam.display_offset_c == 0.0f);
    assert(steam.steam_active);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-temperature-profile-") as directory:
            path = Path(directory) / "temperature_profile.cpp"
            binary = Path(directory) / "temperature_profile"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", str(path), "-o", str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_steam_water_production_uart_routes_frames_without_a_temperature_owner(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        c_compiler = shutil.which("cc")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(c_compiler)
        uart = read_native_source((CORE_DIR / "coffee_uart.c"))
        data = read_native_source("data_plane.cpp")
        adapter_start = uart.index("static bool steam_mode_interception_required(void) {")
        adapter_end = uart.index("\nstatic coffee_forward_result_t forward_control_frame(", adapter_start)
        input_start = uart.index("static bool forward_control_input(unsigned direction,")
        input_end = uart.index("\nstatic bool forward_read_chunk(unsigned direction,", input_start)
        data_start = data.index('extern "C" bool coffee_data_plane_steam_water_ready(')
        data_end = data.index('\nextern "C" bool coffee_data_plane_brew_flush_override(', data_start)
        template = ROOT / "tools/native_transport/test_steam_water_forwarding.cpp"
        witness = template.read_text(encoding="utf-8")
        for marker, body in (("/* INSERT_UART_ADAPTER */", uart[adapter_start:adapter_end]),
                             ("/* INSERT_FORWARD_INPUT */", uart[input_start:input_end]),
                             ("/* INSERT_DATA_PLANE */", data[data_start:data_end])):
            self.assertEqual(witness.count(marker), 1)
            witness = witness.replace(marker, body)
        with tempfile.TemporaryDirectory(prefix="coffee-steam-forwarding-") as directory:
            path = Path(directory) / "steam_forwarding.cpp"
            binary = Path(directory) / "steam_forwarding"
            core_object = Path(directory) / "control_core.o"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([c_compiler, "-std=c99", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), "-c", str(CORE_DIR / "control_core.c"),
                "-o", str(core_object)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            built = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra",
                "-Werror", "-Wno-missing-field-initializers", "-I", str(CORE_DIR), str(path), str(core_object),
                "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True, capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("PASS production steam water framing", completed.stdout)

    def test_steam_mode_edges_and_gap_reset_clear_both_graph_histories(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        uart_source = read_native_source((CORE_DIR / "coffee_uart.c"))
        state_start = source.index("struct TelemetryState {")
        state_struct_end = source.index("\n};", state_start) + len("\n};")
        state_end = source.index("\nvoid heater_prune", state_struct_end)
        timer_start = source.index(
            "\nstatic void telemetry_reset_native_shot_timer", state_struct_end)
        state_code = source[state_start:state_struct_end] + \
            source[timer_start:state_end]
        heater_start = source.index("\nvoid heater_add", state_end)
        heater_end = source.index("\nvoid graph_add", heater_start)
        heater_code = source[heater_start:heater_end]
        adc_start = source.index("int adc_value(")
        adc_end = source.index("\nstruct TemperatureDisplayProfile", adc_start)
        adc_code = source[adc_start:adc_end]
        profile_start = source.index("struct TemperatureDisplayProfile {")
        profile_end = source.index("\nstruct TelemetryState {", profile_start)
        profile_code = source[profile_start:profile_end]
        parse_start = source.index("bool parse_gicar(")
        parse_end = source.index("\nvoid process_telemetry_record", parse_start)
        parse_code = source[parse_start:parse_end]
        process_start = source.index("void process_telemetry_record(", parse_end)
        process_end = source.index("\nvoid process_telemetry_input", process_start)
        process_code = source[process_start:process_end]
        lifecycle_start = source.index(
            'extern "C" void coffee_data_plane_stop_input_run_begin(')
        lifecycle_end = source.index(
            '\nextern "C" bool coffee_data_plane_machine_events(', lifecycle_start)
        lifecycle_api = source[lifecycle_start:lifecycle_end]
        request_start = uart_source.index("static void request_workers_stop(void) {")
        request_end = uart_source.index("\nstatic void mark_worker_fault(", request_start)
        request_stop_code = uart_source[request_start:request_end]
        witness = r'''
#include "data_plane.h"
#include "gicar_egress_parser.hpp"
#include "brew_observations.hpp"
#include "coffee_ble.h"
#include "brew_runtime.h"
#include "brew_safety.h"
#include "shot_recorder.h"
#include "builtin_protocol.h"
#include "bookoo_scale_timer.h"
#include "pump_flow_model.hpp"
#include "pump_strength_state.hpp"
#include "pump_strength_state.hpp"
#include <array>
#include <cassert>
#include <cmath>
#include <climits>
#include <cstdint>
#include <cstring>
struct BrewPumpDecisionScratch;
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *output) {
    if (output == nullptr) return false;
    *output = {};
    return true;
}
struct TelemetryBrewLifecycleInput {
    uint8_t kind;
    uint8_t terminal_status;
    uint8_t thermal_close_reason;
    uint8_t reserved;
    uint64_t at_us;
};
''' + telemetry_test_constants(source) + r'''
int s_lock = 0;
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
coffee_pump_strength_state_t s_pump_strength = {};
coffee_pump_flow_model_t s_pump_flow_model = {};
coffee_pump_flow_learning_state_t s_pump_flow_learning_state = {};
char s_pump_flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
uint32_t s_pump_flow_learning_completed_revision = UINT32_MAX;
coffee_pump_flow_shot_fit_t s_pump_flow_completed_fit = {};
uint32_t s_pump_flow_model_revision = 0;
char s_runtime_id[64] = "runtime-a";
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
uint32_t cache_lock_entries = 0;
float s_target_c = 94.0f;
float s_steam_target_c = 140.0f;
struct FakeCoffeeUart {
    bool start_committed;
    bool stop_requested;
    uint8_t async_fault;
    uint32_t run_generation;
    uint32_t worker_errors;
    void *control_events;
} coffee_uart = {};
void test_port_enter(int *) { ++cache_lock_entries; }
#define portENTER_CRITICAL(lock) test_port_enter(lock)
#define portEXIT_CRITICAL(lock) ((void)(lock))
uint64_t now_us();
static void request_workers_stop(void);
void state_lock() {}
void state_unlock() {}
void control_revoke_all(const char *, const char *) {}
void pump_strength_notify_worker() {}
void coffee_data_plane_control_owner_wake() {}
void xEventGroupSetBits(void *, uint32_t) {}
#define COFFEE_EVENT_WORKERS_STOP 1U
''' + adc_code + profile_code + state_code + heater_code + parse_code + r'''
uint64_t current_now_us = 0;
uint64_t now_us() { return current_now_us; }
''' + process_code + lifecycle_api + request_stop_code + r'''
static std::array<uint8_t, 18> gicar_frame(uint8_t flags) {
    std::array<uint8_t, 18> frame = {};
    frame[0] = 0x81;
    frame[1] = flags;
    frame[8] = 0x02;
    frame[9] = 0x55;
    frame[10] = 0x7f;
    unsigned sum = 0;
    for (size_t i = 0; i < 17; ++i) sum += frame[i];
    frame[17] = static_cast<uint8_t>(sum & 0x7f);
    return frame;
}
static std::array<uint8_t, 5> lcc_frame(uint8_t control_b) {
    std::array<uint8_t, 5> frame = {0x80, 0x00, control_b, 0x00, 0x00};
    unsigned sum = 0;
    for (size_t i = 0; i < 4; ++i) sum += frame[i];
    frame[4] = static_cast<uint8_t>(sum & 0x7f);
    return frame;
}
static bool parse_lcc_frame(TelemetryState *state,
                            const std::array<uint8_t, 5> &frame,
                            uint64_t at) {
    return parse_lcc(state, frame.data(), frame.size(), at);
}
static uint32_t capture_sequence = 0;
static void process_bytes(TelemetryState *state, uint8_t direction,
                          const uint8_t *bytes, size_t length, uint64_t at,
                          uint8_t origin = COFFEE_ORIGIN_MIRRORED,
                          uint8_t flags = COFFEE_CAPTURE_COMPLETE,
                          uint32_t sequence_override = 0,
                          bool egress_admitted = false,
                          uint64_t now_override = 0) {
    coffee_capture_record_t record = {};
    record.sequence = sequence_override != 0 ? sequence_override :
        capture_sequence + 1U;
    capture_sequence = record.sequence;
    record.origin = origin;
    record.direction = direction;
    record.flags = flags;
    record.length = static_cast<uint16_t>(length);
    record.rx_read_us = at;
    record.timing_flags = COFFEE_TIMING_RX;
    if (egress_admitted) {
        record.tx_fifo_enqueued = static_cast<uint16_t>(length);
        record.tx_fifo_enqueued_us = at;
        record.timing_flags |= COFFEE_TIMING_TX_ENQUEUE;
    }
    if (state->cleaning.active)
        current_now_us = now_override != 0 ? now_override : at;
    memcpy(record.bytes, bytes, length);
    process_telemetry_record(state, record);
}
static void process_lcc(TelemetryState *state,
                        const std::array<uint8_t, 5> &frame,
                        uint64_t at, uint8_t origin = COFFEE_ORIGIN_MIRRORED) {
    process_bytes(state, COFFEE_DIR_LCC_TO_GICAR, frame.data(), frame.size(),
                  at, origin);
}
static void process_gicar(TelemetryState *state,
                          const std::array<uint8_t, 18> &frame,
                          uint64_t at, uint8_t origin = COFFEE_ORIGIN_MIRRORED,
                          bool egress_admitted = false,
                          bool update_now = false) {
    if (update_now) current_now_us = at;
    process_bytes(state, COFFEE_DIR_GICAR_TO_LCC, frame.data(), frame.size(),
                  at, origin, COFFEE_CAPTURE_COMPLETE, 0, egress_admitted);
}
static void process_control_lcc(TelemetryState *state,
                                const std::array<uint8_t, 5> &original,
                                const std::array<uint8_t, 5> &output,
                                uint64_t at) {
    coffee_capture_record_t record = {};
    record.sequence = ++capture_sequence;
    record.direction = COFFEE_DIR_LCC_TO_GICAR;
    record.origin = COFFEE_ORIGIN_CONTROL;
    record.flags = COFFEE_CAPTURE_COMPLETE;
    record.length = original.size();
    record.record_type = 1;
    record.output_length = output.size();
    record.rx_read_us = at;
    record.tx_fifo_enqueued = output.size();
    record.tx_fifo_enqueued_us = at;
    record.timing_flags = COFFEE_TIMING_RX | COFFEE_TIMING_TX_ENQUEUE;
    memcpy(record.bytes, original.data(), original.size());
    memcpy(record.output_bytes, output.data(), output.size());
    current_now_us = at;
    process_telemetry_record(state, record);
}
struct ShotEventLog { uint8_t types[16]; size_t count; };
static bool capture_shot_event(void *context, coffee_shot_event_t *event,
                               uint32_t *loss_generation) {
    ShotEventLog *log = static_cast<ShotEventLog *>(context);
    if (log->count < sizeof(log->types))
        log->types[log->count++] = event->type;
    if (loss_generation != nullptr) *loss_generation = 0;
    return true;
}
static bool make_cleaning_test_start(void *, uint64_t at,
                                    coffee_shot_start_t *start) {
    memset(start, 0, sizeof(*start));
    strcpy(start->id, "cleaning-shot");
    strcpy(start->recipe_id, "unspecified");
    strcpy(start->runtime_id, "runtime-test");
    strcpy(start->firmware_revision, "fw-test");
    strcpy(start->profile_revision, "profile-test");
    start->recipe_revision = 1;
    start->start_monotonic_us = at;
    return true;
}
static uint64_t observed_frame_start_us = 0;
static uint64_t observed_final_chunk_us = 0;
static uint8_t observed_frame_length = 0;
static void observe_frame_time(const uint8_t *, uint8_t length, uint64_t start,
                               const coffee_capture_record_t *record) {
    observed_frame_start_us = start;
    observed_final_chunk_us = record->rx_read_us;
    observed_frame_length = length;
}
int main() {
    TelemetryState state = {};
    coffee_shot_live_summary_t timer_live = {};
    timer_live.start_monotonic_us = 5000000;
    state.native_shot_start_us = 5000000;
    state.native_shot_stop_us = 6000000;
    assert(telemetry_machine_stop_observed(&state, &timer_live));
    state.native_shot_start_us = 0;
    state.native_shot_stop_us = 0;
    assert(state.steam_mode_known && !state.steam_mode);
    assert(state.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW);
    assert(state.steam_mode_on_us == 0);
    const uint32_t initial_graph_epoch = state.graph_epoch;

    // Fragmented raw frames retain the first and final chunk timestamps.
    TelemetryState fragmented = {};
    fragmented.machine_event_callback = observe_frame_time;
    auto fragmented_frame = gicar_frame(0);
    coffee_capture_record_t first_chunk = {};
    first_chunk.rx_read_us = 100;
    fragmented.capture_record = &first_chunk;
    feed_gicar(&fragmented, fragmented_frame.data(), 7, 100);
    coffee_capture_record_t final_chunk = {};
    final_chunk.rx_read_us = 250;
    fragmented.capture_record = &final_chunk;
    feed_gicar(&fragmented, fragmented_frame.data() + 7, 11, 250);
    assert(observed_frame_length == 18);
    assert(observed_frame_start_us == 100);
    assert(observed_final_chunk_us == 250);
    TelemetryState fragmented_lcc = {};
    fragmented_lcc.machine_event_callback = observe_frame_time;
    auto fragmented_command = lcc_frame(0x08);
    coffee_capture_record_t lcc_first_chunk = {};
    lcc_first_chunk.rx_read_us = 300;
    fragmented_lcc.capture_record = &lcc_first_chunk;
    feed_lcc(&fragmented_lcc, fragmented_command.data(), 2, 300);
    coffee_capture_record_t lcc_final_chunk = {};
    lcc_final_chunk.rx_read_us = 450;
    fragmented_lcc.capture_record = &lcc_final_chunk;
    feed_lcc(&fragmented_lcc, fragmented_command.data() + 2, 3, 450);
    assert(observed_frame_length == 5);
    assert(observed_frame_start_us == 300);
    assert(observed_final_chunk_us == 450);

    state.graph_count = 2;
    state.graph[0] = 900;
    state.heater_graph[0] = 50;
    reset_steam_mode_after_gap(&state, 0);
    assert(state.graph_count == 0 && state.graph[0] == kNoGraphPoint &&
           state.heater_graph[0] == kNoGraphPoint);
    assert(state.graph_epoch == initial_graph_epoch + 1);

    // Invalid frames cannot toggle or arm the mode detector.
    auto bad_checksum = gicar_frame(0x10);
    bad_checksum[17] ^= 1;
    assert(!parse_gicar(&state, bad_checksum.data(), 500000));
    auto bad_adc = gicar_frame(0x10);
    bad_adc[8] = 0x80;
    unsigned bad_sum = 0;
    for (size_t i = 0; i < 17; ++i) bad_sum += bad_adc[i];
    bad_adc[17] = static_cast<uint8_t>(bad_sum & 0x7f);
    assert(!parse_gicar(&state, bad_adc.data(), 750000));
    assert(!state.steam_mode && !state.steam_button_armed);

    // A press already held at startup is ignored until a valid release.
    auto frame = gicar_frame(0x10);
    assert(parse_gicar(&state, frame.data(), 1000000));
    assert(parse_gicar(&state, frame.data(), 1100000));
    assert(!state.steam_mode);
    frame = gicar_frame(0);
    assert(parse_gicar(&state, frame.data(), 1200000));
    assert(state.steam_button_armed);

    state.graph_count = 3;
    state.graph[0] = 900;
    state.graph[1] = 910;
    state.graph[2] = 920;
    state.heater_graph[0] = 0;
    state.heater_graph[1] = 50;
    state.heater_graph[2] = 100;
    const uint32_t brew_graph_epoch = state.graph_epoch;

    frame = gicar_frame(0x10);
    assert(parse_gicar(&state, frame.data(), 2000000));
    assert(state.steam_mode_known && state.steam_mode);
    assert(state.steam_mode_on_us == 2000000);
    assert(state.graph_epoch == brew_graph_epoch + 1);
    assert(state.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE);
    assert(state.graph_count == 0);
    assert(state.graph[0] == kNoGraphPoint && state.heater_graph[0] == kNoGraphPoint);
    assert(parse_gicar(&state, frame.data(), 2100000));
    assert(state.steam_mode);
    assert(state.steam_mode_on_us == 2000000);

    // A release followed by another press exits steam and restores brew mode.
    frame = gicar_frame(0);
    assert(parse_gicar(&state, frame.data(), 2200000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&state, frame.data(), 3000000));
    assert(!state.steam_mode && state.steam_mode_known);
    assert(state.steam_mode_on_us == 0);
    assert(state.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE);
    assert(state.graph_count == 0);

    // A stale gap resets the baseline to brew and disarms until release.
    frame = gicar_frame(0);
    assert(parse_gicar(&state, frame.data(), 3100000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&state, frame.data(), 4000000));
    assert(state.steam_mode);
    assert(state.steam_mode_on_us == 4000000);
    state.graph_count = 3;
    state.graph[0] = 1260;
    state.heater_graph[0] = 25;
    assert(parse_gicar(&state, frame.data(), 10000000));
    assert(state.steam_mode_known && !state.steam_mode);
    assert(state.steam_mode_on_us == 0);
    assert(state.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW);
    assert(state.graph_count == 0 && state.graph[0] == kNoGraphPoint &&
           state.heater_graph[0] == kNoGraphPoint);
    assert(parse_gicar(&state, frame.data(), 10100000));
    assert(!state.steam_mode);
    frame = gicar_frame(0);
    assert(parse_gicar(&state, frame.data(), 10200000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&state, frame.data(), 11000000));
    assert(state.steam_mode);
    assert(state.steam_mode_on_us == 11000000);

    // A queue drop under five seconds still invalidates mode and partial frames.
    state.gicar_length = 5;
    state.lcc_length = 3;
    state.graph_count = 2;
    state.graph[0] = 1260;
    state.heater_graph[0] = 50;
    assert(telemetry_apply_drop_count(&state, 1, 11500000));
    assert(!state.steam_mode &&
           state.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW);
    assert(state.gicar_length == 0 && state.lcc_length == 0 && state.graph_count == 0);
    assert(!state.steam_button_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&state, frame.data(), 11400000));
    assert(!state.steam_button_armed &&
           "a pre-drop queued release cannot rearm the mode detector");
    assert(parse_gicar(&state, frame.data(), 11600000));
    assert(state.steam_button_armed);
    frame = gicar_frame(0x10);
    assert(parse_gicar(&state, frame.data(), 12000000));
    assert(state.steam_mode);

    // LCC pump inference requires a clean OFF observation, then an OFF->ON
    // edge in a fully validated mirrored 5-byte frame.
    TelemetryState pump = {};
    auto pump_on = lcc_frame(0x10);
    process_lcc(&pump, pump_on, 100000);
    assert(!pump.lcc_pump_edge_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&pump, frame.data(), 200000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&pump, frame.data(), 300000));
    assert(pump.steam_mode);
    assert(pump.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE);
    assert(!pump.lcc_pump_edge_armed);

    // Heater, LED, and output-0x20 changes with pump bit clear are not exits.
    auto pump_off_other_outputs = lcc_frame(0x2f);
    process_lcc(&pump, pump_off_other_outputs, 400000);
    assert(pump.lcc_pump_edge_armed && pump.steam_mode);
    process_lcc(&pump, lcc_frame(0x2d), 500000);
    assert(pump.steam_mode);

    // Checksum, high-bit payload, header, and length failures cannot exit or
    // consume the armed edge. A matching checksum alone is insufficient.
    auto bad_lcc_checksum = lcc_frame(0x10);
    bad_lcc_checksum[4] ^= 1;
    assert(!parse_lcc(&pump, bad_lcc_checksum.data(), 5, 600000));
    auto high_bit_lcc = lcc_frame(0x90);
    assert(!parse_lcc(&pump, high_bit_lcc.data(), 5, 700000));
    auto wrong_header_lcc = lcc_frame(0x10);
    wrong_header_lcc[0] = 0x81;
    unsigned wrong_header_sum = 0;
    for (size_t i = 0; i < 4; ++i) wrong_header_sum += wrong_header_lcc[i];
    wrong_header_lcc[4] = static_cast<uint8_t>(wrong_header_sum & 0x7f);
    assert(!parse_lcc(&pump, wrong_header_lcc.data(), 5, 800000));
    assert(!parse_lcc(&pump, pump_on.data(), 4, 900000));
    assert(pump.steam_mode && pump.lcc_pump_edge_armed);

    // Generated commands never feed the telemetry parser.
    process_lcc(&pump, pump_on, 1000000, COFFEE_ORIGIN_GENERATED);
    assert(pump.steam_mode && pump.lcc_pump_edge_armed);

    // Split mirrored records cannot trigger until all five validated bytes
    // arrive; the actual pump edge exits and clears both graph histories.
    pump.graph_count = 2;
    pump.graph[0] = 900;
    pump.heater_graph[0] = 50;
    process_lcc(&pump, lcc_frame(0x2f), 1100000);
    assert(pump.steam_mode && pump.lcc_length == 0);
    auto split_pump_on = lcc_frame(0x3f);
    coffee_capture_record_t first_half = {};
    first_half.origin = COFFEE_ORIGIN_MIRRORED;
    first_half.direction = COFFEE_DIR_LCC_TO_GICAR;
    first_half.length = 2;
    first_half.rx_read_us = 1200000;
    memcpy(first_half.bytes, split_pump_on.data(), 2);
    process_telemetry_record(&pump, first_half);
    assert(pump.steam_mode && pump.lcc_length == 2);
    coffee_capture_record_t second_half = {};
    second_half.origin = COFFEE_ORIGIN_MIRRORED;
    second_half.direction = COFFEE_DIR_LCC_TO_GICAR;
    second_half.length = 3;
    second_half.rx_read_us = 1300000;
    memcpy(second_half.bytes, split_pump_on.data() + 2, 3);
    process_telemetry_record(&pump, second_half);
    assert(pump.steam_mode && pump.steam_pump_pending);
    assert(!observe_lcc_pump_command(&pump, true, 3299999));
    assert(!observe_lcc_pump_command(&pump, true, 3300000));
    assert(pump.steam_mode && pump.graph_count == 2);
    assert(observe_lcc_pump_command(&pump, true, 3300001));
    assert(!pump.steam_mode && pump.steam_mode_known);
    assert(pump.steam_mode_source ==
           COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT);
    auto brew_profile = temperature_display_profile(94.0f,
        pump.steam_mode_known, pump.steam_mode);
    assert(brew_profile.effective_target_c == 94.0f &&
           brew_profile.display_offset_c == 10.0f);
    assert(pump.graph_count == 0 && pump.graph[0] == kNoGraphPoint &&
           pump.heater_graph[0] == kNoGraphPoint);
    assert(!pump.steam_button_armed && !pump.lcc_pump_edge_armed);

    // Repeated held pump frames in brew do not reset newly collected history
    // or replace the source. A held steam-button level cannot re-enter either.
    pump.graph_count = 1;
    pump.graph[0] = 910;
    process_lcc(&pump, lcc_frame(0x3f), 1400000);
    assert(!pump.steam_mode && pump.graph_count == 1 && pump.graph[0] == 910);
    frame = gicar_frame(0x10);
    assert(parse_gicar(&pump, frame.data(), 1500000));
    assert(!pump.steam_mode && !pump.steam_button_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&pump, frame.data(), 1600000));
    assert(pump.steam_button_armed);
    frame = gicar_frame(0x10);
    assert(parse_gicar(&pump, frame.data(), 1700000));
    assert(pump.steam_mode && pump.steam_mode_source ==
           COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE);

    // Drop reset disarms both edges. An old queued pump-OFF sample cannot arm;
    // only a clean OFF observed at/after the reset cutoff can precede an exit.
    assert(telemetry_apply_drop_count(&pump, 1, 2000000));
    assert(!pump.lcc_pump_edge_armed && !pump.steam_button_armed);
    auto post_gap_off = lcc_frame(0x2f);
    process_bytes(&pump, COFFEE_DIR_LCC_TO_GICAR,
                  post_gap_off.data(), 2, 2010000);
    assert(pump.lcc_length == 2);
    process_bytes(&pump, COFFEE_DIR_LCC_TO_GICAR,
                  post_gap_off.data() + 2, 3, 1990000);
    assert(pump.lcc_length == 0 && !pump.lcc_pump_edge_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&pump, frame.data(), 2050000));
    assert(pump.steam_button_armed);
    frame = gicar_frame(0x10);
    assert(parse_gicar(&pump, frame.data(), 1990000));
    assert(!pump.steam_mode && pump.steam_button_armed);
    frame = gicar_frame(0x10);
    assert(parse_gicar(&pump, frame.data(), 2060000) && pump.steam_mode);
    process_lcc(&pump, pump_off_other_outputs, 1600000);
    assert(!pump.lcc_pump_edge_armed);
    assert(parse_lcc_frame(&pump, pump_on, 2070000));
    assert(pump.steam_mode && !pump.lcc_pump_edge_armed);
    assert(parse_lcc_frame(&pump, pump_off_other_outputs, 2080000));
    assert(pump.lcc_pump_edge_armed && pump.steam_mode);
    assert(parse_lcc_frame(&pump, pump_on, 1990000));
    assert(pump.steam_mode && pump.lcc_pump_edge_armed);
    assert(parse_lcc_frame(&pump, pump_on, 2090000));
    assert(pump.steam_mode);
    assert(observe_lcc_pump_command(&pump, true, 4090001));
    assert(!pump.steam_mode && pump.steam_mode_source ==
           COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT);

    // A genuine Gicar release observed before the pump edge stays armed; the
    // pump exit itself must neither discard nor fabricate that edge.
    TelemetryState released_before_pump = {};
    frame = gicar_frame(0);
    assert(parse_gicar(&released_before_pump, frame.data(), 100000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&released_before_pump, frame.data(), 1000000));
    assert(released_before_pump.steam_mode &&
           !released_before_pump.steam_button_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&released_before_pump, frame.data(), 1100000));
    assert(released_before_pump.steam_button_armed);
    assert(parse_lcc_frame(&released_before_pump, pump_off_other_outputs, 1200000));
    assert(parse_lcc_frame(&released_before_pump, pump_on, 1300000));
    assert(released_before_pump.steam_mode);
    assert(observe_lcc_pump_command(&released_before_pump, true, 3300001));
    assert(!released_before_pump.steam_mode &&
           released_before_pump.steam_button_armed);
    frame = gicar_frame(0x10);
    assert(parse_gicar(&released_before_pump, frame.data(), 1400000));
    assert(released_before_pump.steam_mode &&
           released_before_pump.steam_mode_source ==
               COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE);

    // A stale Gicar gap resets pump arming as well as button arming.
    TelemetryState stale = {};
    frame = gicar_frame(0);
    assert(parse_gicar(&stale, frame.data(), 100000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&stale, frame.data(), 200000) && stale.steam_mode);
    assert(parse_lcc_frame(&stale, pump_off_other_outputs, 300000));
    assert(stale.lcc_pump_edge_armed);
    assert(parse_gicar(&stale, frame.data(), 6000000));
    assert(!stale.steam_mode && !stale.lcc_pump_edge_armed);
    assert(parse_lcc_frame(&stale, pump_off_other_outputs, 5900000));
    assert(!stale.lcc_pump_edge_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&stale, frame.data(), 6100000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&stale, frame.data(), 6200000) && stale.steam_mode);
    assert(parse_lcc_frame(&stale, pump_on, 6300000));
    assert(stale.steam_mode && !stale.lcc_pump_edge_armed);
    assert(parse_lcc_frame(&stale, pump_off_other_outputs, 6400000));
    assert(parse_lcc_frame(&stale, pump_on, 5900000));
    assert(stale.steam_mode && stale.lcc_pump_edge_armed);
    assert(parse_lcc_frame(&stale, pump_on, 6500000));
    assert(stale.steam_mode);
    assert(observe_lcc_pump_command(&stale, true, 8500001));
    assert(!stale.steam_mode && stale.steam_mode_source ==
           COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT);

    // An LCC record can be the first valid observation after a stale interval;
    // its OFF/ON level must not exit the previous steam estimate.
    TelemetryState lcc_stale = {};
    frame = gicar_frame(0);
    assert(parse_gicar(&lcc_stale, frame.data(), 100000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&lcc_stale, frame.data(), 200000) && lcc_stale.steam_mode);
    process_lcc(&lcc_stale, pump_off_other_outputs, 300000);
    assert(lcc_stale.lcc_pump_edge_armed);
    process_lcc(&lcc_stale, pump_on, 6000000);
    assert(!lcc_stale.steam_mode &&
           lcc_stale.steam_mode_source == COFFEE_STEAM_MODE_SOURCE_ASSUMED_BREW);
    assert(!lcc_stale.lcc_pump_edge_armed);
    process_lcc(&lcc_stale, pump_off_other_outputs, 5900000);
    assert(!lcc_stale.lcc_pump_edge_armed);
    frame = gicar_frame(0);
    assert(parse_gicar(&lcc_stale, frame.data(), 6100000));
    frame = gicar_frame(0x10);
    assert(parse_gicar(&lcc_stale, frame.data(), 6200000) && lcc_stale.steam_mode);
    process_lcc(&lcc_stale, pump_on, 6300000);
    assert(lcc_stale.steam_mode && !lcc_stale.lcc_pump_edge_armed);
    process_lcc(&lcc_stale, pump_off_other_outputs, 6400000);
    process_lcc(&lcc_stale, pump_on, 6500000);
    assert(lcc_stale.steam_mode);
    process_lcc(&lcc_stale, pump_on, 8500000);
    assert(lcc_stale.steam_mode);
    process_lcc(&lcc_stale, pump_on, 8500001);
    assert(!lcc_stale.steam_mode && lcc_stale.steam_mode_source ==
           COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT);

    // A Gicar release split across a stale boundary cannot arm a later button
    // press; feed_gicar must discard the prefix before appending the suffix.
    TelemetryState gicar_partial_stale = {};
    auto gicar_release = gicar_frame(0);
    process_gicar(&gicar_partial_stale, gicar_release, 1000000);
    auto split_release = gicar_frame(0);
    process_bytes(&gicar_partial_stale, COFFEE_DIR_GICAR_TO_LCC,
                  split_release.data(), 8, 1100000);
    assert(gicar_partial_stale.gicar_length == 8);
    process_bytes(&gicar_partial_stale, COFFEE_DIR_GICAR_TO_LCC,
                  split_release.data() + 8, 10, 7000000);
    assert(gicar_partial_stale.gicar_length == 0 &&
           !gicar_partial_stale.steam_button_armed);
    frame = gicar_frame(0x10);
    process_gicar(&gicar_partial_stale, frame, 7200000);
    assert(!gicar_partial_stale.steam_mode &&
           !gicar_partial_stale.steam_button_armed);
    process_gicar(&gicar_partial_stale, gicar_release, 7300000);
    process_gicar(&gicar_partial_stale, frame, 7400000);
    assert(gicar_partial_stale.steam_mode);

    // An LCC OFF prefix is likewise discarded when the suffix arrives after
    // stale rebaseline; only a new complete OFF/ON pair exits the new steam.
    TelemetryState lcc_partial_stale = {};
    process_gicar(&lcc_partial_stale, gicar_release, 1000000);
    frame = gicar_frame(0x10);
    process_gicar(&lcc_partial_stale, frame, 1100000);
    assert(lcc_partial_stale.steam_mode);
    auto lcc_off = lcc_frame(0x2f);
    process_bytes(&lcc_partial_stale, COFFEE_DIR_LCC_TO_GICAR,
                  lcc_off.data(), 2, 1200000);
    assert(lcc_partial_stale.lcc_length == 2);
    process_bytes(&lcc_partial_stale, COFFEE_DIR_LCC_TO_GICAR,
                  lcc_off.data() + 2, 3, 7000000);
    assert(lcc_partial_stale.lcc_length == 0 &&
           !lcc_partial_stale.steam_mode &&
           !lcc_partial_stale.lcc_pump_edge_armed);
    process_gicar(&lcc_partial_stale, gicar_release, 7100000);
    frame = gicar_frame(0x10);
    process_gicar(&lcc_partial_stale, frame, 7200000);
    assert(lcc_partial_stale.steam_mode);
    process_lcc(&lcc_partial_stale, pump_on, 7300000);
    assert(lcc_partial_stale.steam_mode &&
           !lcc_partial_stale.lcc_pump_edge_armed);
    process_lcc(&lcc_partial_stale, pump_off_other_outputs, 7400000);
    process_lcc(&lcc_partial_stale, pump_on, 7500000);
    assert(lcc_partial_stale.steam_mode);
    process_lcc(&lcc_partial_stale, pump_on, 9500001);
    assert(!lcc_partial_stale.steam_mode &&
           lcc_partial_stale.steam_mode_source ==
               COFFEE_STEAM_MODE_SOURCE_LCC_CONTROL_B_0X10_PUMP_EXIT);

    // A continuously fresh water hold never counts toward the stock pump exit.
    // After release, a new OFF/ON pair retains the ordinary two-second rule.
    TelemetryState held_water = {};
    set_steam_mode(&held_water, true, true,
                   COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE, 1000000);
    held_water.brew_input.steam_mode_known = 1;
    held_water.brew_input.steam_mode = 1;
    held_water.brew_input.hot_water_button = 1;
    for (uint64_t at = 1000000; at <= 5000000; at += 100000) {
        held_water.brew_input.hot_water_button_rx_us = at;
        assert(!observe_lcc_pump_command(&held_water, true, at));
        assert(held_water.steam_mode && !held_water.steam_pump_pending);
    }
    held_water.brew_input.hot_water_button = 0;
    assert(!observe_lcc_pump_command(&held_water, true, 5100000));
    assert(!observe_lcc_pump_command(&held_water, false, 5200000));
    assert(!observe_lcc_pump_command(&held_water, true, 5300000));
    assert(observe_lcc_pump_command(&held_water, true, 7300001));
    assert(!held_water.steam_mode);

    // Short pulses never accumulate; OFF resets the entire duration. Time zero
    // is a valid start, and the threshold is strictly greater than two seconds.
    TelemetryState pulses = {};
    set_steam_mode(&pulses, true, true,
                   COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE, 0);
    assert(!observe_lcc_pump_command(&pulses, false, 0));
    assert(!observe_lcc_pump_command(&pulses, true, 0));
    assert(!observe_lcc_pump_command(&pulses, true, 1999999));
    assert(!observe_lcc_pump_command(&pulses, false, 2000000));
    assert(!observe_lcc_pump_command(&pulses, true, 2100000));
    assert(!observe_lcc_pump_command(&pulses, true, 4100000));
    assert(pulses.steam_mode);
    assert(observe_lcc_pump_command(&pulses, true, 4100001));
    assert(!pulses.steam_mode);
    assert(pulses.steam_mode_on_us == 0);
    set_steam_mode(&pulses, true, true,
                   COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE, 4500000);
    assert(!observe_lcc_pump_command(&pulses, true, 5000000));
    assert(!observe_lcc_pump_command(&pulses, false, 5100000));
    assert(!observe_lcc_pump_command(&pulses, true, 5200000));
    reset_steam_mode_after_gap(&pulses, 6000000);
    assert(!pulses.steam_pump_pending && !pulses.lcc_pump_edge_armed);
    set_steam_mode(&pulses, true, true,
                   COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE, 7000000);
    assert(!observe_lcc_pump_command(&pulses, true, 8000000));
    assert(pulses.steam_mode);

    state.gicar_length = 4;
    state.graph_count = 1;
    state.graph[0] = 1270;
    assert(!telemetry_apply_drop_count(&state, 1, 12100000));
    assert(state.steam_mode && state.gicar_length == 4 && state.graph_count == 1);

    // A run transition clears both native parser prefixes and admits only
    // post-boundary records with real RX timestamps and post-cutoff sequence.
    TelemetryState run_boundary = {};
    const auto old_gicar = gicar_frame(0);
    const auto old_lcc = lcc_frame(0x2f);
    coffee_uart.run_generation = 16;
    coffee_uart.start_committed = true;
    coffee_uart.control_events = reinterpret_cast<void *>(1);
    coffee_data_plane_stop_input_run_begin(16, 600000, 99);
    telemetry_sync_stop_input_run(&run_boundary);
    feed_gicar(&run_boundary, old_gicar.data(), 8, 7000000);
    feed_lcc(&run_boundary, old_lcc.data(), 2, 7000100);
    assert(run_boundary.gicar_length == 8 && run_boundary.lcc_length == 2);
    run_boundary.brew_input.gicar_known = 1;
    run_boundary.brew_input.lcc_known = 1;
    run_boundary.brew_input.brew_button_rx_us = 7000000;
    current_now_us = 8000000;
    request_workers_stop();
    assert(coffee_uart.stop_requested && !coffee_uart.start_committed);
    telemetry_sync_stop_input_run(&run_boundary);
    assert(!s_brew_observations.stop_input_run_locked().run_active);
    assert(run_boundary.gicar_length == 0 && run_boundary.lcc_length == 0);
    coffee_uart.run_generation = 17;
    coffee_uart.start_committed = true;
    coffee_uart.stop_requested = false;
    coffee_uart.async_fault = 0;
    coffee_data_plane_stop_input_run_begin(17, 8000000, 100);
    telemetry_sync_stop_input_run(&run_boundary);
    assert(run_boundary.stop_input_run_active &&
           run_boundary.stop_input_run_generation == 17 &&
           run_boundary.stop_input_admission_us == 8000000);
    assert(run_boundary.gicar_length == 0 && run_boundary.lcc_length == 0);
    assert(!run_boundary.brew_input.gicar_known &&
           !run_boundary.brew_input.lcc_known &&
           run_boundary.brew_input.brew_button_rx_us == 0);

    coffee_capture_record_t queued_old = {};
    queued_old.origin = COFFEE_ORIGIN_MIRRORED;
    queued_old.direction = COFFEE_DIR_GICAR_TO_LCC;
    queued_old.length = old_gicar.size();
    queued_old.sequence = 100;
    queued_old.rx_read_us = 7000200;
    memcpy(queued_old.bytes, old_gicar.data(), old_gicar.size());
    process_telemetry_record(&run_boundary, queued_old);
    assert(!run_boundary.brew_input.gicar_known &&
           run_boundary.gicar_length == 0);

    coffee_capture_record_t gicar_suffix = {};
    gicar_suffix.origin = COFFEE_ORIGIN_MIRRORED;
    gicar_suffix.direction = COFFEE_DIR_GICAR_TO_LCC;
    gicar_suffix.length = old_gicar.size() - 8;
    gicar_suffix.sequence = 101;
    gicar_suffix.rx_read_us = 8000100;
    memcpy(gicar_suffix.bytes, old_gicar.data() + 8, gicar_suffix.length);
    process_telemetry_record(&run_boundary, gicar_suffix);
    coffee_capture_record_t lcc_suffix = {};
    lcc_suffix.origin = COFFEE_ORIGIN_MIRRORED;
    lcc_suffix.direction = COFFEE_DIR_LCC_TO_GICAR;
    lcc_suffix.length = old_lcc.size() - 2;
    lcc_suffix.sequence = 102;
    lcc_suffix.rx_read_us = 8000200;
    memcpy(lcc_suffix.bytes, old_lcc.data() + 2, lcc_suffix.length);
    process_telemetry_record(&run_boundary, lcc_suffix);
    assert(!run_boundary.brew_input.gicar_known &&
           !run_boundary.brew_input.lcc_known &&
           run_boundary.gicar_length == 0 && run_boundary.lcc_length == 0);

    coffee_capture_record_t missing_rx = {};
    missing_rx.origin = COFFEE_ORIGIN_MIRRORED;
    missing_rx.direction = COFFEE_DIR_GICAR_TO_LCC;
    missing_rx.length = old_gicar.size();
    missing_rx.sequence = 103;
    memcpy(missing_rx.bytes, old_gicar.data(), old_gicar.size());
    const uint32_t gap_before_missing_rx =
        run_boundary.brew_input.telemetry_gap_generation;
    process_telemetry_record(&run_boundary, missing_rx);
    assert(run_boundary.brew_input.telemetry_gap_generation !=
           gap_before_missing_rx);
    assert(!run_boundary.brew_input.gicar_known);

    coffee_capture_record_t fresh_gicar = queued_old;
    fresh_gicar.sequence = 104;
    fresh_gicar.rx_read_us = 8000300;
    process_telemetry_record(&run_boundary, fresh_gicar);
    coffee_capture_record_t fresh_lcc = {};
    fresh_lcc.origin = COFFEE_ORIGIN_MIRRORED;
    fresh_lcc.direction = COFFEE_DIR_LCC_TO_GICAR;
    fresh_lcc.length = old_lcc.size();
    fresh_lcc.sequence = 105;
    fresh_lcc.rx_read_us = 8000400;
    memcpy(fresh_lcc.bytes, old_lcc.data(), old_lcc.size());
    process_telemetry_record(&run_boundary, fresh_lcc);
    assert(run_boundary.brew_input.gicar_known &&
           run_boundary.brew_input.lcc_known &&
           run_boundary.brew_input.brew_button_rx_us == 8000300 &&
           run_boundary.brew_input.last_lcc_rx_us == 8000400);

    // Cleaning completion consumes only complete, fresh, ordered original
    // LCC frames, and requires both lamps on for strictly more than 2 seconds.
    TelemetryState automatic_cleaning = {};
    ShotEventLog cleaning_events = {};
    automatic_cleaning.shot_recorder.configure(
        capture_shot_event, &cleaning_events, make_cleaning_test_start, nullptr);
    automatic_cleaning.shot_display_temperature_c = 94.0f;
    automatic_cleaning.shot_display_offset_c = 0.0f;
    process_lcc(&automatic_cleaning, lcc_frame(0x13), 5000000);
    automatic_cleaning.shot_recorder.qualified_cycle(5100000, 94.0f, 0.0f,
                                                       false);
    automatic_cleaning.shot_recorder.qualified_cycle(5200000, 94.0f, 0.0f,
                                                       true);
    automatic_cleaning.shot_started_us = 5200000;
    automatic_cleaning.brew_active = 1;
    automatic_cleaning.brew_input_active = 1;
    telemetry_enter_cleaning(&automatic_cleaning, 5300000);
    assert(automatic_cleaning.cleaning.active);
    assert(automatic_cleaning.cleaning.lamps_on_since_us == 0);
    assert(automatic_cleaning.cleaning.flushes_completed == 0);
    assert(!automatic_cleaning.cleaning.flush_count_uncertain);
    assert(automatic_cleaning.cleaning.pump_level_known &&
           automatic_cleaning.cleaning.previous_pump_on);
    assert(!automatic_cleaning.shot_recorder.active());
    assert(cleaning_events.count == 2);
    assert(cleaning_events.types[0] == COFFEE_SHOT_EVENT_START);
    assert(cleaning_events.types[1] == COFFEE_SHOT_EVENT_DISCARD);
    const uint64_t both_on_since = 5400000;
    process_lcc(&automatic_cleaning, lcc_frame(0x03), both_on_since);
    assert(automatic_cleaning.cleaning.flushes_completed == 1);
    process_lcc(&automatic_cleaning, lcc_frame(0x03), both_on_since + 500000);
    assert(automatic_cleaning.cleaning.flushes_completed == 1);
    auto brew_pressed_during_cleaning = gicar_frame(0x08);
    process_gicar(&automatic_cleaning, brew_pressed_during_cleaning,
                  both_on_since + 750000, COFFEE_ORIGIN_MIRRORED, true);
    assert(automatic_cleaning.cleaning.active);
    assert(automatic_cleaning.brew_input.timer_state ==
           COFFEE_MACHINE_TIMER_CLEANING);
    process_lcc(&automatic_cleaning, lcc_frame(0x13), both_on_since + 1000000);
    process_lcc(&automatic_cleaning, lcc_frame(0x13), both_on_since + 1200000);
    assert(automatic_cleaning.cleaning.flushes_completed == 1);
    process_lcc(&automatic_cleaning, lcc_frame(0x03), both_on_since + 1500000);
    assert(automatic_cleaning.cleaning.flushes_completed == 2);
    process_lcc(&automatic_cleaning, lcc_frame(0x03), both_on_since + 2000000);
    assert(automatic_cleaning.cleaning.active);
    assert(automatic_cleaning.cleaning.lamps_on_since_us == both_on_since);
    assert(automatic_cleaning.cleaning.flushes_completed == 2);
    process_lcc(&automatic_cleaning, lcc_frame(0x03), both_on_since + 2000001);
    assert(!automatic_cleaning.cleaning.active);
    assert(automatic_cleaning.cleaning.flushes_completed == 2);
    assert(automatic_cleaning.brew_input.timer_state ==
           COFFEE_MACHINE_TIMER_WARMING);
    assert(automatic_cleaning.brew_active == -1);
    assert(automatic_cleaning.brew_input_active == -1);
    assert(!automatic_cleaning.shot_recorder.active());
    assert(cleaning_events.count == 2);
    for (size_t i = 0; i < cleaning_events.count; ++i)
        assert(cleaning_events.types[i] != COFFEE_SHOT_EVENT_TERMINAL);

    // Completion rebaselines held-high inputs. A hot-water-first chord can
    // start a second cleaning cycle, which must complete the same way.
    process_gicar(&automatic_cleaning, brew_pressed_during_cleaning,
                  both_on_since + 2100000, COFFEE_ORIGIN_MIRRORED, true);
    process_gicar(&automatic_cleaning, brew_pressed_during_cleaning,
                  both_on_since + 2200000, COFFEE_ORIGIN_MIRRORED, true);
    assert(automatic_cleaning.shot_started_us == 0);
    assert(!automatic_cleaning.shot_recorder.active());
    auto brew_released = gicar_frame(0);
    process_gicar(&automatic_cleaning, brew_released,
                  both_on_since + 2300000, COFFEE_ORIGIN_MIRRORED, true);
    auto hot_water_pressed = gicar_frame(0x20);
    process_gicar(&automatic_cleaning, hot_water_pressed,
                  both_on_since + 2400000, COFFEE_ORIGIN_MIRRORED, true);
    process_gicar(&automatic_cleaning, brew_released,
                  both_on_since + 2500000, COFFEE_ORIGIN_MIRRORED, true);
    auto next_brew_press = gicar_frame(0x08);
    process_gicar(&automatic_cleaning, next_brew_press,
                  both_on_since + 2600000, COFFEE_ORIGIN_MIRRORED, true);
    assert(automatic_cleaning.cleaning.active);
    assert(automatic_cleaning.cleaning.flushes_completed == 0);
    assert(automatic_cleaning.cleaning.flush_count_uncertain);
    assert(automatic_cleaning.shot_started_us == 0);
    assert(!automatic_cleaning.shot_recorder.active());
    assert(cleaning_events.count == 2);
    const uint64_t repeated_lamps_on_since = both_on_since + 2700000;
    for (uint64_t elapsed = 0; elapsed <= 2000000; elapsed += 500000)
        process_lcc(&automatic_cleaning, lcc_frame(0x03),
                    repeated_lamps_on_since + elapsed);
    assert(automatic_cleaning.cleaning.active);
    assert(automatic_cleaning.cleaning.lamps_on_since_us ==
           repeated_lamps_on_since);
    process_lcc(&automatic_cleaning, lcc_frame(0x03),
                repeated_lamps_on_since + 2000001);
    assert(!automatic_cleaning.cleaning.active);
    assert(cleaning_events.count == 2);
    for (size_t i = 0; i < cleaning_events.count; ++i)
        assert(cleaning_events.types[i] != COFFEE_SHOT_EVENT_TERMINAL);
    process_gicar(&automatic_cleaning, next_brew_press,
                  repeated_lamps_on_since + 2100000,
                  COFFEE_ORIGIN_MIRRORED, true);
    process_gicar(&automatic_cleaning, next_brew_press,
                  repeated_lamps_on_since + 2200000,
                  COFFEE_ORIGIN_MIRRORED, true);
    assert(automatic_cleaning.shot_started_us == 0);
    auto repeated_brew_release = gicar_frame(0);
    process_gicar(&automatic_cleaning, repeated_brew_release,
                  repeated_lamps_on_since + 2300000,
                  COFFEE_ORIGIN_MIRRORED, true);
    process_gicar(&automatic_cleaning, next_brew_press,
                  repeated_lamps_on_since + 2400000,
                  COFFEE_ORIGIN_MIRRORED, true);
    assert(automatic_cleaning.shot_started_us ==
           repeated_lamps_on_since + 2400000);
    assert(automatic_cleaning.shot_recorder.active());
    assert(cleaning_events.count == 3);
    assert(cleaning_events.types[2] == COFFEE_SHOT_EVENT_START);

    // Either lamp going off, invalid/partial or stale input, a capture gap,
    // timestamp reversal, generated output, and transformed output alone do
    // not continue or establish a completion interval.
    TelemetryState interrupted_cleaning = {};
    telemetry_enter_cleaning(&interrupted_cleaning, 30000000);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 30100000);
    process_lcc(&interrupted_cleaning, lcc_frame(0x01), 30200000);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 30300000);
    process_lcc(&interrupted_cleaning, lcc_frame(0x02), 30400000);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 30500000);
    auto cleaning_bad_lcc_checksum = lcc_frame(0x03);
    cleaning_bad_lcc_checksum[4] ^= 1;
    process_bytes(&interrupted_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  cleaning_bad_lcc_checksum.data(),
                  cleaning_bad_lcc_checksum.size(), 30600000);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 30700000);
    auto partial_lcc = lcc_frame(0x03);
    process_bytes(&interrupted_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  partial_lcc.data(), partial_lcc.size(), 30800000,
                  COFFEE_ORIGIN_MIRRORED, COFFEE_CAPTURE_PARTIAL);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 30900000);
    const uint32_t lost_sequence = capture_sequence + 2U;
    auto paired_lamps = lcc_frame(0x03);
    process_bytes(&interrupted_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  paired_lamps.data(), paired_lamps.size(), 31000000,
                  COFFEE_ORIGIN_MIRRORED, COFFEE_CAPTURE_COMPLETE,
                  lost_sequence);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 31000000);
    auto stale_lamps = lcc_frame(0x03);
    process_bytes(&interrupted_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  stale_lamps.data(), stale_lamps.size(), 31100000,
                  COFFEE_ORIGIN_MIRRORED, COFFEE_CAPTURE_COMPLETE, 0, false,
                  31600001);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 31200000);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 31200000);
    process_lcc(&interrupted_cleaning, lcc_frame(0x03), 31000000);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    auto generated_lamps = lcc_frame(0x03);
    process_bytes(&interrupted_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  generated_lamps.data(), generated_lamps.size(), 31300000,
                  COFFEE_ORIGIN_GENERATED);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    coffee_capture_record_t unsequenced_lamps = {};
    unsequenced_lamps.direction = COFFEE_DIR_LCC_TO_GICAR;
    unsequenced_lamps.origin = COFFEE_ORIGIN_MIRRORED;
    unsequenced_lamps.flags = COFFEE_CAPTURE_COMPLETE;
    unsequenced_lamps.length = paired_lamps.size();
    unsequenced_lamps.rx_read_us = 31400000;
    unsequenced_lamps.timing_flags = COFFEE_TIMING_RX;
    memcpy(unsequenced_lamps.bytes, paired_lamps.data(), paired_lamps.size());
    current_now_us = 31400000;
    process_telemetry_record(&interrupted_cleaning, unsequenced_lamps);
    assert(interrupted_cleaning.cleaning.lamps_on_since_us == 0);
    TelemetryState transformed_cleaning = {};
    telemetry_enter_cleaning(&transformed_cleaning, 40000000);
    process_control_lcc(&transformed_cleaning, lcc_frame(0x00),
                        lcc_frame(0x13), 40100000);
    assert(transformed_cleaning.cleaning.lamps_on_since_us == 0);
    assert(transformed_cleaning.cleaning.flushes_completed == 0);
    process_control_lcc(&transformed_cleaning, lcc_frame(0x13),
                        lcc_frame(0x00), 40200000);
    assert(transformed_cleaning.cleaning.lamps_on_since_us == 40200000);
    process_control_lcc(&transformed_cleaning, lcc_frame(0x03),
                        lcc_frame(0x13), 40300000);
    assert(transformed_cleaning.cleaning.flushes_completed == 1);

    TelemetryState pump_count_cleaning = {};
    telemetry_enter_cleaning(&pump_count_cleaning, 60000000);
    assert(pump_count_cleaning.cleaning.flush_count_uncertain);
    process_lcc(&pump_count_cleaning, lcc_frame(0x13), 60100000);
    assert(pump_count_cleaning.cleaning.flushes_completed == 0);
    process_lcc(&pump_count_cleaning, lcc_frame(0x13), 60200000);
    process_lcc(&pump_count_cleaning, lcc_frame(0x03), 60300000);
    assert(pump_count_cleaning.cleaning.flushes_completed == 1);
    process_lcc(&pump_count_cleaning, lcc_frame(0x03), 60400000);
    assert(pump_count_cleaning.cleaning.flushes_completed == 1);
    process_lcc(&pump_count_cleaning, lcc_frame(0x13), 60500000);
    const uint32_t pump_gap_sequence = capture_sequence + 2U;
    auto pump_off_after_gap = lcc_frame(0x03);
    process_bytes(&pump_count_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  pump_off_after_gap.data(), pump_off_after_gap.size(),
                  60600000, COFFEE_ORIGIN_MIRRORED,
                  COFFEE_CAPTURE_COMPLETE, pump_gap_sequence);
    assert(pump_count_cleaning.cleaning.flushes_completed == 1);
    assert(pump_count_cleaning.cleaning.flush_count_uncertain);
    process_lcc(&pump_count_cleaning, lcc_frame(0x13), 60700000);
    process_lcc(&pump_count_cleaning, lcc_frame(0x03), 60800000);
    assert(pump_count_cleaning.cleaning.flushes_completed == 2);
    auto generated_pump_edge = lcc_frame(0x13);
    process_bytes(&pump_count_cleaning, COFFEE_DIR_LCC_TO_GICAR,
                  generated_pump_edge.data(), generated_pump_edge.size(),
                  60900000, COFFEE_ORIGIN_GENERATED);
    process_lcc(&pump_count_cleaning, lcc_frame(0x03), 61000000);
    assert(pump_count_cleaning.cleaning.flushes_completed == 2);
    pump_count_cleaning.cleaning.flushes_completed = UINT16_MAX;
    process_lcc(&pump_count_cleaning, lcc_frame(0x13), 61100000);
    process_lcc(&pump_count_cleaning, lcc_frame(0x03), 61200000);
    assert(pump_count_cleaning.cleaning.flushes_completed == UINT16_MAX);

    TelemetryState restarted_cleaning = {};
    telemetry_enter_cleaning(&restarted_cleaning, 50000000);
    restarted_cleaning.cleaning.lamps_on_since_us = 50100000;
    restarted_cleaning.cleaning.last_original_lcc_rx_us = 50100000;
    strcpy(restarted_cleaning.brew_input.cleaning_shot_id, "discarded");
    telemetry_stop_input_boundary(&restarted_cleaning, true, 2, 3,
                                  50200000, 100);
    assert(restarted_cleaning.cleaning.active);
    assert(restarted_cleaning.cleaning.lamps_on_since_us == 0);
    assert(restarted_cleaning.cleaning.last_capture_sequence == 0);
    assert(strcmp(restarted_cleaning.brew_input.cleaning_shot_id,
                  "discarded") == 0);

    TelemetryState unchanged_run = {};
    cache_lock_entries = 0;
    telemetry_sync_stop_input_run(&unchanged_run);
    const uint32_t transition_lock_count = cache_lock_entries;
    assert(transition_lock_count == 1);
    for (int i = 0; i < 3; ++i)
        telemetry_sync_stop_input_run(&unchanged_run);
    assert(cache_lock_entries == transition_lock_count);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-steam-mode-edges-") as directory:
            path = Path(directory) / "steam_mode_edges.cpp"
            binary = Path(directory) / "steam_mode_edges"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    str(CORE_DIR / "shot_recorder.cpp"),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_stop_input_publisher_is_complete_and_rejects_paused_old_run(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        c_compiler = shutil.which("cc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        self.assertIsNotNone(c_compiler)
        source = read_native_source("data_plane.cpp")
        uart_source = read_native_source((CORE_DIR / "coffee_uart.c"))
        state_start = source.index("struct TelemetryState {")
        state_end = source.index("\nvoid graph_reset", state_start)
        state_code = source[state_start:state_end].replace(
            "static BrewObservationOwner s_brew_observations = {};", "")
        cleaning_window_start = source.index(
            "constexpr uint64_t kCleaningChordWindowUs =")
        cleaning_window_end = source.index(";", cleaning_window_start) + 1
        cleaning_window_code = source[cleaning_window_start:cleaning_window_end]
        publisher_start = source.index("void publish_shot_live_status(")
        publisher_end = source.index(
            "\nconstexpr int kPumpStrengthTaskStackBytes", publisher_start)
        publisher_code = source[publisher_start:publisher_end]
        cleaning_reset_start = source.index(
            "void telemetry_reset_cleaning_edges(")
        cleaning_reset_end = source.index(
            "\nvoid telemetry_cleaning_lcc_gap(", cleaning_reset_start)
        cleaning_reset_code = source[cleaning_reset_start:cleaning_reset_end]
        cleaning_start = source.index(
            "void telemetry_enter_cleaning(TelemetryState *state, uint64_t at) {")
        cleaning_end = source.index(
            "\nbool telemetry_observe_gicar_egress(", cleaning_start)
        cleaning_code = source[cleaning_start:cleaning_end]
        request_start = uart_source.index("static void request_workers_stop(void) {")
        request_end = uart_source.index("\nstatic void mark_worker_fault(", request_start)
        request_stop_code = uart_source[request_start:request_end]
        lifecycle_start = source.index(
            'extern "C" void coffee_data_plane_stop_input_run_begin(')
        lifecycle_end = source.index(
            '\nextern "C" bool coffee_data_plane_machine_events(', lifecycle_start)
        lifecycle_api = source[lifecycle_start:lifecycle_end]
        witness = r'''
#include "data_plane.h"
#include "gicar_egress_parser.hpp"
#include "brew_observations.hpp"
#include "coffee_ble.h"
#include "brew_runtime.h"
#include "bookoo_scale_timer.h"
#include "brew_safety.h"
#include "shot_recorder.h"
#include "pump_strength_state.hpp"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
struct BrewPumpDecisionScratch;
extern "C" void coffee_data_plane_control_owner_wake(void) {}
extern "C" bool coffee_ble_output_stop_snapshot(
        coffee_ble_output_stop_snapshot_t *output) {
    if (output == nullptr) return false;
    *output = {};
    return true;
}
int s_lock = 0;
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
coffee_pressure_status_t s_pressure_status = {};
coffee_shot_recipe_t s_live_recipe = {};
coffee_shot_recipe_t s_selected_recipe = {};
coffee_brew_request_snapshot_t s_native_request_snapshot = {};
float s_request_profile_yield_g = 0.0f;
float s_live_profile_yield_g = 0.0f;
float s_selected_profile_yield_g = 0.0f;
bool s_live_recipe_valid = false;
coffee_pump_strength_state_t s_pump_strength = {};
coffee_pump_flow_model_t s_pump_flow_model = {};
coffee_pump_flow_learning_state_t s_pump_flow_learning_state = {};
char s_pump_flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
uint32_t s_pump_flow_learning_completed_revision = UINT32_MAX;
coffee_pump_flow_shot_fit_t s_pump_flow_completed_fit = {};
uint32_t s_pump_flow_model_revision = 0;
char s_runtime_id[64] = "runtime-a";
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
struct FakeCoffeeUart {
    bool start_committed;
    bool stop_requested;
    uint8_t async_fault;
    uint32_t run_generation;
    uint32_t worker_errors;
    void *control_events;
} coffee_uart = {};
int hook_mode = 0;
int hook_entries = 0;
coffee_stop_input_snapshot_t precommit_snapshot = {};
bool precommit_copy_ok = false;
static void request_workers_stop(void);
uint64_t fake_now_us = 9999999;
void state_lock() {}
void state_unlock() {}
void control_revoke_all(const char *, const char *) {}
void pump_strength_notify_worker() {}
bool coffee_uart_control_auto_stop_cancel(uint32_t) { return true; }
unsigned brew_timer_event_count = 0;
coffee_bookoo_timer_event_t last_brew_timer_event = {};
bool coffee_ble_brew_timer_event(const coffee_bookoo_timer_event_t *event) {
    if (event == nullptr) return false;
    ++brew_timer_event_count;
    last_brew_timer_event = *event;
    return true;
}
extern "C" void coffee_pressure_status_refresh(
        coffee_pressure_status_t *, uint64_t) {}
extern "C" bool coffee_uart_preinfusion_update(const char *, uint32_t,
        bool, bool) { return true; }
extern "C" bool coffee_uart_preinfusion_stop_request(const char *, uint32_t) {
    return true;
}
extern "C" void coffee_data_plane_preinfusion_stop_failed(const char *,
        uint32_t) {}
void xEventGroupSetBits(void *, uint32_t) {}
uint64_t now_us() { return fake_now_us; }
#define COFFEE_EVENT_WORKERS_STOP 1U
void fake_enter(int *) {
    if (hook_mode == 0 || ++hook_entries != 1) return;
    if (hook_mode == 1) {
        precommit_copy_ok = s_brew_observations.copy_stop_input_locked(
            17, &precommit_snapshot);
        s_selected_recipe.target_output_g = 55.0f;
    } else if (hook_mode == 2) {
        hook_mode = 0;
        request_workers_stop();
        coffee_uart.run_generation = 18;
        coffee_uart.start_committed = true;
        coffee_uart.stop_requested = false;
        coffee_data_plane_stop_input_run_begin(18, 2000, 20);
    }
    hook_mode = 0;
}
#define portENTER_CRITICAL(lock) fake_enter(lock)
#define portEXIT_CRITICAL(lock) ((void)(lock))
''' + cleaning_window_code + '\n' + state_code + r'''
static __attribute__((unused)) void flow_debug_capture_finish(
    TelemetryState *, const char *,
    uint32_t, uint32_t, uint64_t, uint64_t,
    const coffee_pump_flow_settings_t *, const coffee_pump_flow_model_t *,
    const coffee_pump_flow_learning_state_t *) {}
static __attribute__((unused)) void flow_debug_capture_begin(
    TelemetryState *,
    const coffee_pump_strength_state_t *, const coffee_pump_flow_model_t *,
    const coffee_pump_flow_learning_state_t *, uint32_t, uint64_t, uint64_t) {}
static void flow_debug_capture_decision(int8_t,
    const coffee_pump_flow_debug_decision_t *, const char *) {}
''' + '\n' + cleaning_reset_code + '\n' + cleaning_code + \
            '\n' + lifecycle_api + '\n' + request_stop_code + r'''
static unsigned shot_number = 0;
static bool make_start(void *, uint64_t at_us, coffee_shot_start_t *start) {
    memset(start, 0, sizeof(*start));
    snprintf(start->id, sizeof(start->id), "shot-%u", ++shot_number);
    snprintf(start->recipe_id, sizeof(start->recipe_id), "pinoro");
    snprintf(start->runtime_id, sizeof(start->runtime_id), "runtime-a");
    snprintf(start->firmware_revision, sizeof(start->firmware_revision), "fw");
    snprintf(start->profile_revision, sizeof(start->profile_revision), "profile");
    start->recipe_revision = 1;
    start->start_monotonic_us = at_us;
    return true;
}
static void feed_scale(CoffeeShotRecorder *recorder, uint8_t kind,
                       uint8_t reason, uint64_t at_us, uint32_t sequence,
                       int32_t weight_cg, int32_t flow_cg_s) {
    coffee_shot_scale_event_t event = {};
    event.kind = kind;
    event.reason = reason;
    event.quality_flags = reason == COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION ?
        COFFEE_SHOT_SCALE_QUALITY_DEVICE_SELECTION : 0;
    event.address_type = 1;
    const uint8_t address[6] = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65};
    memcpy(event.address, address, sizeof(address));
    event.generation = 1;
    event.scale_sequence = sequence;
    event.received_us = at_us;
    event.weight_cg = weight_cg;
    event.filtered_weight_cg = weight_cg;
    event.reported_flow_cg_s = flow_cg_s;
    recorder->scale_event(event);
    recorder->advance_scale_watermark(at_us);
}
''' + publisher_code + r'''
#include "brew_time_priority.hpp"
#include "brew_output_stop_decision.h"
#include "test_native_gap.inc.hpp"
int main() {
    native_gap_cases();
    s_brew_observations = {};
    s_native_request_snapshot = {};
    s_request_profile_yield_g = 0;
    brew_timer_event_count = 0;
    static_assert(sizeof(coffee_stop_input_snapshot_t) == 632,
                  "stop observation matches the current host ABI layout");
    static_assert(sizeof(coffee_stop_input_cache_t) < 1024,
                  "publication cache stays bounded");
    s_brew_observations.begin_stop_input_run_locked(17, 1000, 10);
    coffee_uart.run_generation = 17;
    coffee_uart.start_committed = true;
    coffee_uart.control_events = reinterpret_cast<void *>(1);
    TelemetryState state = {};
    state.shot_recorder.configure(nullptr, nullptr, make_start, nullptr);
    state.shot_recorder.qualified_cycle(1000000, 94.0f, 0.0f, false);
    const uint8_t scale_sample = COFFEE_SHOT_SCALE_SAMPLE;
    const uint8_t scale_quality = COFFEE_SHOT_SCALE_QUALITY;
    feed_scale(&state.shot_recorder, scale_quality,
               COFFEE_SHOT_SCALE_REASON_DEVICE_SELECTION, 300000, 1, 0, 0);
    feed_scale(&state.shot_recorder, scale_quality,
               COFFEE_SHOT_SCALE_REASON_STREAM_READY, 350000, 2, 0, 0);
    for (uint32_t sequence = 1; sequence <= 5; ++sequence)
        feed_scale(&state.shot_recorder, scale_sample, 0,
                   500000 + (sequence - 1) * 125000,
                   sequence, 0, 0);
    state.shot_recorder.qualified_cycle(1100000, 94.0f, 0.0f, true);
    feed_scale(&state.shot_recorder, scale_sample, 0,
               1200000, 6, 1200, 123);
    state.stop_input_run_active = true;
    state.stop_input_run_generation = 17;
    state.stop_input_lifecycle_epoch =
        s_brew_observations.stop_input_run_locked().lifecycle_epoch;
    state.stop_input_admission_us = 1000;
    state.brew_input.gicar_known = 1;
    state.brew_input.steam_mode_known = 1;
    state.brew_input.steam_mode = 1;
    state.brew_input.lcc_known = 1;
    state.brew_input.timer_known = 1;
    state.brew_input.timer_state = 3;
    state.brew_input.brew_button_rx_us = 1100000;
    state.brew_input.steam_button = 1;
    state.brew_input.steam_button_rx_us = 1100000;
    state.brew_input.hot_water_button = 0;
    state.brew_input.hot_water_button_rx_us = 1100000;
    state.brew_input.last_gicar_rx_us = 1100000;
    state.brew_input.last_lcc_rx_us = 1100000;
    state.brew_input.telemetry_gap_generation = 9;
    snprintf(s_live_recipe.id, sizeof(s_live_recipe.id), "pinoro");
    s_live_recipe.target_output_g = 40.0f;
    s_live_recipe.revision = 1;
    s_live_recipe_valid = true;

    state.cleaning.brew_rise_us = 1100000;
    fake_now_us = 1250000;
    publish_shot_live_status(&state);
    assert(brew_timer_event_count == 0);
    coffee_stop_input_snapshot_t old = {};
    assert(s_brew_observations.copy_stop_input_locked(17, &old));
    assert(old.ready && old.target_valid && old.target_output_g == 40.0f);
    assert(old.brew_input.steam_mode_known && old.brew_input.steam_mode);
    assert(old.brew_input.steam_button &&
           old.brew_input.steam_button_rx_us == 1100000);
    assert(!old.brew_input.hot_water_button &&
           old.brew_input.hot_water_button_rx_us == 1100000);
    assert(old.shot_live.phase == COFFEE_SHOT_LIVE_MACHINE);
    assert(strcmp(old.shot_live.shot_id, "shot-1") == 0);
    assert(old.shot_live.has_last_weight_delta &&
           old.shot_live.last_weight_delta_cg == 1200);
    assert(old.scale_sample_valid && old.scale_sequence == 6 &&
           old.scale_received_us == 1200000 &&
           old.scale_published_us == 1250000 &&
           old.shot_reported_flow_cg_s == 123);

    state.brew_input.telemetry_gap_generation = 10;
    state.brew_input.brew_button_rx_us = 1200000;
    state.brew_input.last_gicar_rx_us = 1200000;
    state.brew_input.last_lcc_rx_us = 1200000;
    hook_mode = 1;
    hook_entries = 0;
    fake_now_us = 1350000;
    publish_shot_live_status(&state);
    assert(precommit_copy_ok && precommit_snapshot.telemetry_gap_generation == 9);
    coffee_stop_input_snapshot_t current = {};
    assert(s_brew_observations.copy_stop_input_locked(17, &current));
    assert(current.telemetry_gap_generation == 10);
    assert(current.target_output_g == 40.0f);
    assert(current.scale_published_us == 1250000);

    feed_scale(&state.shot_recorder, scale_sample, 0,
               1300000, 7, 1220, 127);
    fake_now_us = 1400000;
    publish_shot_live_status(&state);
    assert(s_brew_observations.copy_stop_input_locked(17, &current));
    assert(current.scale_sequence == 7 &&
           current.scale_received_us == 1300000 &&
           current.scale_published_us == 1400000);

    // Pause the production publisher after preparation. A stop/restart changes
    // run authority before its final cache commit; the old tuple must not land.
    state.brew_input.telemetry_gap_generation = 11;
    hook_mode = 2;
    hook_entries = 0;
    fake_now_us = 1450000;
    publish_shot_live_status(&state);
    assert(s_brew_observations.stop_input_run_locked().run_generation == 18);
    assert(!s_brew_observations.copy_stop_input_locked(17, &current));
    assert(!s_brew_observations.copy_stop_input_locked(18, &current));

    state.shot_recorder.uart_run_boundary(2000);
    state.shot_recorder.qualified_cycle(2100, 94.0f, 0.0f, false);
    state.shot_recorder.qualified_cycle(2200, 94.0f, 0.0f, true);
    state.stop_input_run_generation = 18;
    state.stop_input_lifecycle_epoch =
        s_brew_observations.stop_input_run_locked().lifecycle_epoch;
    state.stop_input_admission_us = 2000;
    state.brew_input.gicar_known = 1;
    state.brew_input.lcc_known = 1;
    state.brew_input.timer_known = 1;
    state.brew_input.timer_state = 3;
    state.brew_input.last_gicar_rx_us = 1500;
    state.brew_input.last_lcc_rx_us = 1500;
    state.brew_input.brew_button_rx_us = 1500;
    publish_shot_live_status(&state);
    assert(s_brew_observations.copy_stop_input_locked(18, &current));
    assert(!current.ready);

    state.brew_input.last_gicar_rx_us = 2300;
    state.brew_input.last_lcc_rx_us = 2301;
    state.brew_input.brew_button_rx_us = 2300;
    fake_now_us = 1550000;
    publish_shot_live_status(&state);
    assert(s_brew_observations.copy_stop_input_locked(18, &current));
    assert(current.ready && current.target_output_g == 40.0f);
    assert(strcmp(current.shot_live.shot_id, "shot-2") == 0);

    constexpr uint64_t qualified_start_us = 4000000;
    TelemetryState qualified_state = {};
    qualified_state.shot_recorder.configure(nullptr, nullptr, make_start, nullptr);
    qualified_state.shot_recorder.qualified_cycle(
        qualified_start_us - 1000000, 94.0f, 0.0f, false);
    qualified_state.shot_recorder.qualified_cycle(
        qualified_start_us, 94.0f, 0.0f, true);
    qualified_state.cleaning.brew_rise_us = qualified_start_us;
    qualified_state.stop_input_lifecycle_epoch = 21;
    fake_now_us = qualified_start_us + 500000;
    publish_shot_live_status(&qualified_state);
    assert(brew_timer_event_count == 0);
    fake_now_us = qualified_start_us + 1000001;
    telemetry_cleaning_qualification_advance(&qualified_state, fake_now_us, true);
    publish_shot_live_status(&qualified_state);
    assert(brew_timer_event_count == 1 &&
           last_brew_timer_event.phase ==
               COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
           (last_brew_timer_event.flags &
               COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 &&
           last_brew_timer_event.phase_at_us == fake_now_us &&
           last_brew_timer_event.phase_boundary_us == qualified_start_us);
    const uint64_t qualified_end_us = qualified_start_us + 1200000;
    qualified_state.shot_recorder.qualified_cycle(
        qualified_end_us, 94.0f, 0.0f, false);
    fake_now_us = qualified_end_us;
    publish_shot_live_status(&qualified_state);
    assert(brew_timer_event_count == 2 &&
           last_brew_timer_event.phase == COFFEE_BOOKOO_TIMER_PHASE_END &&
           last_brew_timer_event.phase_at_us == qualified_end_us);

    constexpr uint64_t cleaning_start_us = 6000000;
    TelemetryState cleaning_state = {};
    cleaning_state.shot_recorder.configure(nullptr, nullptr, make_start, nullptr);
    cleaning_state.shot_recorder.qualified_cycle(
        cleaning_start_us - 1000000, 94.0f, 0.0f, false);
    cleaning_state.shot_recorder.qualified_cycle(
        cleaning_start_us, 94.0f, 0.0f, true);
    cleaning_state.shot_started_us = cleaning_start_us;
    cleaning_state.cleaning.brew_rise_us = cleaning_start_us;
    cleaning_state.stop_input_lifecycle_epoch = 22;
    fake_now_us = cleaning_start_us + 400000;
    publish_shot_live_status(&cleaning_state);
    assert(brew_timer_event_count == 2);
    fake_now_us = cleaning_start_us + 1500000;
    telemetry_cleaning_qualification_advance(&cleaning_state, fake_now_us, false);
    assert(cleaning_state.cleaning.brew_rise_us == cleaning_start_us);
    assert(telemetry_observe_cleaning_edges(&cleaning_state, false, true,
        false, cleaning_start_us + 500000));
    assert(cleaning_state.cleaning.active &&
           cleaning_state.brew_input.cleaning_shot_id[0] != '\0');
    publish_shot_live_status(&cleaning_state);
    assert(brew_timer_event_count == 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-stop-input-publisher-") as directory:
            path = Path(directory) / "stop_input_publisher.cpp"
            binary = Path(directory) / "stop_input_publisher"
            timer_object = Path(directory) / "bookoo_scale_timer.o"
            path.write_text(witness)
            built_timer = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), "-c",
                str(CORE_DIR / "bookoo_scale_timer.c"), "-o", str(timer_object)],
                text=True, capture_output=True)
            self.assertEqual(built_timer.returncode, 0,
                             built_timer.stdout + built_timer.stderr)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-I", str(ROOT / "tools/native_transport"),
                                    str(CORE_DIR / "brew_output_stop_decision.cpp"),
                                    str(CORE_DIR / "shot_recorder.cpp"),
                                    str(timer_object),
                                    "-o", str(binary)], text=True,
                                   capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_uart_stop_fault_reset_and_binding_read_fence_use_real_wrappers(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        uart_source = read_native_source((CORE_DIR / "coffee_uart.c"))
        data_source = read_native_source("data_plane.cpp")

        def function(source, signature, end_signature):
            start = source.index(signature)
            end = source.index(end_signature, start)
            return source[start:end]

        request_stop = function(
            uart_source, "static void request_workers_stop(void) {",
            "\nstatic void mark_worker_fault(")
        mark_fault = function(
            uart_source, "static void mark_worker_fault(uint8_t code) {",
            "\nstatic void request_owner_stop(")
        soft_reset_revoke = function(
            uart_source, "static void coffee_uart_soft_reset_revoke_stop_input(void) {",
            "\nstatic int idf_install(")
        copy_current = function(
            uart_source, "static bool coffee_uart_copy_current_stop_input(",
            "\nstatic mp_obj_t coffee_uart_stop_input_snapshot(")
        binding = function(
            uart_source, "static mp_obj_t coffee_uart_stop_input_snapshot(void) {",
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_stop_input_snapshot_obj")
        lifecycle_api = function(
            data_source, 'extern "C" void coffee_data_plane_stop_input_run_begin(',
            '\nextern "C" bool coffee_data_plane_machine_events(')
        self.assertIn("coffee_uart_copy_current_stop_input(&snapshot)", binding)
        self.assertIn('STOP_INPUT_US("scale_published_us", '
                      'snapshot.scale_published_us)', binding)
        self.assertIn('STOP_INPUT_BOOL("steam_mode_known",', binding)
        self.assertIn('STOP_INPUT_BOOL("steam_button",', binding)
        self.assertIn('STOP_INPUT_US("steam_button_rx_us",', binding)
        self.assertIn('STOP_INPUT_BOOL("hot_water_button",', binding)
        self.assertIn('STOP_INPUT_US("hot_water_button_rx_us",', binding)
        self.assertLess(binding.index("coffee_uart_copy_current_stop_input"),
                        binding.index("if (!snapshot.ready)"))
        self.assertIn("coffee_uart_soft_reset_revoke_stop_input();",
                      uart_source[uart_source.index(
                          "void coffee_uart_native_soft_reset_cleanup(void) {"):])

        witness = r'''
#include "data_plane.h"
#include "brew_observations.hpp"
#include "coffee_text.h"
#include "pump_strength_state.hpp"
#include "pump_strength_state.hpp"
#include <cassert>
#include <cstdint>
struct FakeCoffeeUart {
    bool start_committed;
    bool stop_requested;
    uint8_t async_fault;
    uint32_t run_generation;
    uint32_t worker_errors;
    void *control_events;
} coffee_uart = {};
int s_lock = 0;
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
coffee_pump_strength_state_t s_pump_strength = {};
coffee_pump_flow_model_t s_pump_flow_model = {};
coffee_pump_flow_learning_state_t s_pump_flow_learning_state = {};
char s_pump_flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
uint32_t s_pump_flow_learning_completed_revision = UINT32_MAX;
coffee_pump_flow_shot_fit_t s_pump_flow_completed_fit = {};
uint32_t s_pump_flow_model_revision = 0;
char s_runtime_id[64] = "runtime-a";
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
bool lose_authority_during_read = false;
void state_lock() {}
void state_unlock() {}
void control_revoke_all(const char *, const char *) {}
extern "C" void coffee_data_plane_control_owner_wake(void) {}
void xEventGroupSetBits(void *, uint32_t) {}
uint64_t now_us() {
    if (lose_authority_during_read) {
        lose_authority_during_read = false;
        coffee_uart.start_committed = false;
        coffee_uart.stop_requested = true;
    }
    return 5000;
}
#define COFFEE_EVENT_WORKERS_STOP 1U
#define COFFEE_EVENT_OWNER_FAULT 2U
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
''' + lifecycle_api + '\n' + request_stop + '\n' + mark_fault + '\n' + \
            soft_reset_revoke + '\n' + copy_current + r'''
static void fresh_projection(uint32_t generation, uint64_t admission) {
    coffee_brew_input_t brew = {};
    brew.gicar_known = brew.lcc_known = brew.timer_known = 1;
    brew.last_gicar_rx_us = brew.last_lcc_rx_us = admission + 10;
    brew.brew_button_rx_us = admission + 10;
    coffee_shot_live_summary_t shot = {};
    coffee_stop_input_snapshot_t prepared = {};
    const BrewObservationStopRun run =
        s_brew_observations.stop_input_run_locked();
    assert(coffee_stop_input_build_snapshot(&prepared, generation,
        run.lifecycle_epoch, admission, &brew, &shot,
        false, 0, false, 0, 0, 0, 0, nullptr));
    BrewObservationPublicationChanges changes = {};
    s_brew_observations.publish_stop_input_locked(&prepared, generation,
        run.lifecycle_epoch, 0, &changes);
}
int main() {
    coffee_uart.run_generation = 10;
    coffee_uart.start_committed = true;
    s_brew_observations.begin_stop_input_run_locked(10, 1000, 5);
    fresh_projection(10, 1000);
    request_workers_stop();
    assert(coffee_uart.stop_requested && !coffee_uart.start_committed);
    assert(!s_brew_observations.stop_input_run_locked().run_active);

    coffee_uart.run_generation = 11;
    coffee_uart.start_committed = true;
    coffee_uart.stop_requested = false;
    coffee_uart.async_fault = 0;
    s_brew_observations.begin_stop_input_run_locked(11, 2000, 6);
    fresh_projection(11, 2000);
    mark_worker_fault(7);
    assert(coffee_uart.async_fault == 7 && coffee_uart.stop_requested &&
           !coffee_uart.start_committed && coffee_uart.worker_errors == 1);
    assert(!s_brew_observations.stop_input_run_locked().run_active);

    coffee_uart.run_generation = 12;
    coffee_uart.start_committed = true;
    coffee_uart.stop_requested = false;
    coffee_uart.async_fault = 0;
    s_brew_observations.begin_stop_input_run_locked(12, 3000, 7);
    fresh_projection(12, 3000);
    coffee_uart_soft_reset_revoke_stop_input();
    assert(!s_brew_observations.stop_input_run_locked().run_active);

    coffee_uart.run_generation = 20;
    coffee_uart.start_committed = true;
    coffee_uart.stop_requested = false;
    coffee_uart.async_fault = 0;
    s_brew_observations.begin_stop_input_run_locked(20, 4000, 8);
    fresh_projection(20, 4000);
    coffee_stop_input_snapshot_t snapshot = {};
    assert(coffee_uart_copy_current_stop_input(&snapshot));
    assert(snapshot.run_generation == 20 && snapshot.read_us == 5000);

    // A stop during the native copy is rejected by the binding's post-copy
    // authority read, so a straddling caller cannot get old-run authority.
    coffee_uart.start_committed = true;
    coffee_uart.stop_requested = false;
    lose_authority_during_read = true;
    assert(!coffee_uart_copy_current_stop_input(&snapshot));
    assert(!coffee_uart.start_committed && coffee_uart.stop_requested);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-uart-stop-fences-") as directory:
            path = Path(directory) / "uart_stop_fences.cpp"
            binary = Path(directory) / "uart_stop_fences"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True,
                                   capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_repeated_stale_publish_preserves_new_heater_history(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        start = source.index("struct TemperatureDisplayProfile {")
        end = source.index("\nbool parse_gicar(", start)
        telemetry_code = source[start:end]
        witness = telemetry_test_prelude(source) + telemetry_code + r'''
int main() {
    TelemetryState timer_probe = {};
    coffee_shot_live_summary_t timer_live = {};
    timer_live.start_monotonic_us = 5000000;
    timer_probe.native_shot_start_us = 5000000;
    timer_probe.native_shot_stop_us = 6000000;
    assert(telemetry_machine_stop_observed(&timer_probe, &timer_live));
    TelemetryState state = {};
    state.last_frame_us = 1000000;
    state.sensor_c = 130.0f;
    state.temperature_c = 120.0f;
    state.heater_count = 1;
    state.heater_on = 1;
    state.heater_times[0] = 5900000;
    state.heater_values[0] = true;
    set_steam_mode(&state, true, true,
                   COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE, 1000000);
    state.graph_count = 2;
    state.graph[0] = 1260;
    state.graph[1] = 1270;
    state.heater_graph[0] = 80;
    state.heater_graph[1] = 90;

    publish_telemetry(&state, 6001000);
    assert(state.stale_gap_active);
    assert(state.brew_input.telemetry_gap_generation == 1);
    assert(!state.brew_input.gicar_known && !state.brew_input.lcc_known);
    assert(!state.steam_mode && state.steam_mode_known);
    assert(state.graph_count == 1 && state.graph[0] == kNoGraphPoint);
    assert(state.heater_graph[0] == 100);

    // A valid LCC sample during the same stale interval adds history. The next
    // idle publication must preserve it instead of restarting the stale reset.
    heater_add(&state, 6500000, false);
    publish_telemetry(&state, 7001000);
    assert(state.stale_gap_active);
    assert(state.graph_count == 2);
    assert(state.graph[0] == kNoGraphPoint && state.graph[1] == kNoGraphPoint);
    assert(state.heater_graph[0] == 100 && state.heater_graph[1] == 50);

    // The published mode origin survives subsequent fresh samples.
    state.last_frame_us = 8000000;
    set_steam_mode(&state, true, true,
                   COFFEE_STEAM_MODE_SOURCE_GICAR_0X10_TOGGLE, 8000000);
    publish_telemetry(&state, 8100000);
    assert(s_snapshot.steam_mode && s_snapshot.steam_mode_on_us == 8000000);
    state.last_frame_us = 9000000;
    publish_telemetry(&state, 9500000);
    assert(s_snapshot.steam_mode && s_snapshot.steam_mode_on_us == 8000000);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-stale-publish-") as directory:
            path = Path(directory) / "stale_publish.cpp"
            binary = Path(directory) / "stale_publish"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    str(CORE_DIR / "shot_recorder.cpp"),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_snapshot_keeps_sensor_age_paired_across_concurrent_publish(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        profile_start = source.index("struct TemperatureDisplayProfile {")
        profile_end = source.index("\nstruct TelemetryState {", profile_start)
        profile_code = source[profile_start:profile_end]
        snapshot_start = source.index(
            'extern "C" bool coffee_data_plane_snapshot(')
        snapshot_end = source.index(
            '\nextern "C" bool coffee_data_plane_machine_events(', snapshot_start)
        snapshot_code = source[snapshot_start:snapshot_end]
        witness = r'''
#include "data_plane.h"
#include "brew_observations.hpp"
#include "display_rotation_state.hpp"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <climits>
void coffee_data_plane_control_owner_wake() {}
constexpr uint32_t kFreshMs = 5000;
int s_lock = 0;
coffee_data_plane_status_t s_status = {};
BrewObservationOwner s_brew_observations = {};
coffee_display_geometry_t s_display_geometry = {1, 320, 240, 1};
coffee_display_rotation::State s_display_rotation_state;
float s_target_c = 94.0f;
float s_steam_target_c = 140.0f;
coffee_machine_snapshot_t s_snapshot = {};
char s_runtime_id[64] = "runtime-a";
PumpAutoStopHandoff s_pump_auto_stop_handoff = {};
bool publish_during_clock_read = false;
bool interleave_run_invalidate = false;
bool inside_run_invalidate = false;
uint64_t s_last_sample_us = 0;
void fake_exit(int *lock);
uint64_t now_us() {
    if (publish_during_clock_read) {
        publish_during_clock_read = false;
        s_snapshot.sensor_temperature_c = 99.0f;
        s_snapshot.temperature_c = 89.0f;
        s_snapshot.sample_rx_us = 1001;
        s_snapshot.sample_age_ms = 0;
        s_last_sample_us = 1001;
        const BrewObservationStopRun run =
            s_brew_observations.stop_input_run_locked();
        coffee_stop_input_snapshot_t cache_snapshot = {};
        if (s_brew_observations.copy_stop_input_locked(
                run.run_generation, &cache_snapshot)) {
            cache_snapshot.telemetry_gap_generation = 99;
            BrewObservationPublicationChanges changes = {};
            s_brew_observations.publish_stop_input_locked(&cache_snapshot,
                run.run_generation, run.lifecycle_epoch,
                cache_snapshot.scale_published_us, &changes);
        }
    }
    return 1000;
}
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) fake_exit(lock)
''' + profile_code + '\n' + snapshot_code + r'''
void fake_exit(int *lock) {
    (void)lock;
    if (!interleave_run_invalidate || inside_run_invalidate) return;
    interleave_run_invalidate = false;
    inside_run_invalidate = true;
    coffee_data_plane_stop_input_run_invalidate(17);
    inside_run_invalidate = false;
}
int main() {
    s_snapshot.sensor_temperature_c = 90.0f;
    s_snapshot.temperature_c = 80.0f;
    s_snapshot.target_temperature_c = 94.0f;
    s_snapshot.sample_rx_us = 900;
    s_snapshot.sample_age_ms = 0;
    s_snapshot.steam_mode_known = true;
    s_snapshot.timer_state = COFFEE_MACHINE_TIMER_READY;
    publish_during_clock_read = true;

    coffee_machine_snapshot_t snapshot = {};
    assert(coffee_data_plane_snapshot(&snapshot));
    assert(snapshot.monotonic_us == 1000);
    assert(snapshot.sample_age_ms == 0);
    assert(snapshot.sensor_temperature_c == 90.0f);
    assert(snapshot.temperature_c == 80.0f);
    assert(snapshot.timer_state == COFFEE_MACHINE_TIMER_WARMING);
    assert(s_snapshot.sensor_temperature_c == 99.0f);

    s_steam_target_c = 142.5f;
    s_snapshot.steam_mode_known = true;
    s_snapshot.steam_mode = true;
    s_snapshot.steam_mode_on_us = 800;
    s_snapshot.temperature_c = 144.5f;
    coffee_machine_snapshot_t steam_snapshot = {};
    assert(coffee_data_plane_snapshot(&steam_snapshot));
    assert(steam_snapshot.steam_target_temperature_c == 142.5f);
    assert(steam_snapshot.effective_target_temperature_c == 142.5f);
    assert(steam_snapshot.display_offset_c == 0.0f);
    assert(steam_snapshot.steam_mode_on_us == 800);
    assert(steam_snapshot.timer_state == COFFEE_MACHINE_TIMER_READY);
    s_steam_target_c = 140.0f;
    assert(coffee_data_plane_snapshot(&steam_snapshot));
    assert(steam_snapshot.timer_state == COFFEE_MACHINE_TIMER_COOLING);
    s_snapshot.sample_rx_us = 0;
    assert(coffee_data_plane_snapshot(&steam_snapshot));
    assert(steam_snapshot.timer_state == COFFEE_MACHINE_TIMER_OFF);

    s_brew_observations.begin_stop_input_run_locked(7, 100, 4);
    BrewObservationStopRun run =
        s_brew_observations.stop_input_run_locked();
    coffee_brew_input_t brew = {};
    brew.gicar_known = brew.lcc_known = brew.timer_known = 1;
    brew.last_gicar_rx_us = brew.last_lcc_rx_us = 200;
    brew.brew_button_rx_us = 200;
    brew.telemetry_gap_generation = 4;
    coffee_shot_live_summary_t shot = {};
    coffee_stop_input_snapshot_t prepared = {};
    assert(coffee_stop_input_build_snapshot(&prepared, 7,
        run.lifecycle_epoch, 100, &brew, &shot,
        true, 40.0f, false, 0, 0, 0, 0, nullptr));
    BrewObservationPublicationChanges changes = {};
    s_brew_observations.publish_stop_input_locked(&prepared, 7,
        run.lifecycle_epoch, 0U, &changes);
    publish_during_clock_read = true;
    coffee_stop_input_snapshot_t stop_input = {};
    assert(coffee_data_plane_stop_input_snapshot(7, &stop_input));
    assert(stop_input.read_us == 1000);
    assert(stop_input.telemetry_gap_generation == 4);
    coffee_stop_input_snapshot_t cache_snapshot = {};
    assert(s_brew_observations.copy_stop_input_locked(7, &cache_snapshot));
    assert(cache_snapshot.telemetry_gap_generation == 99);

    interleave_run_invalidate = true;
    const uint32_t previous_epoch = run.lifecycle_epoch;
    coffee_data_plane_stop_input_run_begin(17, 2000, 20);
    run = s_brew_observations.stop_input_run_locked();
    assert(!run.run_active && run.run_generation == 17);
    assert(s_brew_observations.stop_input_epoch_changed(previous_epoch));
    assert(!s_brew_observations.stop_input_epoch_changed(
        run.lifecycle_epoch));
    (void)s_last_sample_us;
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-snapshot-pair-") as directory:
            path = Path(directory) / "snapshot_pair.cpp"
            binary = Path(directory) / "snapshot_pair"
            path.write_text(witness)
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                "-Werror", "-I", str(CORE_DIR), str(path), "-o", str(binary)],
                text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_driver_independent_core_witnesses(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(compiler, "a C compiler is required for native core tests")
        with tempfile.TemporaryDirectory(prefix="coffee-native-core-") as directory:
            binary = Path(directory) / "test-core"
            command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                       "-DCOFFEE_CAPTURE_RING_CAPACITY=2", "-I", str(CORE_DIR),
                       str(ROOT / "tools/native_transport/test_core.c"),
                       str(CORE_DIR / "transport_core.c"), "-o", str(binary)]
            built = subprocess.run(command, text=True, capture_output=True,
                                   check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("PASS native transport core witnesses", completed.stdout)

            control_binary = Path(directory) / "test-control-core"
            control_command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                               "-I", str(CORE_DIR),
                               str(ROOT / "tools/native_transport/test_control_core.c"),
                               str(CORE_DIR / "control_core.c"), "-o", str(control_binary)]
            control_built = subprocess.run(control_command, text=True,
                                           capture_output=True, check=False)
            self.assertEqual(control_built.returncode, 0, control_built.stderr)
            control_completed = subprocess.run([str(control_binary)], text=True,
                                               capture_output=True, check=False)
            self.assertEqual(control_completed.returncode, 0,
                             control_completed.stderr)
            self.assertIn("PASS coffee control framing, plan, lease and action witnesses",
                          control_completed.stdout)

            touch_binary = Path(directory) / "test-touch-event-ring"
            touch_source = ROOT / "tools/native_transport/test_touch_event_ring.c"
            touch_command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                             "-I", str(CORE_DIR), str(touch_source),
                             "-o", str(touch_binary)]
            touch_built = subprocess.run(touch_command, text=True,
                                         capture_output=True, check=False)
            self.assertEqual(touch_built.returncode, 0, touch_built.stderr)
            touch_completed = subprocess.run([str(touch_binary)], text=True,
                                             capture_output=True, check=False)
            self.assertEqual(touch_completed.returncode, 0,
                             touch_completed.stderr)
            self.assertIn("touch event ring: bounded sequence and loss accounting passed",
                          touch_completed.stdout)

            owner_binary = Path(directory) / "test-owner"
            owner_command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                             "-pthread", "-I", str(CORE_DIR),
                             str(ROOT / "tools/native_transport/test_owner.c"),
                             str(CORE_DIR / "transport_core.c"), "-o", str(owner_binary)]
            owner_built = subprocess.run(owner_command, text=True,
                                         capture_output=True, check=False)
            self.assertEqual(owner_built.returncode, 0, owner_built.stderr)
            owner_completed = subprocess.run([str(owner_binary)], text=True,
                                              capture_output=True, check=False,
                                              timeout=10)
            self.assertEqual(owner_completed.returncode, 0,
                             owner_completed.stderr)
            self.assertIn("PASS native owner auto-fault cleanup and concurrent stop serialization",
                          owner_completed.stdout)

            ota_binary = Path(directory) / "test-ota-transaction"
            ota_command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                           "-I", str(CORE_DIR),
                           str(ROOT / "tools/native_transport/test_ota_transaction.c"),
                           str(CORE_DIR / "ota_transaction.c"), "-o", str(ota_binary)]
            ota_built = subprocess.run(ota_command, text=True, capture_output=True,
                                       check=False)
            self.assertEqual(ota_built.returncode, 0, ota_built.stderr)
            ota_completed = subprocess.run([str(ota_binary)], text=True,
                                           capture_output=True, check=False,
                                           timeout=10)
            self.assertEqual(ota_completed.returncode, 0, ota_completed.stderr)
            self.assertIn("PASS OTA recovery transaction witnesses",
                          ota_completed.stdout)

            image_binary = Path(directory) / "test-ota-image-identity"
            image_command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                             "-I", str(CORE_DIR),
                             str(ROOT / "tools/native_transport/test_ota_image_identity.c"),
                             str(CORE_DIR / "ota_image_identity.c"),
                             "-o", str(image_binary)]
            image_built = subprocess.run(image_command, text=True,
                                         capture_output=True, check=False)
            self.assertEqual(image_built.returncode, 0, image_built.stderr)
            image_completed = subprocess.run([str(image_binary)], text=True,
                                             capture_output=True, check=False,
                                             timeout=10)
            self.assertEqual(image_completed.returncode, 0,
                             image_completed.stderr)
            self.assertIn("PASS OTA image identity chunk and streaming witnesses",
                          image_completed.stdout)

    def test_ota_display_progress_and_handoff_witness(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "a C++ compiler is required for OTA display tests")
        with tempfile.TemporaryDirectory(prefix="coffee-ota-display-") as directory:
            binary = Path(directory) / "test-ota-display"
            command = [compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                       "-I", str(CORE_DIR),
                       str(ROOT / "tools/native_transport/test_ota_display.cpp"),
                       "-o", str(binary)]
            built = subprocess.run(command, text=True, capture_output=True,
                                   check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False,
                                       timeout=10)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("OTA display helper checks passed", completed.stdout)


class NativeTransportProfileTests(unittest.TestCase):
    def setUp(self):
        self.profile = proxy_profile()
        self.raw, self.revision = revisioned_profile(self.profile)
        self.driver = FakeNativeDriver()
        self.controller = NativeTransport(self.profile, self.revision,
                                          "runtime-a", self.driver, self.raw)

    def test_sound_configuration_handoff(self):
        self.controller.set_sound_settings(160, True)
        self.assertEqual(self.driver.calls[-1], ("sound_configure", 160, True))

    def test_proxy_profile_routes_each_physical_port_in_one_signal_direction(self):
        validate_profile(self.profile)
        ports = self.controller._bench_ports()
        self.assertEqual((ports[0][1], ports[0][2]), (8, 17))
        self.assertEqual((ports[1][1], ports[1][2]), (10, 9))

    def test_gpio5_pressure_reservation_is_rejected_by_host_and_native_admission(self):
        self.assertFalse(self.profile["interfaces"]["external_i2c"]["enabled"])
        for interface, field in (("lcc", "rx"), ("lcc", "tx"),
                                 ("gicar", "rx"), ("gicar", "tx"),
                                 ("external_i2c", "sda"),
                                 ("external_i2c", "scl")):
            with self.subTest(interface=interface, field=field):
                profile = copy.deepcopy(self.profile)
                profile["interfaces"][interface][field] = 5
                with self.assertRaisesRegex(ProfileError,
                                            "GPIO 5 is unavailable or reserved"):
                    validate_profile(profile)

        uart_source = read_native_source((CORE_DIR / "coffee_uart.c"))
        mask_start = uart_source.index("#define COFFEE_SAFE_GPIO_MASK")
        mask_end = uart_source.index("\n\n", mask_start)
        native_mask = uart_source[mask_start:mask_end]
        witness = r'''
#include <assert.h>
#include <stdint.h>
#include "transport_core.h"
''' + native_mask + r'''
int main(void) {
    coffee_uart_config_t ports[2] = {
        {0, 8, 17, 9600, 8, -1, 1, true, true},
        {1, 10, 9, 9600, 8, -1, 1, true, true},
    };
    assert(coffee_validate_uart_pair(ports, COFFEE_SAFE_GPIO_MASK,
                                    1200, 115200));
    ports[0].rx = 5;
    assert(!coffee_validate_uart_pair(ports, COFFEE_SAFE_GPIO_MASK,
                                     1200, 115200));
    ports[0].rx = 8;
    ports[1].rx = 5;
    assert(!coffee_validate_uart_pair(ports, COFFEE_SAFE_GPIO_MASK,
                                     1200, 115200));
    ports[1].rx = 10;
    ports[1].tx = 5;
    assert(!coffee_validate_uart_pair(ports, COFFEE_SAFE_GPIO_MASK,
                                     1200, 115200));
    return 0;
}
'''
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="coffee-gpio5-reservation-") as directory:
            root = Path(directory)
            caller = root / "gpio5.c"
            binary = root / "gpio5"
            caller.write_text(witness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(caller),
                str(CORE_DIR / "transport_core.c"), "-o", str(binary)],
                text=True, capture_output=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       check=False, timeout=5)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_live_status_adapters_return_only_presentation_fields(self):
        self.driver.current.update({"state": "running", "stopped": False,
                                    "generated_command_available": True})
        self.assertEqual(self.controller.live_status(), {
            "state": "running", "generated_command_available": True})
        self.assertEqual(self.controller.live_data_status(), {
            "shot_history_revision": 7,
            "active_path": "/logs/active", "shot_live_phase": "machine",
            "shot_live_start_monotonic_us": 100,
            "native_request_valid": True,
            "native_request_requested_monotonic_us": 50,
            "native_request_shot_id": "shot-request",
            "shot_live_scale_eligible": 1,
            "shot_live_has_last_weight_delta": 1,
            "shot_live_last_weight_delta_cg": 321,
            "shot_live_scale_quality_flags": 0})
        self.assertEqual([call[0] for call in self.driver.calls],
                         ["live_status", "live_data_status"])

    def test_start_is_a_bounded_native_request_and_data_plane_is_explicit(self):
        self.assertEqual(self.controller.start_data_plane()["storage_state"], "ready")
        self.assertEqual(self.controller.start_data_plane()["storage_state"], "ready")
        self.assertEqual(self.controller.start(self.revision)["state"], "starting")
        self.assertEqual(self.driver.calls[0],
                         ("data_start", "runtime-a", self.revision))
        self.assertEqual(self.driver.calls[1], self.driver.calls[0])
        self.assertEqual(self.driver.calls[2][0], "start")
        ports = self.profile["interfaces"]
        for name, start_args in zip(("lcc", "gicar"), self.driver.calls[2][1:3]):
            self.assertEqual(start_args[1:3],
                             tuple(ports[name][field] for field in ("rx", "tx")))

    def test_native_data_start_seeds_complete_identity_and_repeats_stably(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(compiler)
        source = read_native_source((CORE_DIR / "coffee_uart.c"))
        helper_start = source.index("static void coffee_uart_seed_data_identity(")
        helper_end = source.index("\nstatic mp_obj_t coffee_uart_data_start", helper_start)
        helper = source[helper_start:helper_end]
        start_end = source.index(
            "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_data_start_obj",
            helper_end)
        data_start = source[helper_end:start_end]
        self.assertIn("coffee_uart_seed_data_identity(runtime_id, profile_revision);",
                      data_start)
        self.assertIn("COFFEE_FIRMWARE_REVISION", helper)
        self.assertIn("COFFEE_TRANSPORT_REVISION", helper)
        witness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define COFFEE_FIRMWARE_REVISION "compiled-firmware-revision"
#define COFFEE_TRANSPORT_REVISION "compiled-transport-revision"

typedef struct {
    char runtime_id[65];
    char profile_revision[65];
    char firmware_revision[128];
    char transport_revision[48];
} identity_t;
static identity_t identity;

void coffee_data_plane_set_identity(const char *runtime_id,
                                    const char *profile_revision,
                                    const char *firmware_revision,
                                    const char *transport_revision) {
    snprintf(identity.runtime_id, sizeof(identity.runtime_id), "%s", runtime_id);
    snprintf(identity.profile_revision, sizeof(identity.profile_revision), "%s",
             profile_revision);
    snprintf(identity.firmware_revision, sizeof(identity.firmware_revision), "%s",
             firmware_revision);
    snprintf(identity.transport_revision, sizeof(identity.transport_revision), "%s",
             transport_revision);
}
''' + helper + r'''
int main(void) {
    coffee_data_plane_set_identity("old-runtime", "old-profile",
                                   "old-firmware", "old-transport");
    coffee_uart_seed_data_identity("runtime-new", "profile-new");
    identity_t first = identity;
    assert(strcmp(first.runtime_id, "runtime-new") == 0);
    assert(strcmp(first.profile_revision, "profile-new") == 0);
    assert(strcmp(first.firmware_revision, COFFEE_FIRMWARE_REVISION) == 0);
    assert(strcmp(first.transport_revision, COFFEE_TRANSPORT_REVISION) == 0);
    coffee_uart_seed_data_identity("runtime-new", "profile-new");
    assert(strcmp(identity.runtime_id, first.runtime_id) == 0);
    assert(strcmp(identity.profile_revision, first.profile_revision) == 0);
    assert(strcmp(identity.firmware_revision, first.firmware_revision) == 0);
    assert(strcmp(identity.transport_revision, first.transport_revision) == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-data-identity-") as directory:
            path = Path(directory) / "identity.c"
            binary = Path(directory) / "identity"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run(
                [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                 str(path), "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_disabled_uart_profile_is_rejected(self):
        profile = copy.deepcopy(self.profile)
        profile["machine_io_enabled"] = False
        raw, revision = revisioned_profile(profile)
        controller = NativeTransport(profile, revision, "runtime-a",
                                      self.driver, raw)
        with self.assertRaises(NativeTransportError) as caught:
            controller.start(revision)
        self.assertEqual(caught.exception.code, "profile_invalid")
        self.assertFalse(any(call[0] == "start" for call in self.driver.calls))

    def test_stale_or_mutated_profile_is_rejected_before_driver_call(self):
        controller = NativeTransport(copy.deepcopy(self.profile), self.revision,
                                      "runtime-a", self.driver, self.raw)
        with self.assertRaises(NativeTransportError) as caught:
            controller.start("0" * 64)
        self.assertEqual(caught.exception.code, "stale_profile")
        controller._hardware_profile["interfaces"]["lcc"]["rx"] = 4
        with self.assertRaises(NativeTransportError) as caught:
            controller.start(self.revision)
        self.assertEqual(caught.exception.code, "profile_invalid")
        self.assertFalse(any(call[0] == "start" for call in self.driver.calls))

    def test_status_validates_boot_profile_once_per_transport_instance(self):
        class CountingTransport(NativeTransport):
            def __init__(self, *args, **kwargs):
                self.profile_checks = 0
                super().__init__(*args, **kwargs)

            def _profile(self):
                self.profile_checks += 1
                return super()._profile()

        driver = FakeNativeDriver()
        controller = CountingTransport(self.profile, self.revision,
                                       "runtime-a", driver, self.raw)
        self.assertFalse(controller.status()["generated_command_available"])
        self.assertFalse(controller.status()["generated_command_available"])
        self.assertEqual(controller.profile_checks, 1)

        driver.current.update({"state": "running", "stopped": False})
        self.assertTrue(controller.status()["generated_command_available"])
        self.assertEqual(controller.profile_checks, 1)

    def test_cached_status_never_skips_full_start_or_enqueue_admission(self):
        for operation in ("start", "enqueue"):
            with self.subTest(operation=operation):
                profile = copy.deepcopy(self.profile)
                raw, revision = revisioned_profile(profile)
                driver = FakeNativeDriver()
                controller = NativeTransport(profile, revision, "runtime-a",
                                             driver, raw)
                self.assertFalse(controller.status()["generated_command_available"])
                self.assertTrue(controller._bench_status_profile_ready)

                profile["interfaces"]["lcc"]["rx"] = 4
                driver.current.update({"state": "running", "stopped": False})
                with self.assertRaises(NativeTransportError) as caught:
                    if operation == "start":
                        controller.start(revision)
                    else:
                        controller.enqueue_command("gicar_to_lcc", b"\x81")

                self.assertEqual(caught.exception.code, "profile_invalid")
                self.assertIs(controller._bench_status_profile_ready, False)
                self.assertFalse(controller.status()["generated_command_available"])
                self.assertFalse(any(call[0] == "start" for call in driver.calls))
                self.assertFalse(any(call[0] == "enqueue_command"
                                     for call in driver.calls))

    def test_main_configures_gc_threshold_before_asyncio_import(self):
        source = (ROOT / "firmware/main.py").read_text(encoding="utf-8")
        tree = ast.parse(source)
        gc_call_line = None
        asyncio_import_line = None
        for node in ast.walk(tree):
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and \
                    node.func.id == "_gc_threshold":
                gc_call_line = node.lineno
            if isinstance(node, (ast.Import, ast.ImportFrom)):
                if any(alias.name == "uasyncio" for alias in node.names):
                    asyncio_import_line = node.lineno
        self.assertIsNotNone(gc_call_line)
        self.assertIsNotNone(asyncio_import_line)
        self.assertLess(gc_call_line, asyncio_import_line)
        self.assertIn("_gc_threshold(512 * 1024)", source)

    def test_prepared_state_and_worker_health_are_typed(self):
        self.assertEqual(self.controller.snapshot()["temperature_c"], 92.5)
        health = self.controller.data_status()
        self.assertEqual(health["storage_operation"], "idle")
        self.assertEqual(health["storage_stack_min_free_bytes"], 4096)
        self.assertEqual(health["storage_queue_high_water"], 3)
        self.assertEqual(self.controller.shot_health()[
            "shot_admission_dropped"], 1)
        self.assertEqual(health["display_push_last_us"], 80)
        self.assertEqual(health["display_ui_generation"], 7)
        self.assertEqual(health["display_ui_stale"], 0)

    def test_storage_failure_diagnostics_are_an_explicit_separate_read(self):
        self.controller.data_status()
        self.assertFalse(any(call[0] == "storage_failure_diagnostics"
                             for call in self.driver.calls))
        diagnostics = self.controller.storage_failure_diagnostics()
        self.assertEqual(diagnostics["first_capture_failure"],
                         {"error_number": 28})
        self.assertEqual(diagnostics["first_shot_store_failure"],
                         {"result_code": 10})
        self.assertEqual(self.driver.calls[-1],
                         ("storage_failure_diagnostics",))

    def test_shot_live_summary_is_read_only_status_not_a_sqlite_job(self):
        before = len(self.driver.calls)
        summary = self.controller.shot_live_summary()
        self.assertEqual(summary["phase"], "tail")
        self.assertEqual(summary["id"], "shot-9")
        self.assertEqual(summary["machine_end_us"], 200)
        self.assertEqual(summary["cup_onset_us"], 150)
        self.assertEqual(summary["last_weight_delta_cg"], 321)
        self.assertEqual(len(self.driver.calls), before)

    def test_recipe_shot_jobs_and_workspace_areas_are_typed_and_bounded(self):
        self.assertEqual(self.controller.recipe_selected()["id"], "unspecified")
        created = self.controller.recipe_create(
            "espresso-a", "Morning", "espresso", "House blend", 18.0,
            9, "E", 28.0, 36.0, 94.0, 68, True, 26, 3000, 5.0, 4.0)
        receipt = self.controller.shot_job(created["job_id"])
        self.assertEqual(receipt["value"]["id"], "espresso-a")
        self.assertEqual(receipt["value"]["grind_number"], 9)
        self.assertEqual(receipt["value"]["grind_letter"], "E")
        self.assertEqual(receipt["value"]["target_temperature_c"], 94.0)
        self.assertEqual(receipt["value"]["pump_strength_percent"], 68)
        self.assertTrue(receipt["value"]["preinfusion_enabled"])
        self.assertEqual(receipt["value"]["preinfusion_start_percent"], 26)
        self.assertEqual(receipt["value"]["preinfusion_target_pressure_mbar"], 3000)
        self.assertEqual(receipt["value"]["bloom_duration_s"], 5.0)
        self.assertEqual(receipt["value"]["pressurized_bloom_duration_s"], 4.0)
        self.assertEqual(self.driver.calls[-1],
            ("recipe_create", "espresso-a", "Morning", "espresso",
             "House blend", 18.0, 9, "E", 28.0, 36.0, 94.0, 68,
             True, 26, 3000, 5.0, 4.0))
        self.controller.recipe_revise("espresso-a", 1, "Morning revised",
            "espresso", "House blend", 18.0, 9, "E", 29.0, 37.0, 92.0, 73,
            False, 30, 3000, 5.0, 2.5)
        self.assertEqual(self.driver.calls[-1],
            ("recipe_revise", "espresso-a", 1, "Morning revised", "espresso",
             "House blend", 18.0, 9, "E", 29.0, 37.0, 92.0, 73,
             False, 30, 3000, 5.0, 2.5))
        legacy = self.controller.recipe_create("espresso-legacy", "Legacy",
            "espresso", "Old beans", 18.0, 9, "E", 28.0, 36.0)
        self.assertEqual(self.driver.calls[-1],
            ("recipe_create", "espresso-legacy", "Legacy", "espresso",
             "Old beans", 18.0, 9, "E", 28.0, 36.0, 0.0, 100,
             False, 30, 3000, 5.0, 0.0))
        self.assertIsNone(self.controller.shot_job(legacy["job_id"])[
            "value"]["target_temperature_c"])
        self.assertEqual(self.controller.shot_job(legacy["job_id"])[
            "value"]["pump_strength_percent"], 100)
        self.assertFalse(self.controller.shot_job(legacy["job_id"])[
            "value"]["preinfusion_enabled"])
        self.assertEqual(self.controller.shot_job(legacy["job_id"])[
            "value"]["pressurized_bloom_duration_s"], 0.0)
        zero = self.controller.recipe_create("espresso-zero", "Zero", "espresso",
            "Zero test", 18, 9, "E", 28, 36, None, 0)
        self.assertEqual(self.controller.shot_job(zero["job_id"])[
            "value"]["pump_strength_percent"], 0)

    def test_recipe_preinfusion_fields_are_typed_and_bounded(self):
        common = ("preinfusion", "Test", "espresso", "Beans", 18, 9, "E",
                  28, 36)
        for enabled, start, pressure, bloom, hold in (
                (1, 30, 3000, 5, 0), (False, 0, 3000, 5, 0),
                (False, 30, 0, 5, 0),
                (False, 30, 3000, 0, 0),
                (False, 30, 3000, 5, -0.1),
                (False, 30, 3000, 5, 30.1)):
            with self.subTest(enabled=enabled, start=start,
                              pressure=pressure, bloom=bloom, hold=hold):
                with self.assertRaises(NativeTransportError):
                    self.controller.recipe_create(*common, None, 100,
                        enabled, start, pressure, bloom, hold)

    def test_shot_statistics_pages_keep_64_bit_utc_and_cursor_fields(self):
        from_utc_us = 1760000000000000
        to_utc_us = 1760006048000000
        first = self.controller.shot_statistics_page(
            from_utc_us, to_utc_us, limit=2)
        first_result = self.controller.shot_job(first["job_id"])
        self.assertEqual(first_result["value"]["snapshot_rowid"], 42)
        self.assertEqual(self.driver.calls[-1],
            ("shot_statistics_page", str(from_utc_us), str(to_utc_us),
             None, None, None, 2))

        self.controller.shot_statistics_page(
            from_utc_us, to_utc_us, snapshot_rowid=42,
            before_start_utc_us=1760003000000000,
            before_id="stats-shot", limit=2)
        self.assertEqual(self.driver.calls[-1],
            ("shot_statistics_page", str(from_utc_us), str(to_utc_us),
             "42", "1760003000000000", "stats-shot", 2))

        with self.assertRaises(NativeTransportError) as invalid_range:
            self.controller.shot_statistics_page(10, 10)
        self.assertEqual(invalid_range.exception.code,
                         "invalid_shot_statistics_page")
        with self.assertRaises(NativeTransportError) as invalid_cursor:
            self.controller.shot_statistics_page(
                10, 20, snapshot_rowid=1, before_start_utc_us=12)
        self.assertEqual(invalid_cursor.exception.code,
                         "invalid_shot_statistics_page")

    def test_pump_strength_workspace_api_requires_scoped_generation_or_shot(self):
        status = self.controller.pump_strength_status()
        self.assertEqual(status["acknowledged_percent"], 100)
        self.assertEqual(status["dimmer_level_percent"], 75)
        self.assertFalse(status["set_ack_uncertain"])
        self.assertEqual(status["frequency_hz"], 49)
        self.assertTrue(status["calibration_ready"])
        self.assertFalse(status["i2c_version_transfer_result_valid"])
        self.assertIsNone(status["i2c_version_transfer_result"])
        self.assertFalse(status["i2c_address_probe_result_valid"])
        self.assertIsNone(status["i2c_address_probe_result"])
        self.assertEqual(self.driver.calls[-1], ("pump_strength_status",))
        self.assertTrue(self.controller.pump_strength_override(
            0, expected_idle_generation=7))
        self.assertEqual(self.driver.calls[-1],
                         ("pump_strength_override", 0, None, 7))
        self.assertTrue(self.controller.pump_strength_override(
            55, expected_shot_id="shot-live"))
        self.assertEqual(self.driver.calls[-1],
                         ("pump_strength_override", 55, "shot-live", None))
        self.assertTrue(self.controller.pump_strength_reset(
            expected_shot_id="shot-live"))
        self.assertEqual(self.driver.calls[-1],
                         ("pump_strength_reset", "shot-live", None))
        self.assertTrue(self.controller.pump_strength_reset(
            expected_idle_generation=8))
        self.assertEqual(self.driver.calls[-1],
                         ("pump_strength_reset", None, 8))
        for invalid_strength in (True, -1, 101, 35.5):
            with self.subTest(pump_strength_percent=invalid_strength):
                with self.assertRaises(NativeTransportError):
                    self.controller.pump_strength_override(
                        invalid_strength, expected_idle_generation=7)
        with self.assertRaises(NativeTransportError):
            self.controller.pump_strength_override(50)
        with self.assertRaises(NativeTransportError):
            self.controller.pump_strength_override(50, expected_shot_id="shot-a",
                                                   expected_idle_generation=7)

    def test_pump_interface_selection_uses_explicit_mode_and_idle_fence(self):
        self.assertTrue(self.controller.pump_interface_select("i2c", 7))
        self.assertEqual(self.driver.calls[-1],
                         ("pump_interface_select", "i2c", 7))
        self.assertTrue(self.controller.pump_interface_select("uart", 8))
        self.assertEqual(self.driver.calls[-1],
                         ("pump_interface_select", "uart", 8))
        for mode in ("I2C", "ble", None, True):
            with self.subTest(mode=mode):
                with self.assertRaises(NativeTransportError):
                    self.controller.pump_interface_select(mode, 7)
        for generation in (None, 0, -1, True, 1.5):
            with self.subTest(generation=generation):
                with self.assertRaises(NativeTransportError):
                    self.controller.pump_interface_select("i2c", generation)
        self.assertEqual(self.driver.calls[-1],
                         ("pump_interface_select", "uart", 8))
        self.driver.pump_interface_select = lambda *_args: False
        with self.assertRaises(NativeTransportError) as busy:
            self.controller.pump_interface_select("i2c", 7)
        self.assertEqual(busy.exception.code, "pump_interface_busy")

    def test_live_recipe_is_a_read_only_immutable_native_cache(self):
        before = len(self.driver.calls)
        recipe = self.controller.shot_live_recipe()
        self.assertEqual(recipe["name"], "Shot snapshot")
        self.assertEqual(recipe["target_output_g"], 36.0)
        self.assertEqual(self.driver.calls[before:], [("shot_live_recipe",)])
        with self.assertRaises(NativeTransportError) as caught:
            self.controller.recipe_create("espresso-a", "Morning", "espresso",
                "House blend", True, 9, "E", 28.0, 36.0)
        self.assertEqual(caught.exception.code, "invalid_recipe_field")
        with self.assertRaises(NativeTransportError) as temp_caught:
            self.controller.recipe_create("espresso-a", "Morning", "espresso",
                "House blend", 18, 9, "E", 28, 36, 151)
        self.assertEqual(temp_caught.exception.code, "invalid_recipe_field")
        for invalid_strength in (True, -1, 101, 35.5):
            with self.subTest(pump_strength_percent=invalid_strength):
                with self.assertRaises(NativeTransportError) as strength_caught:
                    self.controller.recipe_create("espresso-a", "Morning",
                        "espresso", "House blend", 18, 9, "E", 28, 36,
                        94, invalid_strength)
                self.assertEqual(strength_caught.exception.code,
                                 "invalid_recipe_field")
        with self.assertRaises(NativeTransportError):
            self.controller.shot_samples("shot-a", 0, 17)
        scale_page = self.controller.shot_scale_events("shot-a", 4, 16)
        self.assertEqual(self.controller.shot_job(scale_page["job_id"])["value"],
                         {"items": [], "offset": 4, "next_offset": 4,
                          "eof": True})
        with self.assertRaises(NativeTransportError) as scale_error:
            self.controller.shot_scale_events("shot-a", 0, 17)
        self.assertEqual(scale_error.exception.code,
                         "invalid_shot_scale_event_page")
        pressure_page = self.controller.shot_pressure_events("shot-a", 4, 16)
        self.assertEqual(self.controller.shot_job(
            pressure_page["job_id"])["value"],
            {"items": [], "offset": 4, "next_offset": 4, "eof": True})
        with self.assertRaises(NativeTransportError) as pressure_error:
            self.controller.shot_pressure_events("shot-a", 0, 17)
        self.assertEqual(pressure_error.exception.code,
                         "invalid_shot_pressure_event_page")
        recording_job = self.controller.shot_recording_samples(
            "shot-a", 0, 80)
        self.assertEqual(self.controller.shot_recording_job(
            recording_job["job_id"])["bytes"],
            b'{"items": [], "offset": 0, "next_offset": 0, "eof": true}')
        with self.assertRaises(NativeTransportError) as recording_error:
            self.controller.shot_recording_samples("shot-a", 0, 81)
        self.assertEqual(recording_error.exception.code,
                         "invalid_recording_sample_page")
        recording_scale_job = self.controller.shot_recording_scale_events(
            "shot-a", 0, 80)
        self.assertEqual(self.controller.shot_recording_job(
            recording_scale_job["job_id"])["bytes"],
            b'{"items": [], "offset": 0, "next_offset": 0, "eof": true}')
        with self.assertRaises(NativeTransportError) as recording_scale_error:
            self.controller.shot_recording_scale_events("shot-a", 0, 81)
        self.assertEqual(recording_scale_error.exception.code,
                         "invalid_recording_scale_event_page")
        recording_pressure_job = self.controller.shot_recording_pressure_events(
            "shot-a", 0, 80)
        self.assertEqual(self.controller.shot_recording_job(
            recording_pressure_job["job_id"])["bytes"],
            b'{"items": [], "offset": 0, "next_offset": 0, "eof": true}')
        with self.assertRaises(NativeTransportError) as recording_pressure_error:
            self.controller.shot_recording_pressure_events("shot-a", 0, 81)
        self.assertEqual(recording_pressure_error.exception.code,
                         "invalid_recording_pressure_event_page")
        large_items = [{"sample_index": index, "padding": "x" * 100}
                       for index in range(80)]
        large_payload = json.dumps({"offset": 0, "next_offset": 80,
            "eof": True, "items": large_items}).encode("utf-8")
        large_id = self.driver._shot_request("shot", "recording_samples",
                                             "shot-a", 0, 80)
        self.driver.jobs[large_id].update(bytes=large_payload,
                                          length=len(large_payload),
                                          next_offset=80, eof=True)
        large_receipt = self.controller.shot_recording_job(large_id)
        self.assertEqual(large_receipt["bytes"], b"")
        chunks = [self.controller.shot_recording_job_payload(large_id, offset)
                  for offset in range(0, len(large_payload), 4096)]
        self.assertEqual(b"".join(chunks), large_payload,
                         "large recording pages are fetched in bounded raw chunks")

        workspace = Workspace("runtime-a", self.controller, lambda: {},
            self.profile, self.revision)
        areas = set(item["id"] for item in workspace.framework.areas())
        self.assertTrue({"recipes", "pump", "shots", "pressure"}.issubset(areas))
        recipes = workspace.framework.area("recipes")
        pump = workspace.framework.area("pump")
        shots = workspace.framework.area("shots")
        pressure = workspace.framework.area("pressure")
        job = recipes.create("espresso-b", "Afternoon", "espresso",
            "Single origin", 18, 10, "A", 27, 38, 93)
        self.assertEqual(recipes.job(job["job_id"])["value"]["id"],
                         "espresso-b")
        self.assertEqual(recipes.job(job["job_id"])["value"][
            "target_temperature_c"], 93.0)
        self.assertEqual(recipes.job(job["job_id"])["value"][
            "pump_strength_percent"], 100)
        self.driver.pump_i2c_diagnostics = {
            "i2c_version_transfer_result_valid": True,
            "i2c_version_transfer_result": 0x107,
            "i2c_address_probe_result_valid": True,
            "i2c_address_probe_result": 0x105,
        }
        pump_state = pump.status()
        self.assertEqual(pump_state["readiness"], "waiting")
        self.assertTrue(pump_state["i2c_version_transfer_result_valid"])
        self.assertEqual(pump_state["i2c_version_transfer_result"], 0x107)
        self.assertTrue(pump_state["i2c_address_probe_result_valid"])
        self.assertEqual(pump_state["i2c_address_probe_result"], 0x105)
        self.assertTrue(pump.override(0,
            expected_idle_generation=pump_state["idle_generation"]))
        self.assertTrue(pump.reset(expected_idle_generation=8))
        pressure_status = pressure.status()
        self.assertEqual(self.driver.calls[-1], ("pressure_status",))
        self.assertEqual(pressure_status["filtered_pressure_bar"], 7.15)
        self.assertEqual(pressure_status["calibration_state"], "uncommissioned")
        page = shots.page(0, 8)
        self.assertEqual(shots.job(page["job_id"])["value"]["items"], [])
        pressure_page = shots.pressure_events("shot-a", 0, 16)
        self.assertEqual(shots.job(pressure_page["job_id"])["value"]["items"], [])
        self.assertEqual(shots.health()["shot_store_state"], "ready")
        self.assertEqual(shots.live_summary()["phase"], "tail")

    def test_recording_columns_flag_uses_optional_bridge_and_256_row_bound(self):
        self.assertEqual(self.controller.shot_recording_samples(
            "shot-a", 0, 256, columns=True)["job_id"], 100)
        self.assertEqual(self.driver.calls[-1],
            ("recording_samples", "shot-a", 0, 256, True))
        self.assertEqual(self.controller.shot_recording_scale_events(
            "shot-a", 0, 256, columns=True)["job_id"], 101)
        self.assertEqual(self.driver.calls[-1],
            ("recording_scale_events", "shot-a", 0, 256, True))
        self.assertEqual(self.controller.shot_recording_pressure_events(
            "shot-a", 0, 256, columns=True)["job_id"], 102)
        self.assertEqual(self.driver.calls[-1],
            ("recording_pressure_events", "shot-a", 0, 256, True))
        thermal_page = self.controller.shot_recording_samples(
            "shot-a", 0, 256, columns=True, thermal=True)
        self.assertEqual(thermal_page["job_id"], 103)
        self.assertEqual(self.driver.calls[-1],
            ("recording_samples", "shot-a", 0, 256, True, True))
        with self.assertRaises(NativeTransportError):
            self.controller.shot_recording_samples(
                "shot-a", 0, 257, columns=True)
        with self.assertRaises(NativeTransportError):
            self.controller.shot_recording_scale_events(
                "shot-a", 0, 257, columns=True)
        with self.assertRaises(NativeTransportError):
            self.controller.shot_recording_pressure_events(
                "shot-a", 0, 257, columns=True)

        uart = read_native_source((CORE_DIR / "coffee_uart.c"))
        for name in ("recording_samples", "recording_scale_events",
                     "recording_pressure_events"):
            start = uart.index("static mp_obj_t coffee_uart_%s(" % name)
            end = uart.index("coffee_uart_%s_obj" % name, start)
            wrapper = uart[start:end]
            self.assertIn("n_args < 3 || n_args > " +
                          ("5" if name == "recording_samples" else "4"),
                          wrapper)
            self.assertIn("request.recording_columns", wrapper)
            self.assertIn("COFFEE_SHOT_RECORDING_COLUMNS_PAGE_MAX", wrapper)
            self.assertIn("columns flag must be boolean", wrapper)
            if name == "recording_samples":
                self.assertIn(
                    "n_args == 5 && args[4] == mp_const_true ? 2", wrapper)
        data_plane = read_native_source("data_plane.cpp")
        self.assertIn("request->recording_columns > 2", data_plane)
        self.assertIn("request.recording_columns == 2", data_plane)
        self.assertIn("coffee_shot_json_sample_page_columns_bounded",
                      data_plane)
        self.assertIn("coffee_shot_json_scale_event_page_columns_bounded",
                      data_plane)
        self.assertIn("coffee_shot_json_pressure_event_page_columns_bounded",
                      data_plane)

    def test_display_ui_validation_and_publish_keep_last_mailbox_on_busy(self):
        frame = [["fillScreen", 4258], ["drawString", "safe", 8, 6]]
        self.assertTrue(self.controller.display_ui_validate(frame))
        self.assertEqual(self.controller.display_ui_publish(frame),
                         {"published": True, "command_count": 2})
        previous = copy.deepcopy(self.driver.display_commands)
        self.driver.display_busy = True
        with self.assertRaises(NativeTransportError) as caught:
            self.controller.display_ui_publish(
                [["fillScreen", 0], ["drawString", "new", 8, 6]])
        self.assertEqual(caught.exception.code, "display_busy")
        self.assertEqual(self.driver.display_commands, previous)
        self.assertFalse(self.controller.display_ui_validate(
            [["drawString", "missing clear", 0, 0]]))
        with self.assertRaises(NativeTransportError) as caught:
            self.controller.display_ui_publish([])
        self.assertEqual(caught.exception.code, "invalid_display_commands")

    def test_native_display_wake_request_is_runtime_checked_and_deadline_bounded(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        source = read_native_source("data_plane.cpp")
        take_start = source.index("bool display_ui_wake_take(")
        take_end = source.index("\nvoid display_ota_overlay(", take_start)
        take = source[take_start:take_end]
        request_start = source.index(
            'extern "C" bool coffee_data_plane_display_ui_wake(')
        request_end = source.index(
            '\nextern "C" bool coffee_data_plane_display_rotation_initialize(',
            request_start)
        request = source[request_start:request_end]
        identity_start = source.index(
            'extern "C" void coffee_data_plane_set_identity(')
        identity_end = source.index(
            '\nextern "C" void coffee_data_plane_capture(', identity_start)
        identity = source[identity_start:identity_end]
        binding = read_native_source((CORE_DIR / "coffee_uart.c"))
        binding_start = binding.index(
            "static mp_obj_t coffee_uart_display_ui_wake(")
        binding_end = binding.index(
            "static MP_DEFINE_CONST_FUN_OBJ_2(coffee_uart_display_ui_wake_obj",
            binding_start)
        binding_code = binding[binding_start:binding_end]
        self.assertIn("mp_obj_is_str(runtime_object)", binding_code)
        self.assertIn("coffee_display_ui_integer(seconds_object, 1, 30", binding_code)
        self.assertIn("MP_QSTR_display_ui_wake", binding)

        witness = r'''
#include "data_plane.h"
#include "pump_strength_state.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
typedef int portMUX_TYPE;
static portMUX_TYPE s_lock = 0;
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static char s_runtime_id[65] = "runtime-a";
static char s_profile_revision[65] = {};
static char s_firmware_revision[128] = {};
static char s_transport_revision[48] = {};
static bool s_started = true;
static bool s_pump_strength_initialized = false;
static coffee_pump_strength_state_t s_pump_strength = {};
static coffee_pump_flow_model_t s_pump_flow_model = {};
static coffee_pump_flow_learning_state_t s_pump_flow_learning_state = {};
static char s_pump_flow_learning_completed_shot_id[COFFEE_SHOT_ID_BYTES] = {};
static uint32_t s_pump_flow_learning_completed_revision = UINT32_MAX;
coffee_pump_flow_shot_fit_t s_pump_flow_completed_fit = {};
static uint32_t s_pump_flow_model_revision = 0;
static uint32_t s_temperature_learning_reset_epoch = 1;
static void pump_strength_notify_worker() {}
static bool s_display_task_ready = true;
static bool s_display_ui_wake_pending = false;
static uint64_t s_display_ui_wake_deadline_us = 0;
static uint64_t g_now = 100000;
static uint64_t s_last_uart_activity_us = 777;
uint64_t now_us() { return g_now; }
''' + take + "\n" + request + "\n" + identity + r'''
int main() {
    assert(!coffee_data_plane_display_ui_wake(nullptr, 10));
    assert(!coffee_data_plane_display_ui_wake("", 10));
    assert(!coffee_data_plane_display_ui_wake("old-runtime", 10));
    assert(!coffee_data_plane_display_ui_wake("runtime-a", 0));
    assert(!coffee_data_plane_display_ui_wake("runtime-a", 31));
    assert(!s_display_ui_wake_pending);
    s_started = false;
    assert(!coffee_data_plane_display_ui_wake("runtime-a", 10));
    s_started = true;
    s_display_task_ready = false;
    assert(!coffee_data_plane_display_ui_wake("runtime-a", 10));
    assert(!s_display_ui_wake_pending);
    s_display_task_ready = true;

    assert(coffee_data_plane_display_ui_wake("runtime-a", 10));
    assert(s_display_ui_wake_pending);
    assert(s_display_ui_wake_deadline_us == 10100000);
    g_now += 100000;
    assert(coffee_data_plane_display_ui_wake("runtime-a", 5));
    assert(s_display_ui_wake_deadline_us == 10100000); // A second request cannot shorten it.
    assert(coffee_data_plane_display_ui_wake("runtime-a", 15));
    assert(s_display_ui_wake_deadline_us == 15200000);
    uint64_t deadline = 0;
    assert(display_ui_wake_take(&deadline));
    assert(deadline == 15200000);
    assert(!s_display_ui_wake_pending && s_display_ui_wake_deadline_us == 0);
    assert(!display_ui_wake_take(&deadline));
    assert(s_last_uart_activity_us == 777); // The wake API does not touch UART state.
    assert(coffee_data_plane_display_ui_wake("runtime-a", 1));
    coffee_data_plane_set_identity("runtime-b", "profile-b", "firmware-b",
                                   "transport-b");
    assert(!s_display_ui_wake_pending); // A queued wake cannot cross runtime identity.
    assert(!coffee_data_plane_display_ui_wake("runtime-a", 1));
    assert(coffee_data_plane_display_ui_wake("runtime-b", 1));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-display-wake-native-") as directory:
            path = Path(directory) / "wake.cpp"
            binary = Path(directory) / "wake"
            path.write_text(witness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++11", "-Wall", "-Wextra",
                                    "-Werror", "-I", str(CORE_DIR), str(path),
                                    "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_display_wake_checks_runtime_duration_and_native_readiness(self):
        receipt = self.controller.display_ui_wake("runtime-a", 10)
        self.assertEqual(receipt, {"status": "ok", "wake_requested": True,
                                   "seconds": 10, "runtime_id": "runtime-a"})
        self.assertEqual(self.driver.calls[-1],
                         ("display_ui_wake", "runtime-a", 10))
        for runtime, seconds, code in (
                ("runtime-old", 10, "stale_runtime"),
                ("runtime-a", True, "invalid_display_wake_seconds"),
                ("runtime-a", 0, "invalid_display_wake_seconds"),
                ("runtime-a", 31, "invalid_display_wake_seconds")):
            with self.subTest(runtime=runtime, seconds=seconds), \
                    self.assertRaises(NativeTransportError) as caught:
                self.controller.display_ui_wake(runtime, seconds)
            self.assertEqual(caught.exception.code, code)
        self.driver.display_wake_result = False
        with self.assertRaises(NativeTransportError) as caught:
            self.controller.display_ui_wake("runtime-a", 1)
        self.assertEqual(caught.exception.code, "display_wake_unavailable")

    def test_touch_events_preserve_bounded_cursor_and_target_profile_is_prestart(self):
        geometry = {"display_rotation": 3, "display_width": 240,
                    "display_height": 320,
                    "display_geometry_generation": 9}
        self.driver.touch_batch = {"newest_sequence": 7, "lost": 0,
                                   "records": [], **geometry}
        empty_batch = self.controller.touch_events(7, 1)
        self.assertEqual(empty_batch["records"], ())
        for key, value in geometry.items():
            self.assertEqual(empty_batch[key], value,
                "empty touch batches must retain current display geometry")

        record = {"sequence": 7, "at_us": 90000, "x": 128, "y": 224,
                  "distance_x": 64, "distance_y": 2, "touch_count": 1,
                  "pressed": True, "was_pressed": True,
                  "was_released": False, "was_clicked": False}
        self.driver.touch_batch = {"newest_sequence": 7, "lost": 3,
                                   "records": [record]}
        batch = self.controller.touch_events(4, 2)
        self.assertEqual(batch["newest_sequence"], 7)
        self.assertEqual(batch["lost"], 3)
        self.assertEqual(batch["records"], (record,))
        self.assertEqual(self.driver.calls[-1], ("touch_events", 4, 2))
        self.driver.touch_batch = {"newest_sequence": 7, "lost": 0,
                                   "records": [{**record, "sequence": True}]}
        with self.assertRaises(NativeTransportError) as malformed:
            self.controller.touch_events(4, 2)
        self.assertEqual(malformed.exception.code, "native_touch_events_invalid")
        for cursor, limit in ((True, 1), (-1, 1), (0, 17)):
            with self.subTest(cursor=cursor, limit=limit), \
                    self.assertRaises(NativeTransportError):
                self.controller.touch_events(cursor, limit)

        self.assertEqual(self.controller.set_target_profile(104.0),
                         {"state": "accepted", "target_temperature_c": 104.0})
        self.assertEqual(self.driver.calls[-1], ("set_target_profile", 104.0))

    def test_target_config_and_log_ranges_return_async_receipts(self):
        self.controller.data_status()
        self.assertNotIn(("resource_heap_snapshot",), self.driver.calls)
        self.assertEqual(self.controller.resource_heap_snapshot(), {
            "psram_heap_available": True, "psram_heap_free_bytes": 1024,
            "psram_heap_min_free_bytes": 900,
            "psram_heap_largest_free_block": 512})
        self.assertEqual(self.driver.calls[-1], ("resource_heap_snapshot",))
        target = self.controller.set_target(96.5)
        self.assertEqual(target, {"job_id": 11, "state": "queued"})
        self.assertEqual(self.controller.job(11)["target_temperature_c"], 96.5)
        files = self.controller.log_files()
        self.assertEqual(files[0]["size_bytes"], 8192)
        page = self.controller.request_log_range(files[0]["name"], 0, 512)
        self.assertEqual(page, {"job_id": 12, "state": "queued"})
        self.assertEqual(self.driver.calls[-1],
                         ("request_log_range", files[0]["name"], 0, 512))
        self.assertEqual(self.controller.request_log_range(
            "resource-history.jsonl", 0, 4096),
            {"job_id": 12, "state": "queued"})
        self.assertEqual(self.driver.calls[-1],
                         ("request_log_range", "resource-history.jsonl", 0, 4096))
        resource_line = '{"schema":"coffee-resource-v1"}\n'
        self.assertEqual(self.controller.resource_history_submit(resource_line),
                         {"state": "queued"})
        self.assertEqual(self.driver.calls[-1],
                         ("resource_history_submit", resource_line))
        for invalid_name in ("resource-history.jsonl/../capture.jsonl",
                             "resource-history-unknown.jsonl"):
            with self.subTest(filename=invalid_name), \
                    self.assertRaises(NativeTransportError):
                self.controller.request_log_range(invalid_name, 0, 1)
        with self.assertRaises(NativeTransportError):
            self.controller.resource_history_submit("{}")
        with self.assertRaises(NativeTransportError):
            self.controller.resource_history_submit("x" * 2048 + "\n")
        for invalid in (True, -1, 151, float("nan")):
            with self.subTest(value=invalid), self.assertRaises(NativeTransportError):
                self.controller.set_target(invalid)
        with self.assertRaises(NativeTransportError):
            self.controller.request_log_range(files[0]["name"], 0,
                                              MAX_LOG_PAGE_BYTES + 1)

    def test_generated_commands_return_queued_ids_and_observe_completion(self):
        self.controller.start(self.revision)
        self.driver.current.update({"state": "running", "stopped": False,
                                    "generated_command_available": True})
        receipt = self.controller.enqueue_command("gicar_to_lcc", b"\x81\x10")
        self.assertEqual(receipt["id"], 21)
        self.assertEqual(receipt["state"], "queued")
        self.assertEqual(receipt["source"], "generated")
        self.driver.commands[21]["state"] = "completed"
        self.driver.commands[21]["bytes_enqueued"] = 2
        self.assertEqual(self.controller.command_status(21)["state"], "completed")
        self.assertEqual(self.driver.calls[-1],
                         ("enqueue_command", "gicar_to_lcc", b"\x81\x10"))
        with self.assertRaises(NativeTransportError):
            self.controller.enqueue_command("gicar_to_lcc", b"")
        self.assertFalse(hasattr(self.controller, "drain_capture"))

    def test_control_owned_legacy_command_returns_specific_error(self):
        self.controller.start(self.revision)
        self.driver.current.update({"state": "running", "stopped": False,
                                    "generated_command_available": True})

        def reject_owned(direction, payload):
            raise RuntimeError("control_owns_target")

        self.driver.enqueue_command = reject_owned
        with self.assertRaises(NativeTransportError) as caught:
            self.controller.enqueue_command("lcc_to_gicar", b"\x80\x00")
        self.assertEqual(caught.exception.code, "control_owns_target")

    def test_runtime_metadata_is_not_advertised_without_native_firmware(self):
        controller = NativeTransport(self.profile, self.revision, "runtime-a",
                                     None, self.raw)
        with self.assertRaises(NativeTransportError):
            controller.start_data_plane()
        with self.assertRaises(NativeTransportError):
            controller.enqueue_command("lcc_to_gicar", b"\x80")

    def test_ota_upload_bounds_authored_at_native_boundary_and_activation_confirmation(self):
        transaction_id = "1" * 64
        digest = "2" * 64
        release_id = "3" * 64
        receipt = self.controller.ota_upload_begin(
            transaction_id, 0x800000, digest, release_id)
        self.assertEqual(receipt["state"], "receiving")
        chunk = self.controller.ota_upload_stream(transaction_id, 0, 12, b"abc", 3)
        self.assertEqual(chunk["bytes"], 3)
        self.assertEqual(self.controller.ota_upload_complete(transaction_id)["state"],
                         "verifying")
        status = self.controller.ota_status(transaction_id)
        self.assertEqual(status["state"], "staged")
        self.assertEqual(status["previous_release_id"], "4" * 64)
        with self.assertRaisesRegex(NativeTransportError, "machine is off"):
            self.controller.ota_activate(transaction_id, False)
        self.assertEqual(self.controller.ota_activate(transaction_id, True)["state"],
                         "activating")
        confirmation = self.controller.confirm_boot(release_id)
        self.assertEqual(confirmation["job_id"], 32)
        self.assertEqual(self.controller.boot_confirmation_status(32)["state"],
                         "completed")
        self.assertIn(("ota_activate", transaction_id, True), self.driver.calls)

    def test_ota_candidate_restore_validates_identity_and_queues_native_job(self):
        transaction_id = "1" * 64
        digest = "2" * 64
        release_id = "3" * 64
        receipt = self.controller.ota_candidate_restore(
            transaction_id, 0x800000, digest, release_id)
        self.assertEqual(receipt, {"job_id": 41, "state": "queued"})
        self.assertIn(("ota_candidate_restore", transaction_id, 0x800000,
                       digest, release_id), self.driver.calls)
        for invalid in ("bad", "A" * 64):
            with self.assertRaises(NativeTransportError):
                self.controller.ota_candidate_restore(
                    transaction_id, 1, invalid, release_id)
        with self.assertRaises(NativeTransportError):
            self.controller.ota_candidate_restore(
                transaction_id, 0, digest, release_id)

    def test_ota_rejects_invalid_identity_size_chunk_offset_and_missing_driver(self):
        valid_id = "a" * 64
        with self.assertRaises(NativeTransportError):
            self.controller.ota_upload_begin("bad", 1, "b" * 64, "c" * 64)
        with self.assertRaises(NativeTransportError):
            self.controller.ota_upload_begin(valid_id, 0, "b" * 64, "c" * 64)
        with self.assertRaises(NativeTransportError):
            self.controller.ota_upload_stream(valid_id, -1, 12, b"x", 1)
        with self.assertRaises(NativeTransportError):
            self.controller.ota_upload_stream(valid_id, 0, 12, b"", 1024 * 1024 + 1)
        controller = NativeTransport(self.profile, self.revision, "runtime-a",
                                     None, self.raw)
        with self.assertRaises(NativeTransportError):
            controller.ota_status()


if __name__ == "__main__":
    unittest.main()
