"""Production recorder and rollback-compatible startup diagnostic reader."""
import json
import io
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from tools.startup_diagnostics import (
    MAX_RECORD_BYTES,
    decode_workspace_result,
    read_startup_diagnostics,
    remote_read_code,
)
from tools.workspace import _parser, main as workspace_main
from tools.data_plane_test_source import data_plane_source_for_test


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
DATA_PLANE = NATIVE / "data_plane.cpp"
HARNESS = ROOT / "tools/native_transport/test_startup_diagnostics.cpp"
SHIMS = ROOT / "tools/native_transport/startup_diagnostics_test_shims.h"


def _record(version=2, **overrides):
    value = {
        "schema_version": version,
        "sequence": 7,
        "firmware_version": "20261018073125",
        "release_id": "0" * 64,
        "reset_reason": 2,
        "stage": "sqlite_open_migration_enter",
        "task": "storage",
        "status": "in_progress",
        "stage_status": "enter",
        "error": "",
        "error_stage": "",
        "error_task": "",
        "internal_heap_free_bytes": 48000,
        "internal_heap_min_free_bytes": 45000,
        "internal_heap_largest_block_bytes": 32000,
        "psram_heap_free_bytes": 7000000,
        "task_stack_high_water_bytes": 3500,
        "startup_min_stack_high_water_bytes": 3500,
        "diagnostic_write_failures": 0,
        "diagnostic_error": "",
        "participants": [
            ["main", 1, "data_plane_start_entered", "enter", 4000, 4000],
            ["storage", 7, "sqlite_open_migration_enter", "enter", 3500, 3500],
            ["telemetry", 0, "not_started", "not_started", 0, 4294967295],
            ["touch", 0, "not_started", "not_started", 0, 4294967295],
            ["display", 0, "not_started", "not_started", 0, 4294967295],
            ["target", 0, "not_started", "not_started", 0, 4294967295],
        ],
    }
    value.update(overrides)
    return value


def _workspace_result(key, record, **overrides):
    payload = {"status": "ok", "key": key, "record": record}
    result = {"status": "ok", "output": json.dumps(payload),
              "output_truncated": False}
    result.update(overrides)
    return result


