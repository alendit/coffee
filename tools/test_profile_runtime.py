"""Host witnesses for bounded CPU, HTTP, and render profiling tools."""
import ast
from contextlib import redirect_stderr
import gzip
import io
import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest import mock
from types import ModuleType, SimpleNamespace

from tools import profile_runtime as probe
from tools.workspace_connection import WorkspaceConnectionError


RUNTIME = "runtime-profile-test"


def profile_sample(runtime_id=RUNTIME, sampled_at=2000, interval=1000,
                   complete=True, counter_valid=True, core_count=2):
    return {
        "ok": True, "busy": False, "runtime_id": runtime_id,
        "sampled_at_us": sampled_at, "interval_us": interval,
        "baseline_only": False, "complete": complete,
        "counter_valid": counter_valid, "core_count": core_count,
        "tasks": [{"id": 1, "name": "IDLE0", "role": None,
                   "delta_us": 500, "delta_valid": True,
                   "cpu_share_percent": 25.0}],
    }


def profile_baseline(runtime_id=RUNTIME, sampled_at=1000):
    return {"ok": True, "busy": False, "runtime_id": runtime_id,
            "sampled_at_us": sampled_at, "interval_us": 0,
            "baseline_only": True, "complete": False,
            "counter_valid": True, "core_count": 2, "tasks": []}


class ProfileValidationTests(unittest.TestCase):
    def test_cpu_summary_keeps_native_two_core_share_and_labels_one_core(self):
        baseline = profile_baseline()
        sample = profile_sample()
        valid, reason = probe.validate_profile_pair(baseline, sample, RUNTIME)
        self.assertTrue(valid, reason)
        result = probe._cpu_summary(baseline, sample, RUNTIME, 1.25)
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["tasks"][0]["one_core_percent"], 50.0)
        self.assertEqual(result["tasks"][0]["two_core_share_percent"], 25.0)
        self.assertEqual(result["sample"], sample)

    def test_rejects_invalid_identity_baseline_counter_and_time_intervals(self):
        baseline = profile_baseline()
        sample = profile_sample()
        cases = [
            (baseline, profile_sample(runtime_id="other"), "identity"),
            (baseline, profile_sample(complete=False), "incomplete"),
            (baseline, profile_sample(counter_valid=False), "counters"),
            (baseline, profile_sample(interval=0), "timestamps"),
            (baseline, profile_sample(sampled_at=3000), "baseline"),
            (profile_baseline(sampled_at=500), sample, "baseline"),
        ]
        for before, after, expected in cases:
            with self.subTest(expected=expected, after=after):
                valid, reason = probe.validate_profile_pair(
                    before, after, RUNTIME)
                self.assertFalse(valid)
                self.assertIn(expected, reason)

    def test_rejects_invalid_task_delta_and_core_count(self):
        sample = profile_sample()
        sample["tasks"][0]["delta_valid"] = False
        self.assertIn("task delta", probe.validate_profile_pair(
            profile_baseline(), sample, RUNTIME)[1])
        sample = profile_sample(core_count=0)
        self.assertIn("core count", probe.validate_profile_pair(
            profile_baseline(), sample, RUNTIME)[1])
        sample = profile_sample()
        sample["tasks"][0]["cpu_share_percent"] = float("nan")
        self.assertIn("core-share", probe.validate_profile_pair(
            profile_baseline(), sample, RUNTIME)[1])

    def test_incomplete_cpu_interval_is_preserved_but_not_reported_as_a_delta(self):
        client = FakeWorkspaceClient(FakeDisplay(FakeNative()))
        client.display.native.profiles = [
            profile_baseline(), profile_sample(complete=False)]
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_cpu(client, 1)
        self.assertEqual(result["status"], "incomplete")
        self.assertFalse(result["sample"]["complete"])
        self.assertEqual(result["tasks"], [])


class CliAndBoundsTests(unittest.TestCase):
    def test_cli_defaults_are_read_only_and_evidence_output_is_required(self):
        parser = probe._parser()
        args = parser.parse_args(["cpu", "--output", "cpu.json"])
        self.assertEqual(args.wait, 5.0)
        args = parser.parse_args(["http", "--output", "http.json"])
        probe._validate_args(args, parser)
        self.assertEqual((args.path, args.count, args.interval),
                         ("state", 10, 0.1))
        recording = parser.parse_args(["http", "--path", "recording",
            "--shot-id", "shot-one", "--output", "recording.json"])
        probe._validate_args(recording, parser)
        self.assertEqual((recording.path, recording.shot_id),
                         ("recording", "shot-one"))
        self.assertEqual(recording.count, 1)
        args = parser.parse_args(["render", "--output", "render.json"])
        self.assertFalse(args.wake)
        self.assertEqual(args.wake_seconds, 10)
        with redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                parser.parse_args(["cpu"])

    def test_target_requests_are_compiled_and_stay_within_workspace_limits(self):
        owner = "a" * 32
        variable = "_coffee_perf_cpu_" + owner
        codes = [
            probe._target_profile_capture_code(variable),
            probe._target_profile_capture_code(variable, append=True),
            probe._target_profile_chunk_code(variable, owner, 0, 0, 700),
            probe._target_profile_cleanup_code(variable, owner),
            probe._render_install_code(owner, RUNTIME),
            probe._render_baseline_code(owner),
            probe._render_finish_code(owner),
            probe._render_restore_only_code(owner),
            probe._render_chunk_code(owner, "measurement", 0, 700),
            probe._render_chunk_code(owner, "profile_sample", 0, 700),
            probe._render_cleanup_code(owner),
            probe._render_state_probe_code(),
        ]
        for code in codes:
            self.assertLessEqual(len(code.encode("utf-8")), 4096)
            compile(code, "<probe-test>", "exec")
            self.assertNotIn("import main", code)
        with self.assertRaises(probe.ProbeError):
            probe._ensure_code_size("x" * 4097)


