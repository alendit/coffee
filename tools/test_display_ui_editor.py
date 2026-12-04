"""Host integration checks for the generic-workspace display source helper."""
import binascii
from contextlib import redirect_stdout
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

from firmware import display_ui_runtime
from firmware.display_ui_runtime import DisplayUIRuntime
from firmware.workspace import Workspace
from tools.display_ui_editor import DisplayUIEditor
from tools.workspace_connection import WorkspaceConnectionError
from tools import workspace as workspace_cli


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ("def compose(snapshot, wifi_connected=False, lcc_active=False, "
          "gicar_active=False, firmware_version='test'):\n"
          "    return [['fillScreen', 1], ['drawString', 'edited', 8, 6], "
          "['drawValue', 'temperature', '%.1f C', '--.- C', 8, 37, False]]\n").encode()


class Native:
    def __init__(self):
        self.frame = None
        self.published_frames = []
        self.wake_calls = []

    def runtime_profile_snapshot(self):
        return {"ok": True, "baseline_only": True, "tasks": []}

    def snapshot(self):
        return {"temperature_c": 92.0, "sample_age_ms": 0,
                "effective_target_temperature_c": 94.0, "heater_percent": 50,
                "timer_text": "READY", "steam_mode": False,
                "steam_mode_known": True, "temperature_graph_60s": [],
                "heater_graph_60s": [], "lcc_bytes": 0, "gicar_bytes": 0}

    def data_status(self):
        return {"display_ui_available": int(self.frame is not None),
                "display_ui_stale": int(self.frame is None),
                "display_ui_generation": int(self.frame is not None),
                "display_ui_errors": 0,
                "display_ui_command_count": len(self.frame or ())}

    def display_ui_validate(self, commands, geometry_generation=None):
        return bool(commands and commands[0][0] == "fillScreen")

    def display_ui_publish(self, commands, geometry_generation=None):
        self.frame = json.loads(json.dumps(commands))
        self.published_frames.append(self.frame)
        return {"published": True, "command_count": len(commands)}

    def display_ui_wake(self, expected_runtime, seconds=10):
        self.wake_calls.append((expected_runtime, seconds))
        return {"status": "ok", "wake_requested": True,
                "seconds": seconds, "runtime_id": expected_runtime}

    def display_capture_request(self, *args): return {}
    def display_capture_status(self, *args): return {}
    def display_capture_read(self, *args): return {}
    def display_capture_release(self, *args): return {}
    def set_target(self, *args): return {}
    def job(self, *args): return {}
    def log_files(self, *args): return []
    def uart_capture_settings(self, *args): return {"enabled": False}
    def flow_debug_capture_settings(self, *args): return {"enabled": False}
    def request_log_range(self, *args): return {}
    def enqueue_command(self, *args): return {}
    def command_status(self, *args): return {}
    def recipe_selected(self, *args): return {}
    def recipe_page(self, *args): return {}
    def recipe_detail(self, *args): return {}
    def recipe_create(self, *args): return {}
    def recipe_revise(self, *args): return {}
    def recipe_archive(self, *args): return {}
    def recipe_select(self, *args): return {}
    def pump_strength_status(self, *args): return {}
    def pump_strength_override(self, *args): return True
    def pump_strength_reset(self, *args): return True
    def shot_job(self, *args): return {}
    def shot_page(self, *args): return {}
    def shot_detail(self, *args): return {}
    def shot_samples(self, *args): return {}
    def shot_scale_events(self, *args): return {}
    def shot_health(self, *args): return {}
    def shot_live_summary(self, *args): return {}
    def status(self, *args): return {}