class StartupDiagnosticsNativeTests(unittest.TestCase):
    def test_production_recorder_persists_stall_failure_and_prior(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="coffee-startup-diagnostics-") as directory:
            binary = Path(directory) / "startup_diagnostics"
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-DCOFFEE_STARTUP_DIAGNOSTICS_TESTING",
                "-I", str(NATIVE), "-I", str(SHIMS.parent),
                str(NATIVE / "startup_diagnostics.cpp"), str(HARNESS),
                "-o", str(binary),
            ], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True)
            self.assertEqual(completed.returncode, 0, completed.stderr)
        lines = completed.stdout.splitlines()
        current = json.loads(next(line[8:] for line in lines
                                  if line.startswith("CURRENT:")))
        prior = json.loads(next(line[6:] for line in lines
                                if line.startswith("PRIOR:")))
        maximum_record = next(line[4:] for line in lines
                              if line.startswith("MAX:"))
        self.assertEqual(current["schema_version"], 2)
        self.assertEqual(current["stage"], "queue_create_returned")
        self.assertEqual(current["diagnostic_write_failures"], 1)
        self.assertEqual(prior["status"], "failed")
        self.assertEqual(prior["error_stage"],
                         "data_plane_start_allocation_failed")
        output = json.dumps({"status": "ok", "key": "prior",
                             "record": {"status": "present",
                                        "raw": json.dumps(prior)}})
        self.assertLessEqual(len(output), 2048)
        self.assertLessEqual(len(maximum_record.encode("utf-8")), 1536)
        maximum_output = json.dumps({
            "status": "ok", "key": "current",
            "record": {"status": "present", "raw": maximum_record},
        })
        self.assertLessEqual(len(maximum_output), 2048)

    def test_production_startup_sites_cover_boundaries_outside_native_critical_sections(self):
        source = data_plane_source_for_test(__file__, 'test_production_startup_sites_cover_boundaries_outside_native_critical_sections')
        start = source.index('extern "C" bool coffee_data_plane_start(void)')
        end = source.index(
            '\nextern "C" void coffee_data_plane_startup_confirmed(void)', start)
        startup = source[start:end]
        required_startup_stages = (
            "display_capture_mutex_enter",
            "display_ui_storage_enter", "machine_event_ring_enter",
            "target_fallback_read_enter", "target_fallback_read_returned",
            "startup_queues_enter", "shot_query_buffers_enter",
            "storage_task_create_enter", "telemetry_task_create_enter",
            "touch_task_create_enter", "display_task_create_enter",
        )
        for stage in required_startup_stages:
            self.assertIn(stage, startup)
        diagnostics_source = (NATIVE / "startup_diagnostics.cpp").read_text(
            encoding="utf-8")
        self.assertIn('"data_plane_start_entered"', diagnostics_source)
        self.assertIn('"data_plane_start_returned"', diagnostics_source)
        self.assertIn('nvs_open(kNamespace, NVS_READWRITE, &handle)',
                      diagnostics_source)
        self.assertNotIn("portENTER_CRITICAL", diagnostics_source)
        cmake = (NATIVE / "micropython.cmake").read_text(encoding="utf-8")
        self.assertEqual(cmake.count("startup_diagnostics.cpp"), 2)

        critical_depth = 0
        tokens = (
            "portENTER_CRITICAL(&s_lock)", "portEXIT_CRITICAL(&s_lock)",
            "coffee_startup_diagnostics_",
        )
        cursor = 0
        while cursor < len(startup):
            found = [(startup.find(token, cursor), token) for token in tokens]
            found = [(position, token) for position, token in found
                     if position >= 0]
            if not found:
                break
            position, token = min(found)
            if token == tokens[0]:
                critical_depth += 1
            elif token == tokens[1]:
                critical_depth -= 1
            else:
                self.assertEqual(critical_depth, 0,
                                 "NVS diagnostic call is inside s_lock")
            cursor = position + len(token)
        self.assertEqual(critical_depth, 0)

        shot_start = source.index("bool initialize_shot_store(bool startup_attempt)")
        shot_end = source.index("\nbool initialize_storage(bool startup_attempt)", shot_start)
        shot_store = source[shot_start:shot_end]
        self.assertLess(shot_store.index("sqlite_open_migration_enter"),
                        shot_store.index("coffee_shot_store_open("))
        self.assertLess(shot_store.index("coffee_shot_store_open("),
                        shot_store.index("sqlite_open_migration_returned"))
        self.assertIn("sqlite_store_ready", shot_store)

        storage_start = source.index("bool initialize_storage(bool startup_attempt)")
        storage_end = source.index("\nvoid shot_store_failed(", storage_start)
        storage = source[storage_start:storage_end]
        self.assertLess(storage.index("storage_mount_enter"),
                        storage.index("mount_storage()"))
        self.assertLess(storage.index("capture_log_open_enter"),
                        storage.index("open_current_log()"))
        self.assertIn("storage_mount_returned", storage)
        self.assertIn("capture_log_open_returned", storage)

        for stage in ("storage_task_enter", "telemetry_task_enter",
                      "touch_task_enter", "display_task_enter"):
            self.assertIn(stage, source)
        self.assertNotIn("target_task_enter", source)
        fallback_call = startup.index("load_target_from_nvs();")
        self.assertLess(fallback_call, startup.index("startup_queues_enter"))
        self.assertLess(fallback_call,
                        startup.index("xTaskCreate(storage_task,"))
        self.assertNotIn("xTaskCreate(target_task", startup)

    def test_early_entry_and_exact_compile_trace_patches_are_in_the_build_recipe(self):
        main_patch = (NATIVE / "uiflow-ota-main.patch").read_text(
            encoding="utf-8")
        compile_patch = (NATIVE / "micropython-startup-diagnostics.patch").read_text(
            encoding="utf-8")
        build = (ROOT / "tools/build-firmware.sh").read_text(encoding="utf-8")
        self.assertLess(main_patch.index("mp_init();"),
                        main_patch.index("coffee_startup_diagnostics_begin_early();"))
        self.assertIn("py/builtinevex.c", compile_patch)
        self.assertIn("coffee_startup_diagnostics_compile_enter", compile_patch)
        self.assertIn("coffee_startup_diagnostics_compile_return", compile_patch)
        self.assertIn("micropython-startup-diagnostics.patch", build)
        self.assertIn("apply --check", build[
            build.index("micropython_startup_diagnostics_patch="):])