class ReconciliationTests(unittest.TestCase):
    class Client:
        execution_timeout = 1
        hello = {"runtime_id": RUNTIME}

        def __init__(self, recorded):
            self.recorded = recorded
            self.execute_calls = 0
            self.reconciled = []

        def execute(self, code, on_request_id=None):
            self.execute_calls += 1
            if on_request_id:
                on_request_id("probe-request-1")
            raise WorkspaceConnectionError(
                "lost response", code="unknown_outcome",
                request_id="probe-request-1")

        def reconcile(self, request_id):
            self.reconciled.append(request_id)
            if not self.recorded:
                return {"status": "missing", "request_id": request_id}
            return {"status": "recorded", "request_id": request_id,
                    "job": {"job_id": 7, "request_id": request_id,
                            "state": "completed",
                            "result": {"status": "ok", "output": "ready",
                                       "output_truncated": False}}}

    def test_unknown_request_reconciles_same_identity_without_replay(self):
        client = self.Client(recorded=True)
        result = probe.execute_code(client, "print('ready')")
        self.assertEqual(result["output"], "ready")
        self.assertEqual(client.execute_calls, 1)
        self.assertEqual(client.reconciled, ["probe-request-1"])

    def test_unknown_unrecorded_request_is_not_replayed(self):
        client = self.Client(recorded=False)
        with self.assertRaises(probe.ProbeError):
            probe.execute_code(client, "print('ready')")
        self.assertEqual(client.execute_calls, 1)
        self.assertEqual(client.reconciled, ["probe-request-1"])