class WorkspaceWorkerClient:
    def __init__(self, workspace):
        self.hello = {"runtime_id": "runtime-test"}
        self.workspace = workspace
        self.calls = []
        self.unknown_after = None
        self._unknown_sent = False
        self.reconcile_requests = []
        self.reconcile_unknown = False

    def execute(self, code, context_id="default", on_request_id=None):
        self.calls.append(code)
        request_id = "host-test:%d" % len(self.calls)
        if on_request_id is not None:
            on_request_id(request_id)
        completed = False
        with mock.patch.dict(sys.modules, {"ubinascii": binascii}):
            accepted = self.workspace.submit(
                request_id, code, context_id,
                expected_runtime=self.hello["runtime_id"])
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                job = self.workspace.job(accepted["job_id"])
                if job["state"] == "completed":
                    completed = True
                    break
                time.sleep(0.002)
        if not completed:
            raise AssertionError("real Workspace worker did not finish display UI call")
        if job["result"].get("output_truncated"):
            raise AssertionError("workspace truncated display source operation output")
        if self.unknown_after and not self._unknown_sent and \
                self.unknown_after in code:
            self._unknown_sent = True
            raise WorkspaceConnectionError(
                "outcome is pending", code="unknown_outcome",
                request_id=request_id)
        result = dict(job["result"])
        result["request_id"] = request_id
        return result

    def reconcile(self, request_id):
        self.reconcile_requests.append(request_id)
        if self.reconcile_unknown:
            return {"status": "unknown", "request_id": request_id,
                    "reason": "not_retained"}
        observed = self.workspace.reconcile(
            request_id, expected_runtime=self.hello["runtime_id"])
        if observed.get("status") == "recorded":
            job = observed.get("job") or {}
            observed["result"] = job.get("result")
            observed["job_id"] = job.get("job_id")
        return observed