class StartupDiagnosticsReaderTests(unittest.TestCase):
    def test_remote_reader_is_bounded_and_uses_get_only(self):
        for key in ("current", "prior"):
            code = remote_read_code(key)
            self.assertLessEqual(len(code.encode("utf-8")), 4096)
            self.assertIn('esp32.NVS("coffee_startup")', code)
            self.assertIn("nvs.get_blob(key, buffer)", code)
            for forbidden in ("set_blob(", "commit(", "erase_key("):
                self.assertNotIn(forbidden, code)
        self.assertEqual(MAX_RECORD_BYTES, 1536)

    def test_remote_code_executes_only_nvs_reads_and_labels_missing_keys(self):
        class FakeNVS:
            def __init__(self, missing=False, error=None):
                self.missing = missing
                self.error = error
                self.read_keys = []

            def get_blob(self, key, buffer):
                self.read_keys.append(key)
                if self.error is not None:
                    raise OSError(self.error)
                if self.missing:
                    raise OSError("ESP_ERR_NVS_NOT_FOUND")
                raw = json.dumps(_record()).encode("utf-8")
                buffer[:len(raw)] = raw
                return len(raw)

        nvs = FakeNVS()
        output = []
        with mock.patch.dict(sys.modules, {
                "esp32": SimpleNamespace(NVS=lambda namespace: nvs)}):
            exec(remote_read_code("current"), {"print": output.append})
        payload = json.loads(output[0])
        self.assertEqual(nvs.read_keys, ["current"])
        self.assertEqual(payload["record"]["status"], "present")
        self.assertEqual(json.loads(payload["record"]["raw"])["sequence"], 7)

        missing = FakeNVS(missing=True)
        output = []
        with mock.patch.dict(sys.modules, {
                "esp32": SimpleNamespace(NVS=lambda namespace: missing)}):
            exec(remote_read_code("prior"), {"print": output.append})
        self.assertEqual(json.loads(output[0])["record"]["status"], "missing")

        numeric_missing = FakeNVS(error=-0x1102)
        output = []
        with mock.patch.dict(sys.modules, {
                "esp32": SimpleNamespace(NVS=lambda namespace: numeric_missing)}):
            exec(remote_read_code("prior"), {"print": output.append})
        self.assertEqual(json.loads(output[0])["record"]["status"], "missing")

        failed = FakeNVS(error="storage unavailable")
        output = []
        with mock.patch.dict(sys.modules, {
                "esp32": SimpleNamespace(NVS=lambda namespace: failed)}):
            exec(remote_read_code("prior"), {"print": output.append})
        self.assertEqual(json.loads(output[0])["record"]["status"], "error")

    def test_valid_missing_unsupported_corrupt_and_error_records_are_explicit(self):
        valid = _record()
        decoded = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(valid)}),
            "current")
        self.assertEqual(decoded["status"], "ok")
        self.assertEqual(decoded["record"]["stage"],
                         "sqlite_open_migration_enter")
        self.assertEqual(
            decoded["record"]["participants"]["storage"]["stage"],
            "sqlite_open_migration_enter")
        missing = decode_workspace_result(
            _workspace_result("prior", {"status": "missing"}), "prior")
        self.assertEqual(missing["status"], "missing")

        unsupported = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(_record(99))}),
            "current")
        self.assertEqual(unsupported["status"], "unsupported")
        read_error = decode_workspace_result(_workspace_result(
            "prior", {"status": "error", "error": "read failed"}), "prior")
        self.assertEqual(read_error["status"], "error")

        corrupt = decode_workspace_result(
            _workspace_result("current", {"status": "present", "raw": "{"}),
            "current")
        self.assertEqual(corrupt["status"], "corrupt")
        missing_fields = decode_workspace_result(_workspace_result(
            "prior", {"status": "present", "raw": json.dumps({
                "schema_version": 2})}), "prior")
        self.assertEqual(missing_fields["status"], "corrupt")
        invalid_identity = decode_workspace_result(_workspace_result(
            "prior", {"status": "present", "raw": json.dumps(
                _record(release_id="g" * 64))}), "prior")
        self.assertEqual(invalid_identity["status"], "corrupt")

    def test_early_trial_fields_are_optional_and_validated_for_schema_two(self):
        old = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(_record())}),
            "current")
        self.assertEqual(old["status"], "ok")
        self.assertIsNone(old["record"]["startup_elapsed_ms"])
        self.assertIsNone(old["record"]["candidate_transaction_id"])

        early_record = _record(
            elapsed_ms=17, trial=1, candidate_tx="a" * 64,
            poc_generation=117, poc_slot=1, payload_path="cold")
        early = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(early_record)}),
            "current")
        self.assertEqual(early["status"], "ok")
        self.assertEqual(early["record"]["startup_elapsed_ms"], 17)
        self.assertEqual(early["record"]["candidate_transaction_id"], "a" * 64)
        self.assertEqual(early["record"]["poc_trial_generation"], 117)
        self.assertEqual(early["record"]["poc_candidate_slot"], 1)
        self.assertEqual(early["record"]["release_payload_path"], "cold")
        legacy_trial = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(
                _record(trial=1, poc_generation=0, poc_slot=255))}), "current")
        self.assertEqual(legacy_trial["status"], "ok")
        self.assertIsNone(legacy_trial["record"]["poc_candidate_slot"])

        malformed = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(
                _record(poc_generation="117"))}), "current")
        self.assertEqual(malformed["status"], "corrupt")
        inconsistent = decode_workspace_result(_workspace_result(
            "current", {"status": "present", "raw": json.dumps(
                _record(trial=0, poc_generation=117, poc_slot=1))}), "current")
        self.assertEqual(inconsistent["status"], "corrupt")

    def test_workspace_failure_and_truncated_output_do_not_look_like_empty_nvs(self):
        self.assertEqual(
            decode_workspace_result({"status": "error", "error": "offline"},
                                    "current")["status"], "error")
        result = _workspace_result("current", {"status": "missing"},
                                   output_truncated=True)
        self.assertEqual(decode_workspace_result(result, "current")["status"],
                         "error")

    def test_reader_uses_bounded_generic_workspace_executions(self):
        class FakeClient:
            calls = []

            def execute(self, code):
                self.calls.append(code)
                key = "current" if 'key = "current"' in code else "prior"
                record = {"status": "present", "raw": json.dumps(_record())} \
                    if key == "current" else {"status": "missing"}
                return _workspace_result(key, record)

        client = FakeClient()
        result = read_startup_diagnostics(client, namespace_exists=True)
        self.assertEqual(len(client.calls), 2)
        self.assertEqual(client.calls[0], remote_read_code("current"))
        self.assertEqual(client.calls[1], remote_read_code("prior"))
        self.assertEqual(result["records"]["current"]["status"], "ok")
        self.assertEqual(result["records"]["prior"]["status"], "missing")

    def test_existing_workspace_cli_accepts_startup_diagnostics_command(self):
        args = _parser().parse_args(["startup-diagnostics"])
        self.assertEqual(args.command, "startup-diagnostics")
        self.assertFalse(args.namespace_exists)
        attested = _parser().parse_args([
            "startup-diagnostics", "--namespace-exists"])
        self.assertTrue(attested.namespace_exists)

    def test_default_reader_fails_closed_without_remote_nvs_constructor(self):
        class FakeClient:
            calls = []

            def execute(self, code):
                self.calls.append(code)
                raise AssertionError("default must not reach workspace")

        client = FakeClient()
        result = read_startup_diagnostics(client)
        self.assertEqual(result["status"], "unsupported")
        self.assertEqual(client.calls, [])
        self.assertIn("read-write", result["message"])

    def test_default_cli_never_loads_endpoint_or_opens_workspace(self):
        with mock.patch("tools.workspace.load_config") as load_config, \
                mock.patch("sys.stdout", new_callable=io.StringIO) as output:
            code = workspace_main(["startup-diagnostics"])
        self.assertEqual(code, 2)
        load_config.assert_not_called()
        self.assertEqual(json.loads(output.getvalue())["status"], "unsupported")


if __name__ == "__main__":
    unittest.main()