class HttpProbeTests(unittest.TestCase):
    class Response:
        status = 200

        def read(self, _limit):
            return b"{}"

    class Connection:
        def __init__(self, host, port, timeout):
            self.args = (host, port, timeout)
            self.headers = None
            self.closed = False

        def connect(self):
            return None

        def request(self, method, path, headers):
            self.method, self.path, self.headers = method, path, headers

        def getresponse(self):
            return HttpProbeTests.Response()

        def close(self):
            self.closed = True

    def test_http_sample_measures_connect_first_byte_total_without_secret_output(self):
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80",
            "token": "private-test-token"})()
        times = iter((1.0, 1.01, 1.04, 1.08))
        created = []

        def factory(host, port, timeout):
            item = self.Connection(host, port, timeout)
            created.append(item)
            return item

        result = probe._http_sample(connection, "/v1/state", 3,
                                    factory, lambda: next(times))
        self.assertEqual(result["status"], 200)
        self.assertEqual(result["connect_ms"], 10.0)
        self.assertEqual(result["first_byte_ms"], 40.0)
        self.assertEqual(result["total_ms"], 80.0)
        self.assertEqual(created[0].headers["Authorization"],
                         "Bearer private-test-token")
        self.assertTrue(created[0].closed)
        self.assertNotIn("private-test-token", json.dumps(result))

    def test_http_sample_resolves_default_factory_without_local_module_shadowing(self):
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80", "token": "secret"})()
        client = SimpleNamespace(connection=connection,
                                 hello={"runtime_id": RUNTIME})
        created = []

        def default_factory(host, port, timeout):
            item = self.Connection(host, port, timeout)
            created.append((host, port, timeout, item))
            return item

        with mock.patch.object(probe.http.client, "HTTPConnection",
                               default_factory):
            result = probe.run_http(client, "state", 1, 0, 4)
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["samples"][0]["status"], 200)
        self.assertEqual(created[0][:3], ("controller.test", 80, 4))
        self.assertTrue(created[0][3].closed)

    def test_http_error_text_is_redacted_and_request_remains_bounded(self):
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80", "token": "secret"})()

        class Broken(HttpProbeTests.Connection):
            def connect(self):
                raise RuntimeError("failed Bearer secret")

        result = probe._http_sample(connection, "/v1/config", 1,
                                    Broken, lambda: 1.0)
        self.assertIn("[redacted]", result["error"])
        self.assertNotIn("secret", json.dumps(result))

    def test_http_output_file_contains_metrics_without_credentials(self):
        token = "output-secret"
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80", "token": token})()
        client = type("Client", (), {
            "hello": {"runtime_id": RUNTIME}, "connection": connection})()
        sample = {"path": "/v1/state", "status": 200, "connect_ms": 1.0,
                  "first_byte_ms": 2.0, "total_ms": 3.0,
                  "body_bytes": 2, "body_truncated": False, "error": None}
        with mock.patch.object(probe, "_http_sample", return_value=sample):
            result = probe.run_http(client, "state", 1, 0, 1)
        path = Path(tempfile.mkdtemp()) / "http.json"
        probe._write_json(path, result)
        saved = path.read_text(encoding="utf-8")
        self.assertEqual(result["status"], "ok")
        self.assertIn("first_byte_ms", saved)
        self.assertNotIn(token, saved)

    def test_recording_http_reads_complete_large_body_and_reports_phase_counts(self):
        body = json.dumps({
            "shot": {"id": "shot-one"},
            "samples": {"items": [{"sample_index": i} for i in range(65)],
                        "eof": True},
            "scale_events": {"items": [{"event_sequence": i} for i in range(130)],
                             "eof": True},
            "error": None,
            "diagnostics": {"sample_pages": 2, "scale_event_pages": 3,
                            "sqlite_us": 12345},
            "padding": "x" * 20000}).encode("utf-8")
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80", "token": "secret"})()
        client = type("Client", (), {
            "hello": {"runtime_id": RUNTIME}, "connection": connection})()
        observed = {"limits": []}

        class LargeResponse:
            status = 200
            def getheader(self, _name): return None
            def read(self, limit):
                observed["limits"].append(limit)
                return body[:limit]

        class LargeConnection(HttpProbeTests.Connection):
            def getresponse(self): return LargeResponse()

        with mock.patch.object(probe.http.client, "HTTPConnection",
                               LargeConnection):
            result = probe.run_http(client, "recording", 1, 0, 15,
                                    shot_id="shot-one")
            truncated = probe.run_http(client, "recording", 1, 0, 15,
                shot_id="shot-one", max_body_bytes=1024)
        sample = result["samples"][0]
        self.assertEqual(result["status"], "ok")
        self.assertGreater(len(body), probe.MAX_RESPONSE_BYTES)
        self.assertEqual(observed["limits"], [1024 * 1024 + 1, 1025])
        self.assertFalse(sample["body_truncated"])
        self.assertEqual(sample["recording"]["sample_count"], 65)
        self.assertEqual(sample["recording"]["scale_event_count"], 130)
        self.assertEqual(sample["recording"]["diagnostics"]["sqlite_us"], 12345)
        self.assertEqual(sample["recording"]["format"], "objects")
        self.assertEqual(truncated["status"], "error")
        self.assertTrue(truncated["samples"][0]["body_truncated"])
        self.assertIn("profile=1", result["path"])
        self.assertNotIn("format=", result["path"])

    def test_columns_recording_profile_requests_format_and_accepts_identity(self):
        body = json.dumps({
            "format": "columns-v1", "shot": {"id": "shot-one"},
            "samples": {"columns": ["sample_index"],
                        "items": [[0], [1]], "eof": True},
            "scale_events": {"columns": {"sample": ["event_sequence"],
                                          "quality": ["reason"]},
                             "items": [["sample", 1], ["quality", "gap"]],
                             "eof": True}, "error": None,
        }, separators=(",", ":")).encode("utf-8")
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80", "token": "secret"})()
        client = type("Client", (), {
            "hello": {"runtime_id": RUNTIME}, "connection": connection})()
        created = []

        class IdentityColumnsResponse:
            status = 200

            def getheader(self, name):
                if name.lower() == "content-length":
                    return str(len(body))
                return None

            def read(self, limit):
                return body[:limit]

        class IdentityColumnsConnection(HttpProbeTests.Connection):
            def __init__(self, host, port, timeout):
                super().__init__(host, port, timeout)
                created.append(self)

            def getresponse(self):
                return IdentityColumnsResponse()

        with mock.patch.object(probe.http.client, "HTTPConnection",
                               IdentityColumnsConnection):
            result = probe.run_http(client, "recording", 1, 0, 15,
                shot_id="shot-one", accept_gzip=True,
                recording_format="columns")

        sample = result["samples"][0]
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["recording_format"], "columns")
        self.assertIn("format=columns", result["path"])
        self.assertEqual(created[0].headers["Accept-Encoding"], "gzip")
        self.assertEqual(sample["content_encoding"], "identity")
        self.assertEqual(sample["body_bytes"], len(body))
        self.assertEqual(sample["wire_body_bytes"], len(body))
        self.assertEqual(sample["recording"]["format"], "columns-v1")
        self.assertEqual(sample["recording"]["sample_count"], 2)
        self.assertEqual(sample["recording"]["scale_event_count"], 2)
        with self.assertRaises(probe.ProbeError):
            probe.run_http(client, "state", 1, 0, 15,
                           recording_format="columns")

    def test_recording_gzip_probe_decodes_json_and_reports_wire_bytes(self):
        body = json.dumps({
            "shot": {"id": "shot-one"},
            "samples": {"items": [{"sample_index": i} for i in range(111)],
                        "eof": True},
            "scale_events": {"items": [{"event_sequence": i}
                                         for i in range(535)], "eof": True},
            "error": None, "diagnostics": {"compression_ms": 3}},
            separators=(",", ":")).encode("utf-8")
        wire_body = gzip.compress(body)
        connection = type("Auth", (), {
            "base_url": "http://controller.test:80", "token": "secret"})()
        client = type("Client", (), {
            "hello": {"runtime_id": RUNTIME}, "connection": connection})()
        observed = {"connections": [], "read_limits": []}

        class GzipResponse:
            status = 200

            def getheader(self, name):
                return {"content-encoding": "gzip",
                        "content-length": str(len(wire_body))}.get(name.lower())

            def read(self, limit):
                observed["read_limits"].append(limit)
                return wire_body[:limit]

        class GzipConnection(HttpProbeTests.Connection):
            def __init__(self, host, port, timeout):
                super().__init__(host, port, timeout)
                observed["connections"].append(self)

            def getresponse(self):
                return GzipResponse()

        with mock.patch.object(probe.http.client, "HTTPConnection",
                               GzipConnection):
            result = probe.run_http(client, "recording", 1, 0, 15,
                shot_id="shot-one", accept_gzip=True)
            truncated = probe.run_http(client, "recording", 1, 0, 15,
                shot_id="shot-one", max_body_bytes=1024, accept_gzip=True)

        sample = result["samples"][0]
        self.assertEqual(result["status"], "ok")
        self.assertEqual(sample["content_encoding"], "gzip")
        self.assertEqual(sample["body_bytes"], len(body))
        self.assertEqual(sample["wire_body_bytes"], len(wire_body))
        self.assertLess(sample["wire_body_bytes"], sample["body_bytes"])
        self.assertEqual(sample["recording"]["sample_count"], 111)
        self.assertEqual(sample["recording"]["scale_event_count"], 535)
        self.assertEqual(observed["connections"][0].headers["Accept-Encoding"],
                         "gzip")
        self.assertEqual(truncated["status"], "error")
        self.assertTrue(truncated["samples"][0]["body_truncated"])
        self.assertEqual(observed["read_limits"], [1024 * 1024 + 1, 1025])