class DisplayUIEditorTests(unittest.TestCase):
    def make_client(self, overlay, unknown_after=None, reconcile_unknown=False):
        native = Native()
        runtime = DisplayUIRuntime(native, "runtime-test", "release-a",
                                   "20261016232029", overlay_dir=str(overlay),
                                   baseline_path=str(ROOT / "firmware/display_ui.py"))
        workspace = Workspace("runtime-test", native, lambda: {}, {}, "a" * 64,
                              display_ui=runtime)
        # CPython 3.14 rejects MicroPython's 12 KiB thread-stack request; use
        # the host default stack for this behavioral worker fixture.
        with mock.patch("firmware.workspace._thread.stack_size", return_value=0):
            workspace.start()
        client = WorkspaceWorkerClient(workspace)
        client.unknown_after = unknown_after
        client.reconcile_unknown = reconcile_unknown
        return client, runtime, native

    def test_live_render_uses_shared_machine_snapshot_provider(self):
        native = Native()
        provider_snapshot = {"temperature_c": 71.5, "sample_age_ms": 0,
                             "effective_target_temperature_c": 93.0,
                             "heater_percent": 12, "timer_text": "READY",
                             "steam_mode": False, "steam_mode_known": True,
                             "temperature_graph_60s": [],
                             "heater_graph_60s": [], "lcc_bytes": 0,
                             "gicar_bytes": 0, "service_marker": "shared"}
        observed = []

        def compose(snapshot, *_args):
            observed.append(snapshot)
            return [["fillScreen", 1],
                    ["drawString", str(snapshot["service_marker"]), 8, 6]]

        with tempfile.TemporaryDirectory(prefix="coffee-ui-shared-snapshot-") as directory:
            runtime = DisplayUIRuntime(native, "runtime-test", "release-a",
                "20261016232029", overlay_dir=directory,
                baseline_path=str(ROOT / "firmware/display_ui.py"),
                snapshot_provider=lambda: provider_snapshot)
            runtime._active_compose = compose
            self.assertTrue(runtime._render_once())
        self.assertEqual(len(observed), 1)
        self.assertIs(observed[0], provider_snapshot)
        self.assertEqual(native.frame[1][1], "shared")

    def test_settings_route_keeps_replaceable_monitor_composer_active(self):
        native = Native()
        provider_snapshot = {
            "display_geometry": {"rotation": 1, "width": 320,
                                 "height": 240, "generation": 1},
            "temperature_c": 71.5,
            "steam_mode": False, "steam_mode_known": True,
            "lcc_bytes": 1, "gicar_bytes": 1,
            "brew_temperature": {
                "sensor_temperature_c": 100.0,
                "brew_reference_temperature_c": 94.0,
                "boiler_target_temperature_c": 104.0,
                "estimated_flow_ml_s": 2.0,
            },
            "brew_temperature_ui": {
                "page": "settings", "page_index": 0, "page_count": 5,
                "enabled": False, "control_phase": "armed",
                "save_state": "saved", "fields": [],
            },
        }
        calls = []

        def replaceable(snapshot, *_args):
            calls.append(snapshot["temperature_c"])
            return [["fillScreen", 1],
                    ["drawValue", "temperature", "%.1f C", "--.- C",
                     8, 37, False]]

        with tempfile.TemporaryDirectory(prefix="coffee-ui-settings-route-") as directory:
            runtime = DisplayUIRuntime(native, "runtime-test", "release-a",
                "20261016232029", overlay_dir=directory,
                baseline_path=str(ROOT / "firmware/display_ui.py"),
                snapshot_provider=lambda: provider_snapshot)
            runtime._active_compose = replaceable
            with mock.patch.object(display_ui_runtime._thread,
                                   "start_new_thread") as start_worker:
                status = runtime.start()
                start_worker.assert_not_called()
            self.assertEqual(status["worker_state"], "native")
            self.assertEqual(calls, [])
            strings = [command[1] for command in native.frame
                       if command[0] == "drawString"]
            self.assertIn("BREW SETTINGS", strings)

            published = len(native.published_frames)
            runtime.service()
            self.assertEqual(len(native.published_frames), published)
            self.assertEqual(calls, [])

            provider_snapshot["brew_temperature_ui"]["page"] = "monitor"
            runtime.service()
            self.assertEqual(calls, [71.5])
            self.assertEqual(native.frame[1][0], "drawValue")
            self.assertEqual(native.frame[1][1], "temperature")

            published = len(native.published_frames)
            provider_snapshot["temperature_c"] = 82.0
            runtime.service()
            self.assertEqual(calls, [71.5])
            self.assertEqual(len(native.published_frames), published)
            self.assertEqual(native.frame[1][1], "temperature",
                             "live values stay native bindings in the retained layout")

            provider_snapshot["display_geometry"]["generation"] = 2
            runtime.service()
            self.assertEqual(calls, [71.5, 82.0])
            self.assertEqual(len(native.published_frames), published + 1)

            provider_snapshot["brew_temperature_ui"]["page"] = "settings"
            runtime.service()
            self.assertEqual(calls, [71.5, 82.0])
            strings = [command[1] for command in native.frame
                       if command[0] == "drawString"]
            self.assertIn("BREW SETTINGS", strings)
            published = len(native.published_frames)
            runtime.service()
            self.assertEqual(len(native.published_frames), published)

    def test_preview_is_nonactivating_and_commit_reset_publish_immediately(self):
        native = Native()
        with tempfile.TemporaryDirectory(prefix="coffee-ui-preview-commit-") as directory:
            runtime = DisplayUIRuntime(native, "runtime-test", "release-a",
                "20261016232029", overlay_dir=directory,
                baseline_path=str(ROOT / "firmware/display_ui.py"))
            status = runtime.start()
            self.assertEqual(status["worker_state"], "native")
            baseline_frame = native.frame
            publications = len(native.published_frames)
            transfer_id = "c" * 32
            revision = status["active_revision"]
            digest = hashlib.sha256(SOURCE).hexdigest()
            runtime.replace_begin(transfer_id, "runtime-test", revision,
                                  len(SOURCE), digest)
            runtime.replace_write(transfer_id, "runtime-test", 0, SOURCE)

            preview = runtime.replace_preview(transfer_id, "runtime-test",
                                              revision)
            self.assertTrue(preview["valid"])
            self.assertFalse(preview["persisted"])
            self.assertFalse(preview["activated"])
            self.assertEqual(len(native.published_frames), publications)
            self.assertEqual(native.frame, baseline_frame)
            self.assertEqual(runtime.status()["active_source"], "baseline")

            committed = runtime.replace_commit(transfer_id, "runtime-test",
                                               revision)
            self.assertTrue(committed["committed"])
            self.assertTrue(committed["persisted"])
            self.assertEqual(len(native.published_frames), publications + 1)
            self.assertEqual(native.frame[1][1], "edited")
            self.assertEqual(native.frame[2][0], "drawValue")
            publications += 1

            reset = runtime.reset("runtime-test", committed["active_revision"])
            self.assertTrue(reset["reset"])
            self.assertEqual(len(native.published_frames), publications + 1)
            self.assertEqual(native.frame, baseline_frame)

    def test_generic_execute_helper_replaces_and_reads_source_in_bounded_slices(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-cli-") as directory:
            client, runtime, native = self.make_client(directory)
            editor = DisplayUIEditor(client)
            # With ASCII-escaped JSON, 128 astral code points remain bounded
            # below the workspace output cap, while a 512-character request
            # would exceed it. Keep this on the real Workspace worker path.
            non_ascii_comments = ("#" + "😀" * 127 + "\n") * 20
            non_ascii_comments = non_ascii_comments.encode("utf-8")
            replacement = b"print('candidate loaded')\n" + non_ascii_comments + SOURCE
            with tempfile.NamedTemporaryFile(dir=directory, delete=False) as source_file:
                source_file.write(replacement)
                source_path = source_file.name
            publications = len(native.published_frames)
            replaced = editor.replace(source_path)
            self.assertEqual(replaced["status"], "ok")
            self.assertTrue(replaced["committed"])
            self.assertEqual(len(native.published_frames), publications + 1,
                             "preview stays inactive and commit installs synchronously")
            self.assertEqual(native.frame[1][1], "edited")
            self.assertEqual(native.frame[2][0], "drawValue")
            self.assertEqual(native.frame[2][1], "temperature")
            active = editor.read_source("active")
            self.assertEqual(active["status"], "ok")
            self.assertEqual(active["source_bytes"], replacement)
            self.assertEqual(active["revision"], hashlib.sha256(replacement).hexdigest())
            self.assertTrue(any("edit_write(" in call for call in client.calls))
            source_calls = [call for call in client.calls if ".ui_source(" in call]
            self.assertGreater(len(source_calls), 10)
            self.assertTrue(all(", 128)" in call
                                for call in source_calls))

    def test_unknown_write_and_commit_reconcile_without_replaying_effects(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-unknown-write-") as directory:
            client, runtime, native = self.make_client(directory,
                                                       unknown_after="edit_write(")
            with tempfile.NamedTemporaryFile(dir=directory, delete=False) as source_file:
                source_file.write(SOURCE)
                source_path = source_file.name
            result = DisplayUIEditor(client).replace(source_path)
            self.assertTrue(result["committed"])
            writes = [call for call in client.calls if "edit_write(" in call]
            self.assertEqual(len(writes), 1)
            self.assertFalse(client.reconcile_requests)
            self.assertTrue(any("edit_status(" in call for call in client.calls))

        with tempfile.TemporaryDirectory(prefix="coffee-ui-unknown-commit-") as directory:
            client, runtime, native = self.make_client(directory,
                                                       unknown_after="edit_commit(",
                                                       reconcile_unknown=True)
            with tempfile.NamedTemporaryFile(dir=directory, delete=False) as source_file:
                source_file.write(SOURCE)
                source_path = source_file.name
            result = DisplayUIEditor(client).replace(source_path)
            self.assertTrue(result["committed"])
            self.assertTrue(result["reconciled"])
            commits = [call for call in client.calls if "edit_commit(" in call]
            self.assertEqual(len(commits), 1)
            self.assertEqual(client.reconcile_requests, ["host-test:5"])
            self.assertTrue(any("ui_status(" in call for call in client.calls))

    def test_unknown_source_slice_reconciles_exact_request_and_continues_export(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-unknown-source-") as directory:
            client, _runtime, _native = self.make_client(
                directory, unknown_after="ui_source('baseline', 1024, 128)")
            result = DisplayUIEditor(client).read_source("baseline")
            expected = (ROOT / "firmware/display_ui.py").read_bytes()
            self.assertEqual(result["status"], "ok")
            self.assertEqual(result["source_bytes"], expected)
            self.assertEqual(result["revision"], hashlib.sha256(expected).hexdigest())
            self.assertTrue(client._unknown_sent)
            self.assertEqual(client.reconcile_requests, ["host-test:9"])
            source_calls = [call for call in client.calls if ".ui_source(" in call]
            source_chars = len(expected.decode("utf-8"))
            expected_pages = (source_chars + 127) // 128
            self.assertEqual(len(source_calls), expected_pages)
            self.assertIn("ui_source('baseline', 0, 128)", source_calls[0])
            self.assertIn("ui_source('baseline', 1024, 128)", source_calls[8])

    def test_busy_source_slice_retries_and_full_export_succeeds(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-busy-source-") as directory:
            client, runtime, _native = self.make_client(directory)
            expected = (ROOT / "firmware/display_ui.py").read_bytes()
            runtime._lock.acquire()

            def release_after_contention():
                time.sleep(0.15)
                runtime._lock.release()

            unlocker = threading.Thread(target=release_after_contention, daemon=True)
            unlocker.start()
            result = DisplayUIEditor(client).read_source("baseline")
            unlocker.join(timeout=2)

            self.assertFalse(unlocker.is_alive())
            self.assertEqual(result["status"], "ok")
            self.assertEqual(result["source_bytes"], expected)
            self.assertEqual(result["revision"], hashlib.sha256(expected).hexdigest())
            source_calls = [call for call in client.calls if ".ui_source(" in call]
            expected_pages = (len(expected.decode("utf-8")) + 127) // 128
            self.assertGreater(len(source_calls), expected_pages)
            self.assertLessEqual(len(source_calls), expected_pages + 8)
            self.assertFalse(client.reconcile_requests)

    def test_admission_busy_retries_reads_but_not_reset(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-admission-busy-") as directory:
            client, runtime, _native = self.make_client(directory)
            execute = client.execute
            attempts = []
            busy = {"status": "error", "request_id": "host-admission:1",
                    "error": {"code": "busy", "message": "workspace admission is busy"}}

            def admit_after_busy(code, *args, **kwargs):
                attempts.append(code)
                return busy if len(attempts) == 1 else execute(code, *args, **kwargs)

            with mock.patch.object(client, "execute", side_effect=admit_after_busy):
                status = DisplayUIEditor(client).status()
            self.assertEqual(status["active_revision"], runtime.status()["active_revision"])
            self.assertEqual(len(attempts), 2)

            editor = DisplayUIEditor(client)
            with mock.patch.object(editor, "status", return_value=status), \
                    mock.patch.object(client, "execute", return_value=busy) as rejected:
                reset = editor.reset()
            self.assertEqual(reset["error"]["code"], "busy")
            self.assertEqual(reset["operation"], "ui_reset")
            rejected.assert_called_once()

    def test_sustained_source_and_status_busy_return_with_identity(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-busy-status-") as directory:
            client, runtime, _native = self.make_client(directory)
            runtime._lock.acquire()
            try:
                editor = DisplayUIEditor(client)
                source_started = time.monotonic()
                source_result = editor.source("baseline")
                source_elapsed = time.monotonic() - source_started
                status_started = time.monotonic()
                status_result = editor.status()
                status_elapsed = time.monotonic() - status_started
            finally:
                runtime._lock.release()
            self.assertEqual(source_result["status"], "error")
            self.assertEqual(source_result["error"]["code"], "busy")
            self.assertEqual(source_result["error"]["message"],
                             "display source is being switched")
            self.assertEqual(source_result["operation"], "ui_source")
            self.assertTrue(source_result["request_id"].startswith("host-test:"))
            self.assertLess(source_elapsed, 1.6)
            self.assertEqual(status_result["status"], "busy")
            self.assertEqual(status_result["operation"], "ui_status")
            self.assertTrue(status_result["request_id"].startswith("host-test:"))
            self.assertLess(status_elapsed, 1.6)
            source_calls = [call for call in client.calls if "ui_source(" in call]
            status_calls = [call for call in client.calls if "ui_status(" in call]
            self.assertGreater(len(source_calls), 1)
            self.assertLessEqual(len(source_calls), 30)
            self.assertGreater(len(status_calls), 1)
            self.assertLessEqual(len(status_calls), 30)
            self.assertFalse(client.reconcile_requests)

    def test_reset_and_saved_source_empty_state_use_generic_calls(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-reset-helper-") as directory:
            client, runtime, _ = self.make_client(directory)
            editor = DisplayUIEditor(client)
            saved = editor.read_source("saved")
            self.assertEqual(saved["status"], "ok")
            self.assertEqual(saved["source_bytes"], b"")
            reset = editor.reset()
            self.assertEqual(reset["status"], "ok")
            self.assertTrue(reset["reset"])

    def test_explicit_wake_uses_workspace_call_and_is_bounded(self):
        with tempfile.TemporaryDirectory(prefix="coffee-ui-wake-helper-") as directory:
            client, _runtime, native = self.make_client(directory)
            editor = DisplayUIEditor(client)
            result = editor.wake(7)
            self.assertEqual(result, {"status": "ok", "wake_requested": True,
                                      "seconds": 7, "runtime_id": "runtime-test"})
            self.assertEqual(native.wake_calls, [("runtime-test", 7)])
            invalid = editor.wake(True)
            self.assertEqual(invalid["status"], "error")
            self.assertEqual(native.wake_calls, [("runtime-test", 7)])
            self.assertEqual(workspace_cli._parser().parse_args(
                ["display-ui", "wake"]).seconds, 10)
            self.assertEqual(workspace_cli._parser().parse_args(
                ["display-ui", "wake", "--seconds", "30"]).seconds, 30)
            with self.assertRaises(SystemExit):
                workspace_cli._parser().parse_args(
                    ["display-ui", "wake", "--seconds", "31"])

            class Client:
                def __init__(self, _config):
                    pass

                def __enter__(self):
                    return self

                def __exit__(self, *_args):
                    return None

            class Editor:
                def __init__(self, _client):
                    pass

                def wake(self, requested_seconds):
                    return {"status": "ok", "wake_requested": True,
                            "seconds": requested_seconds}

            output = io.StringIO()
            with mock.patch.object(workspace_cli, "load_config", return_value={}), \
                    mock.patch.object(workspace_cli, "WorkspaceClient", Client), \
                    mock.patch.object(workspace_cli, "DisplayUIEditor", Editor), \
                    redirect_stdout(output):
                result_code = workspace_cli.main([
                    "--config", "unused", "display-ui", "wake", "--seconds", "6"])
            self.assertEqual(result_code, 0)
            self.assertEqual(json.loads(output.getvalue())["seconds"], 6)

    def test_display_ui_cli_exits_nonzero_for_failed_or_unknown_operations(self):
        class Client:
            def __init__(self, _config):
                pass

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                return None

        for result in (
                {"status": "error", "valid": False,
                 "transfer_id": "a" * 32, "error": {"message": "invalid source"}},
                {"status": "unknown", "request_id": "request-1",
                 "transfer_id": "b" * 32, "replay": False}):
            output = io.StringIO()
            with mock.patch.object(workspace_cli, "WorkspaceClient", Client), \
                    redirect_stdout(output):
                code = workspace_cli._run_display_ui({}, lambda _client: result)
            self.assertEqual(code, 2)
            self.assertEqual(json.loads(output.getvalue()), result)

        output = io.StringIO()
        with mock.patch.object(workspace_cli, "WorkspaceClient", Client), \
                redirect_stdout(output):
            code = workspace_cli._run_display_ui(
                {}, lambda _client: {"active_source": "baseline"})
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(output.getvalue())["active_source"], "baseline")
        args = workspace_cli._parser().parse_args(
            ["display-ui", "source", "active"])
        self.assertEqual(args.limit, 128)


if __name__ == "__main__":
    unittest.main()