class FakeNative:
    def __init__(self):
        self.runtime_id = RUNTIME
        self.renders = 0
        self.wake_calls = []
        self.fail_data_status_once = False
        self.profiles = [profile_baseline(), profile_sample(sampled_at=5001000,
                                                            interval=5000000)]

    def display_ui_publish(self, _commands):
        self.renders += 1
        return True

    def display_ui_wake(self, runtime_id, seconds):
        self.wake_calls.append((runtime_id, seconds))
        return {"status": "ok", "runtime_id": runtime_id,
                "wake_requested": True, "seconds": seconds}

    def data_status(self):
        if self.fail_data_status_once:
            self.fail_data_status_once = False
            raise RuntimeError("injected measurement failure")
        status = {"display_awake": 1, "display_renders": self.renders,
                "display_skipped": 0, "display_stale_skipped": 0,
                "display_manual_wakes": 0, "display_sleep_transitions": 0,
                "display_wake_transitions": 0, "display_last_sleep_us": 0,
                "display_last_wake_us": 0, "display_power_reason": "uart_idle",
                "display_errors": 0, "display_ui_errors": 0,
                "display_ui_generation": 3, "display_ui_command_count": 20,
                "display_ui_last_publish_us": 100, "display_render_last_us": 90,
                "display_push_last_us": 20, "display_render_max_us": 140,
                "display_push_max_us": 30}
        if getattr(self, "wide_status", False):
            for key, value in tuple(status.items()):
                if type(value) is int:
                    status[key] = 1234567890 + (self.renders if key == "display_renders" else 0)
        return status

    def runtime_profile_snapshot(self):
        return self.profiles.pop(0)


class FakeDisplay:
    def __init__(self, native, fail_snapshot_set=False):
        self.native = native
        self.snapshot_provider = lambda: {"temperature_c": 93}
        self._original_snapshot = self.snapshot_provider
        self.fail_snapshot_set = fail_snapshot_set

    def status(self):
        return {"state": "ready"}

    def _compose_routed(self, _compose, snapshot, _now):
        return [snapshot]

    def _render_once(self):
        snapshot = self.snapshot_provider()
        commands = self._compose_routed(None, snapshot, 0)
        return self.native.display_ui_publish(commands)


class FakeDisplayArea:
    def __init__(self, display):
        self.native = display.native
        self._operations = {"ui_status": {
            "callable": lambda: {"state": "ready"}}}

    def ui_wake(self, runtime_id, seconds):
        return self.native.display_ui_wake(runtime_id, seconds)


class FakeWorkspace:
    def __init__(self, display):
        self.display = FakeDisplayArea(display)
        self.health = type("Health", (), {
            "runtime_profile": display.native.runtime_profile_snapshot})()

    def area(self, name):
        if name == "display":
            return self.display
        if name == "health":
            return self.health
        raise ValueError(name)


class FakeWorkspaceClient:
    def __init__(self, display, fail_finish=False, fail_chunk=False,
                 fail_cleanup=False, render_after_install=False,
                 interrupt_cleanup=False):
        self.hello = {"runtime_id": RUNTIME}
        self.execution_timeout = 1
        self.connection = SimpleNamespace(base_url="http://controller.test:80")
        self.display = display
        self.transport_class = type(display.native)
        self.fail_finish = fail_finish
        self.fail_chunk = fail_chunk
        self.fail_cleanup = fail_cleanup
        self.render_after_install = render_after_install
        self.interrupt_cleanup = interrupt_cleanup
        self.namespace = {"workspace": FakeWorkspace(display)}
        self.request_number = 0
        self.original_render = type(display)._render_once
        self.original_publish = type(display.native).display_ui_publish
        self.chunk_saw_restored = None
        self.chunk_restore_states = []

    def execute(self, code, on_request_id=None):
        self.request_number += 1
        if on_request_id:
            on_request_id("fake:%d" % self.request_number)
        if self.interrupt_cleanup and "_coffee_perf_restore_" in code:
            raise KeyboardInterrupt()
        if "_coffee_perf_render_chunk_" in code:
            self.chunk_restore_states.append(
                type(self.display)._render_once is self.original_render and
                type(self.display.native).display_ui_publish is self.original_publish)
        if self.fail_chunk and "_coffee_perf_render_chunk_" in code and \
                "profile_sample" in code:
            self.chunk_saw_restored = (
                type(self.display)._render_once is self.original_render and
                type(self.display.native).display_ui_publish is self.original_publish)
            return {"status": "ok", "output": "partial",
                    "output_truncated": True}
        if self.fail_cleanup and "_coffee_perf_restore_" in code:
            return {"status": "error",
                    "error": {"message": "injected cleanup failure"},
                    "output": "", "output_truncated": False}
        if self.fail_finish and "profile_sample" in code:
            for _ in range(3):
                self.display._render_once()
            self.display.native.fail_data_status_once = True
        output = []
        self.namespace["print"] = output.append
        ui_module = ModuleType("display_ui_runtime")
        ui_module._sleep_ms = lambda milliseconds: milliseconds
        ui_module.DisplayUIRuntime = type(self.display)
        transport_module = ModuleType("native_transport")
        transport_module.NativeTransport = self.transport_class
        uart_module = ModuleType("coffee_uart")
        uart_module.data_status = self.display.native.data_status
        time_module = ModuleType("time")
        time_module.ticks_us = getattr(probe.time, "ticks_us", lambda: 0)
        time_module.ticks_diff = getattr(
            probe.time, "ticks_diff", lambda later, earlier: later - earlier)
        try:
            with mock.patch.dict(sys.modules, {
                    "display_ui_runtime": ui_module,
                    "native_transport": transport_module,
                    "coffee_uart": uart_module,
                    "time": time_module}):
                exec(code, self.namespace, self.namespace)
            if self.render_after_install and "_coffee_perf_install_" in code:
                self.display._render_once()
        except BaseException as exc:
            return {"status": "error", "error": {"message": str(exc)},
                    "output": "\n".join(output), "output_truncated": False}
        finally:
            self.namespace.pop("print", None)
        output_text = "\n".join(output) + "\n"
        output_bytes = output_text.encode("utf-8")
        output_truncated = len(output_bytes) > 2048
        if output_truncated:
            output_text = output_bytes[:2048].decode("utf-8", "ignore")
        return {"status": "ok", "output": output_text,
                "output_truncated": output_truncated}


class RenderProbeLifecycleTests(unittest.TestCase):
    def setUp(self):
        self.native = FakeNative()
        self.display = FakeDisplay(self.native)
        self.original_render = FakeDisplay._render_once
        self.original_compose = FakeDisplay._compose_routed
        self.original_publish = FakeNative.display_ui_publish
        self.time_ticks = 0
        self._ticks_patch = mock.patch.object(
            probe.time, "ticks_us", self._next_tick, create=True)
        self._diff_patch = mock.patch.object(
            probe.time, "ticks_diff", lambda later, earlier: later - earlier,
            create=True)
        self._ticks_patch.start()
        self._diff_patch.start()

    def tearDown(self):
        self._ticks_patch.stop()
        self._diff_patch.stop()

    def _next_tick(self):
        self.time_ticks += 1000
        return self.time_ticks

    def _exec(self, client, code):
        result = probe.execute_code(client, code)
        return ast.literal_eval(result["output"].strip())

    def test_cpu_capture_chunks_raw_api_samples_then_cleans_private_global(self):
        client = FakeWorkspaceClient(self.display)
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_cpu(client, 1)
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["sample"]["sampled_at_us"], 5001000)
        self.assertEqual(result["tasks"][0]["two_core_share_percent"], 25.0)
        self.assertFalse(any(name.startswith("_coffee_perf_cpu_")
                             for name in client.namespace))
        self.assertFalse(any(name.startswith("_coffee_perf_capture_")
                             for name in client.namespace))

    def test_state_file_creation_does_not_replace_another_probe(self):
        path = Path(tempfile.mkdtemp()) / "render-state.json"
        existing = {"kind": "render", "owner": "existing", "runtime_id": RUNTIME}
        probe._create_render_state(path, existing)
        with self.assertRaises(probe.ProbeError):
            probe._create_render_state(path, {"kind": "render", "owner": "new",
                                               "runtime_id": RUNTIME})
        self.assertEqual(json.loads(path.read_text()), existing)

    def test_render_probe_measures_worker_sleep_and_restores_the_function(self):
        client = FakeWorkspaceClient(self.display)
        owner = "d" * 32
        self.assertEqual(self._exec(client, probe._render_install_code(
            owner, RUNTIME))["status"], "installed")
        state = client.namespace[probe.RENDER_STATE_GLOBAL]
        module, name, original, wrapped = next(
            patch for patch in state["patches"] if patch[1] == "_sleep_ms")
        self.assertEqual(module._sleep_ms(200), 200)
        self.assertEqual(state["metrics"]["sleep"][0], 1)
        self.assertGreater(state["metrics"]["sleep"][1], 0)
        self.assertEqual(self._exec(client, probe._render_cleanup_code(owner))
                         ["status"], "restored")
        self.assertIs(getattr(module, name), original)

    def test_interrupted_render_install_is_restored_by_explicit_cleanup(self):
        client = FakeWorkspaceClient(self.display)
        owner = "a" * 32
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        probe._create_render_state(state_path, {
            "kind": "render", "owner": owner, "runtime_id": RUNTIME,
            "endpoint": client.connection.base_url})
        area_callable = client.namespace["workspace"].area("display") \
            ._operations["ui_status"]["callable"]
        self.assertFalse(hasattr(area_callable, "__self__"))
        installed = self._exec(client, probe._render_install_code(owner, RUNTIME))
        self.assertEqual(installed["status"], "installed")
        self.assertIsNot(FakeDisplay._render_once, self.original_render)
        self.assertIsNot(FakeNative.display_ui_publish, self.original_publish)
        self.display._render_once()
        self.assertIs(client.namespace[probe.RENDER_STATE_GLOBAL]["display"],
                      self.display)
        self.assertIsNot(self.display.snapshot_provider,
                         self.display._original_snapshot)
        # Simulate the host exiting before its normal finally block.
        restored = probe.run_render_cleanup(client, state_path)
        self.assertEqual(restored["status"], "restored")
        self.assertFalse(state_path.exists())
        self.assertIs(FakeDisplay._render_once, self.original_render)
        self.assertIs(FakeDisplay._compose_routed, self.original_compose)
        self.assertIs(FakeNative.display_ui_publish, self.original_publish)
        self.assertIs(self.display.snapshot_provider,
                      self.display._original_snapshot)
        self.assertFalse(any(name.startswith("_coffee_perf_install_") or
                             name.startswith("_coffee_perf_restore_")
                             for name in client.namespace))
        self.assertEqual(probe.run_render_cleanup(client, state_path)["status"],
                         "already_clean")

    def test_native_counter_failure_is_reported_and_finally_restores_wrappers(self):
        client = FakeWorkspaceClient(self.display, fail_finish=True)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_render(client, 1, state_path=state_path)
        self.assertEqual(result["status"], "incomplete")
        self.assertEqual(result["native_status_error"], "RuntimeError")
        self.assertEqual(result["cleanup"]["status"], "restored")
        self.assertFalse(state_path.exists())
        self.assertIs(FakeDisplay._render_once, self.original_render)
        self.assertIs(FakeDisplay._compose_routed, self.original_compose)
        self.assertIs(FakeNative.display_ui_publish, self.original_publish)
        self.assertIs(self.display.snapshot_provider,
                      self.display._original_snapshot)
        self.assertEqual(self.native.wake_calls, [],
                         "the default render probe must not wake the panel")

    def test_truncated_render_sample_chunk_fails_and_finally_restores(self):
        client = FakeWorkspaceClient(self.display, fail_chunk=True)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_render(client, 1, state_path=state_path)
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["cleanup"]["status"], "restored")
        self.assertTrue(client.chunk_saw_restored,
                        "render wrappers are removed before evidence chunk transfer")
        self.assertTrue(client.chunk_restore_states)
        self.assertTrue(all(client.chunk_restore_states),
                        "every measurement/profile chunk follows wrapper restoration")
        self.assertFalse(state_path.exists())
        self.assertIs(FakeDisplay._render_once, self.original_render)
        self.assertIs(FakeDisplay._compose_routed, self.original_compose)
        self.assertIs(FakeNative.display_ui_publish, self.original_publish)
        self.assertIs(self.display.snapshot_provider,
                      self.display._original_snapshot)

    def test_explicit_wake_uses_current_runtime_and_bounded_seconds(self):
        client = FakeWorkspaceClient(self.display)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"

        def render_frames(_seconds):
            for _ in range(3):
                self.display._render_once()

        isolated_time = mock.Mock(wraps=probe.time)
        isolated_time.sleep = render_frames
        with mock.patch.object(probe, "time", isolated_time):
            result = probe.run_render(client, 2, wake=True, wake_seconds=3,
                                      state_path=state_path)
        self.assertEqual(self.native.wake_calls, [(RUNTIME, 3)])
        self.assertEqual(result["wake"]["runtime_id"], RUNTIME)
        self.assertEqual(result["frame_attempts"], 3)
        self.assertEqual(result["cleanup"]["status"], "restored")
        self.assertFalse(state_path.exists())

    def test_collision_does_not_replace_or_clean_another_probe(self):
        client = FakeWorkspaceClient(self.display)
        client.namespace[probe.RENDER_STATE_GLOBAL] = {"owner": "another"}
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_render(client, 1, state_path=state_path)
        self.assertEqual(result["cleanup"]["status"], "not_owner")
        self.assertFalse(state_path.exists())
        self.assertEqual(client.namespace[probe.RENDER_STATE_GLOBAL]["owner"],
                         "another")
        self.assertIs(FakeDisplay._render_once, self.original_render)

    def test_cleanup_without_matching_local_record_refuses_active_remote_state(self):
        client = FakeWorkspaceClient(self.display)
        remote_state = {"owner": "unowned", "runtime_id": RUNTIME}
        client.namespace[probe.RENDER_STATE_GLOBAL] = remote_state
        result = probe.run_render_cleanup(
            client, Path(tempfile.mkdtemp()) / "missing-state.json")
        self.assertEqual(result["status"], "error")
        self.assertIs(client.namespace[probe.RENDER_STATE_GLOBAL], remote_state)

    def test_cleanup_refuses_a_config_for_a_different_controller(self):
        client = FakeWorkspaceClient(self.display)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        probe._create_render_state(state_path, {
            "kind": "render", "owner": "owner", "runtime_id": RUNTIME,
            "endpoint": "http://other-controller.test:80"})
        with self.assertRaises(probe.ProbeError):
            probe.run_render_cleanup(client, state_path)
        self.assertTrue(state_path.exists())

    def test_cleanup_treats_changed_runtime_as_cleared_ram_state(self):
        client = FakeWorkspaceClient(self.display)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        probe._create_render_state(state_path, {
            "kind": "render", "owner": "a" * 32, "runtime_id": "old-runtime",
            "endpoint": client.connection.base_url})
        result = probe.run_render_cleanup(client, state_path)
        self.assertEqual(result["status"], "already_clean_after_boot_change")
        self.assertFalse(state_path.exists())
        self.assertEqual(client.request_number, 0)

    def test_unconfirmed_cleanup_keeps_state_and_prints_recovery_command(self):
        client = FakeWorkspaceClient(self.display, fail_cleanup=True)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        config_path = Path(tempfile.mkdtemp()) / "private workspace config.json"
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_render(client, 1, state_path=state_path,
                                     config_path=config_path)
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["cleanup"]["status"], "unconfirmed")
        self.assertTrue(state_path.exists())
        self.assertIn("--config", result["cleanup"]["command"])
        self.assertIn("--state", result["cleanup"]["command"])
        self.assertIn("private workspace config.json",
                      result["cleanup"]["command"])
        stderr = io.StringIO()
        with redirect_stderr(stderr):
            probe._write_and_report(
                SimpleNamespace(command="render", output=None), result)
        self.assertIn(result["cleanup"]["command"], stderr.getvalue())
        stderr = io.StringIO()
        with mock.patch.object(probe, "_write_json", side_effect=OSError("write failed")):
            with redirect_stderr(stderr), self.assertRaises(OSError):
                probe._write_and_report(SimpleNamespace(
                    command="render", output=Path("failed.json")), result)
        self.assertIn(result["cleanup"]["command"], stderr.getvalue())

        client.fail_cleanup = False
        self.assertEqual(probe.run_render_cleanup(client, state_path)["status"],
                         "restored")
        self.assertFalse(state_path.exists())

    def test_lazy_snapshot_binding_failure_is_reported_and_restored(self):
        class RejectingDisplay(FakeDisplay):
            def __setattr__(self, name, value):
                if name == "snapshot_provider" and callable(value) and \
                        hasattr(self, "_original_snapshot") and \
                        value is not self._original_snapshot:
                    raise RuntimeError("snapshot binding rejected")
                object.__setattr__(self, name, value)

        display = RejectingDisplay(FakeNative(), fail_snapshot_set=True)
        original_render = RejectingDisplay._render_once
        original_compose = RejectingDisplay._compose_routed
        original_publish = FakeNative.display_ui_publish
        client = FakeWorkspaceClient(display, render_after_install=True)
        state_path = Path(tempfile.mkdtemp()) / "render-state.json"
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_render(client, 1, state_path=state_path)
        self.assertEqual(result["status"], "incomplete")
        self.assertEqual(result["bind_error"], "RuntimeError")
        self.assertIn("snapshot instrumentation could not bind", result["error"])
        self.assertEqual(result["cleanup"]["status"], "restored")
        self.assertFalse(state_path.exists())
        self.assertNotIn(probe.RENDER_STATE_GLOBAL, client.namespace)
        self.assertIs(RejectingDisplay._render_once, original_render)
        self.assertIs(RejectingDisplay._compose_routed, original_compose)
        self.assertIs(FakeNative.display_ui_publish, original_publish)

    def test_partial_class_patch_failure_restores_earlier_patches(self):
        class RejectingMeta(type):
            def __setattr__(cls, name, value):
                if name == "display_ui_publish" and callable(value):
                    raise RuntimeError("native class patch rejected")
                super().__setattr__(name, value)

        class RejectingNative(metaclass=RejectingMeta):
            display_ui_publish = FakeNative.display_ui_publish

        client = FakeWorkspaceClient(self.display)
        client.transport_class = RejectingNative
        installed = self._exec(
            client, probe._render_install_code("c" * 32, RUNTIME))
        self.assertEqual(installed["status"], "install_failed")
        self.assertNotIn(probe.RENDER_STATE_GLOBAL, client.namespace)
        self.assertIs(FakeDisplay._render_once, self.original_render)
        self.assertIs(FakeDisplay._compose_routed, self.original_compose)

    def test_finish_summary_stays_under_workspace_cap_and_full_measurement_chunks(self):
        client = FakeWorkspaceClient(self.display)
        self.native.wide_status = True
        owner = "b" * 32
        installed = self._exec(client, probe._render_install_code(owner, RUNTIME))
        self.assertEqual(installed["status"], "installed")
        self._exec(client, probe._render_baseline_code(owner))
        for _ in range(8):
            self.display._render_once()
        response = client.execute(probe._render_finish_code(owner))
        self.assertEqual(response["status"], "ok")
        self.assertFalse(response["output_truncated"])
        self.assertLessEqual(len(response["output"].encode("utf-8")), 2048)
        summary = ast.literal_eval(response["output"].strip())
        self.assertEqual(summary["status"], "measured")
        self.assertGreater(summary["measurement_chars"], 0)
        measurement = probe._read_remote_repr(
            client, probe._render_chunk_code, owner, "measurement",
            summary["measurement_chars"])
        self.assertEqual(measurement["frame_attempts"], 8)
        self.assertIn("native_after", measurement)
        legacy_inline = dict(measurement)
        legacy_inline.pop("bind_error", None)
        legacy_inline["status"] = "measured"
        self.assertGreater(len(repr(legacy_inline).encode("utf-8")), 2048,
                           "the realistic inline result must reproduce the old truncation")
        self.assertEqual(self._exec(
            client, probe._render_cleanup_code(owner))["status"], "restored")

    def test_keyboard_interrupt_saves_report_and_prints_cleanup_command(self):
        client = FakeWorkspaceClient(self.display, fail_cleanup=True)
        folder = Path(tempfile.mkdtemp())
        state_path = folder / "render-state.json"
        output_path = folder / "partial-render.json"
        config_path = folder / "private config.json"
        with mock.patch.object(probe.time, "sleep", side_effect=KeyboardInterrupt):
            result = probe.run_render(client, 1, state_path=state_path,
                                      config_path=config_path)
        self.assertEqual(result["status"], "interrupted")
        self.assertEqual(result["cleanup"]["status"], "unconfirmed")
        self.assertTrue(state_path.exists())
        stderr = io.StringIO()
        with redirect_stderr(stderr):
            probe._write_and_report(SimpleNamespace(
                command="render", output=output_path), result)
        saved = json.loads(output_path.read_text(encoding="utf-8"))
        self.assertEqual(saved["status"], "interrupted")
        self.assertIn(result["cleanup"]["command"], stderr.getvalue())
        self.assertIn("render-cleanup", result["cleanup"]["command"])
        client.fail_cleanup = False
        self.assertEqual(probe.run_render_cleanup(client, state_path)["status"],
                         "restored")
        self.assertFalse(state_path.exists())

    def test_keyboard_interrupt_during_cleanup_keeps_recovery_record(self):
        client = FakeWorkspaceClient(self.display, interrupt_cleanup=True)
        folder = Path(tempfile.mkdtemp())
        state_path = folder / "render-state.json"
        with mock.patch.object(probe.time, "sleep", lambda _seconds: None):
            result = probe.run_render(client, 1, state_path=state_path)
        self.assertEqual(result["cleanup"]["status"], "unconfirmed")
        self.assertEqual(result["cleanup"]["error"],
                         "host interrupted before cleanup acknowledgement")
        self.assertTrue(state_path.exists())
        client.interrupt_cleanup = False
        self.assertEqual(probe.run_render_cleanup(client, state_path)["status"],
                         "restored")
        self.assertFalse(state_path.exists())
