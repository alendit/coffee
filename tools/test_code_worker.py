"""Host witnesses for queued controller code mode and typed health isolation."""
import asyncio
import builtins
import json
from pathlib import Path
import threading
import time
import unittest
from types import SimpleNamespace
from unittest import mock

from firmware.connection import _application
from firmware import workspace as workspace_module
from firmware.workspace import LIMITS, Workspace, WorkspaceError


class NativeStub:
    def runtime_profile_snapshot(self):
        return {"ok": True, "baseline_only": True, "tasks": []}

    def snapshot(self):
        return {"target_temperature_c": 94.0}

    def status(self):
        return {"state": "running", "generated_command_available": True}

    def data_status(self):
        return {"storage_state": "ready", "storage_queue_depth": 0}

    def set_target(self, temperature):
        return {"job_id": 14, "state": "queued", "target_temperature_c": temperature}

    def log_files(self):
        return []

    def uart_capture_settings(self, enabled=None):
        return {"enabled": bool(enabled) if enabled is not None else False}

    def flow_debug_capture_settings(self, enabled=None):
        return {"enabled": bool(enabled) if enabled is not None else False}

    def request_log_range(self, filename, offset, length):
        return {"job_id": 15, "state": "queued"}

    def job(self, job_id):
        return {"job_id": job_id, "state": "completed"}

    def enqueue_command(self, direction, payload):
        return {"id": 16, "state": "queued", "direction": direction,
                "bytes_requested": len(payload)}

    def command_status(self, command_id):
        return {"id": command_id, "state": "completed"}

    def display_capture_request(self, capture_id, expected_runtime):
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "state": "pending"}

    def display_capture_status(self, capture_id, expected_runtime):
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "state": "pending"}

    def display_capture_read(self, capture_id, expected_runtime, offset, length):
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "offset": offset, "length": length, "bytes": b"x" * length}

    def display_capture_release(self, capture_id, expected_runtime):
        return {"capture_id": capture_id, "runtime_id": expected_runtime,
                "released": True}

    def display_ui_wake(self, expected_runtime, seconds=10):
        return {"status": "ok", "wake_requested": True,
                "runtime_id": expected_runtime, "seconds": seconds}

    def recipe_selected(self): return {}
    def recipe_page(self, *args): return {}
    def recipe_detail(self, *args): return {}
    def recipe_create(self, *args): return {}
    def recipe_revise(self, *args): return {}
    def recipe_archive(self, *args): return {}
    def recipe_select(self, *args): return {}
    def pump_strength_status(self):
        return {"idle_generation": 1, "desired_generation": 1,
                "worker_available": False,
                "shot_active": False, "selected_recipe_id": "unspecified",
                "selected_recipe_revision": 1, "selected_percent": 100,
                "override_pending": False, "override_active": False,
                "desired_percent": 100,
                "acknowledged_valid": True, "acknowledged_percent": 100,
                "set_ack_uncertain": False, "recovery_pending": False,
                "dimmer_level_valid": True, "dimmer_level_percent": 75,
                "readiness": "unavailable", "error": None}
    def pump_strength_override(self, *args): return True
    def pump_strength_reset(self, *args): return True
    def shot_job(self, *args): return {}
    def shot_page(self, *args): return {}
    def shot_detail(self, *args): return {}
    def shot_samples(self, *args): return {}
    def shot_scale_events(self, *args): return {}
    def shot_health(self, *args): return {}
    def shot_live_summary(self, *args): return {}


class DisplayUIStub:
    def status(self):
        return {"active_source": "baseline", "active_revision": "a" * 64,
                "baseline_revision": "b" * 64, "native_stale": False}

    def source(self, source, offset=0, limit=512):
        return {"source": source, "revision": "b" * 64, "offset": offset,
                "next_offset": offset + 12, "length": 12,
                "has_more": False, "text": "def compose()"}

    def replace_begin(self, *args):
        return {"state": "receiving", "transfer_id": args[0], "received_bytes": 0}

    def replace_write(self, *args):
        return {"state": "complete", "received_bytes": len(args[3])}

    def edit_status(self, *args):
        return {"state": "complete", "transfer_id": args[0]}

    def replace_preview(self, *args):
        return {"valid": True, "persisted": False, "activated": False}

    def replace_commit(self, *args):
        return {"committed": True, "persisted": True}

    def replace_abort(self, *args):
        return {"aborted": True}

    def reset(self, *args):
        return {"reset": True, "active_source": "baseline"}


class CaptureWriter:
    def __init__(self):
        self.data = bytearray()

    def write(self, value):
        self.data.extend(value)

    async def drain(self):
        return None

    def close(self):
        return None

    async def wait_closed(self):
        return None


class CaptureStream:
    def __init__(self, body=b""):
        self.body = body

    async def readexactly(self, count):
        if len(self.body) != count:
            raise ValueError("short body")
        return self.body


def response_from(writer):
    head, body = bytes(writer.data).split(b"\r\n\r\n", 1)
    status = int(head.split(b"\r\n", 1)[0].split()[1])
    return status, json.loads(body.decode("utf-8"))


def wait_for_job(workspace, job_id, timeout=2.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        receipt = workspace.job(job_id)
        if receipt["state"] == "completed":
            return receipt
        time.sleep(0.005)
    raise AssertionError("workspace job did not complete before test deadline")


class CodeWorkerTests(unittest.TestCase):
    def setUp(self):
        self.native = NativeStub()
        self.display_ui = DisplayUIStub()
        self.state = {"machine": {"temperature_c": 93.5},
                      "network": {"connected": True}}
        self.workspace = Workspace(
            "runtime-test", self.native, lambda: self.state,
            {"mode": "bench", "machine_io_enabled": True}, "a" * 64,
            display_ui=self.display_ui)
        cpython_stack_size = workspace_module._thread.stack_size

        def use_host_default_for_esp_stack_request(size):
            if size == 12 * 1024:
                return cpython_stack_size()
            return cpython_stack_size(size)

        with mock.patch.object(workspace_module._thread, "stack_size",
                               side_effect=use_host_default_for_esp_stack_request):
            self.workspace.start()

    def enqueue(self, request_id, code, context_id="default"):
        return self.workspace.submit(request_id, code, context_id,
                                     expected_runtime="runtime-test")

    def test_empty_worker_poll_skips_lock_and_enqueue_is_serviced_next_poll(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0
                self.releases = 0

            def acquire(self, *args):
                self.acquires += 1
                return self.lock.acquire(*args)

            def release(self):
                self.releases += 1
                self.lock.release()

        workspace = Workspace(
            "runtime-race", NativeStub(), lambda: {},
            {"mode": "bench", "machine_io_enabled": True}, "c" * 64,
            display_ui=DisplayUIStub())
        workspace._worker_started = True
        lock = CountedLock()
        workspace._lock = lock
        sleeps = [0]
        receipts = []

        def enqueue_after_empty_poll(milliseconds):
            self.assertEqual(milliseconds, 20)
            sleeps[0] += 1
            if sleeps[0] == 1:
                receipts.append(workspace.submit(
                    "empty-poll-race:1", "40 + 2",
                    expected_runtime="runtime-race"))
                lock.acquires = 0
                lock.releases = 0
                return
            raise StopIteration

        with mock.patch.object(workspace_module, "_sleep_ms",
                               side_effect=enqueue_after_empty_poll):
            with self.assertRaises(StopIteration):
                workspace._worker_main()

        self.assertEqual(receipts[0]["state"], "queued")
        self.assertEqual(workspace._jobs[0]["state"], "completed",
                         "an enqueue after the empty check is serviced next poll")
        self.assertEqual(workspace._jobs[0]["result"]["value"], "42")
        self.assertEqual((lock.acquires, lock.releases), (2, 2),
                         "the queued request takes dequeue and completion locks only")

    def test_idle_sleep_uses_module_time_binding_and_cpython_fallback(self):
        original_import = builtins.__import__
        time_imports = []

        def observe_import(name, *args, **kwargs):
            if name == "time":
                time_imports.append(name)
            return original_import(name, *args, **kwargs)

        with mock.patch("builtins.__import__", side_effect=observe_import):
            workspace_module._sleep_ms(0)
        self.assertEqual(time_imports, [],
                         "an idle poll must not import time again")

        if workspace_module._sleep_ms_impl is None:
            delays = []
            with mock.patch.object(workspace_module._sleep_time, "sleep",
                                   side_effect=delays.append):
                workspace_module._sleep_ms(25)
            self.assertEqual(delays, [0.025],
                             "CPython fallback converts milliseconds to seconds")

    def test_shared_namespace_bounded_results_and_published_typed_areas(self):
        root = self.workspace.framework.describe()
        self.assertEqual(root["root_binding"], "workspace")
        self.assertEqual(set(root["area_names"]),
                         {"machine", "configuration", "health", "logs", "commands",
                          "display", "recipes", "pump", "shots"})
        health = self.workspace.framework.area("health").describe()
        self.assertIn("snapshot", [item["name"] for item in health["operations"]])
        source = self.workspace.framework.source("workspace_framework.py", 0, 20)
        self.assertEqual(source["source_ref"], "workspace_framework.py")
        self.assertTrue(source["revision"])
        self.assertEqual(
            self.workspace.framework.area("machine").snapshot()["temperature_c"],
            93.5)
        self.assertEqual(
            self.workspace.framework.area("configuration").current()["target_temperature_c"],
            94.0)
        with self.assertRaises(WorkspaceError) as unavailable:
            self.workspace.framework.area("configuration").set_target(96.5)
        self.assertEqual(unavailable.exception.code, "configuration_unavailable")
        self.assertEqual(
            self.workspace.framework.area("logs").list_files(), [])
        self.assertEqual(
            self.workspace.framework.area("commands").enqueue(
                "lcc_to_gicar", b"\x81\x00")["id"], 16)
        pump_status = self.workspace.framework.area("pump").status()
        self.assertEqual(pump_status["desired_percent"], 100)
        self.assertEqual(pump_status["acknowledged_percent"], 100)
        self.assertEqual(pump_status["dimmer_level_percent"], 75)
        display = self.workspace.framework.area("display")
        operations = [item["name"] for item in display.describe()["operations"]]
        self.assertTrue({"ui_wake", "ui_status", "ui_source", "edit_begin", "edit_write",
                         "edit_status", "edit_preview", "edit_commit", "edit_abort",
                         "ui_reset"}.issubset(set(operations)))
        self.assertEqual(display.ui_wake("runtime-test", 4), {
            "status": "ok", "wake_requested": True,
            "runtime_id": "runtime-test", "seconds": 4})
        self.assertEqual(display.ui_status()["active_source"], "baseline")
        self.assertEqual(display.ui_source("active")["text"], "def compose()")
        self.assertTrue(self.workspace.framework.source("display_ui.py", 0, 12)["text"])

        first = self.enqueue("session-test:1", "counter = 40; print('ready')")
        completed = wait_for_job(self.workspace, first["job_id"])
        self.assertEqual(completed["result"]["status"], "ok")
        self.assertEqual(completed["result"]["output"], "ready\n")
        second = self.enqueue("session-test:2", "counter + 2")
        result = wait_for_job(self.workspace, second["job_id"])
        self.assertEqual(result["result"]["value"], "42")
        self.assertTrue(result["handle"])
        self.assertEqual(self.workspace.inspect(result["handle"])["value"], "42")

    def test_workspace_error_constructor_does_not_call_missing_exception_init(self):
        with mock.patch.dict(workspace_module.__dict__, {"Exception": None}):
            error = WorkspaceError("busy", "worker state is busy")
        self.assertEqual(error.code, "busy")
        self.assertEqual(error.message, "worker state is busy")
        self.assertEqual(str(error), "worker state is busy")

    def test_duplicate_request_is_not_reexecuted_and_reconcile_is_read_only(self):
        first = self.enqueue("session-test:3", "counter = 0")
        wait_for_job(self.workspace, first["job_id"])
        next_request = self.enqueue("session-test:4", "counter = counter + 1")
        wait_for_job(self.workspace, next_request["job_id"])
        repeated = self.enqueue("session-test:4", "counter = counter + 1")
        self.assertTrue(repeated["duplicate"])
        self.assertEqual(repeated["job_id"], next_request["job_id"])
        value = self.enqueue("session-test:5", "counter")
        result = wait_for_job(self.workspace, value["job_id"])
        self.assertEqual(result["result"]["value"], "1")
        receipt = self.workspace.reconcile("session-test:4", "runtime-test")
        self.assertEqual(receipt["status"], "recorded")
        self.assertEqual(receipt["job"]["job_id"], next_request["job_id"])

    def test_admission_is_bounded_and_reports_queue_saturation(self):
        first = self.enqueue("session-test:6", "import time; time.sleep(0.35); 1")
        deadline = time.monotonic() + 1
        while self.workspace.job(first["job_id"])["state"] != "running":
            if time.monotonic() > deadline:
                self.fail("long evaluation did not enter the dedicated worker")
            time.sleep(0.002)
        accepted = [self.enqueue("session-test:%d" % n, "%d + 1" % n)
                    for n in range(7, 7 + LIMITS["queue_depth"])]
        self.assertEqual(self.workspace.status()["queue_depth"], LIMITS["queue_depth"])
        with self.assertRaises(WorkspaceError) as caught:
            self.enqueue("session-test:99", "99")
        self.assertEqual(caught.exception.code, "queue_full")
        self.assertEqual(self.workspace.status()["requests_dropped"], 1)
        wait_for_job(self.workspace, first["job_id"])
        for receipt in accepted:
            wait_for_job(self.workspace, receipt["job_id"])

    def test_typed_health_route_stays_serviceable_during_long_evaluation(self):
        receipt = self.enqueue("session-test:100", "import time; time.sleep(0.5); 42")
        deadline = time.monotonic() + 1
        while self.workspace.job(receipt["job_id"])["state"] != "running":
            if time.monotonic() > deadline:
                self.fail("long evaluation did not enter the dedicated worker")
            time.sleep(0.002)

        request = SimpleNamespace(
            method="GET", path="/v1/health",
            headers={"authorization": "Bearer test-token"})
        writer = CaptureWriter()
        started = time.monotonic()
        asyncio.run(_application(
            request, None, writer, "test-token", self.native,
            lambda: self.state, self.workspace))
        elapsed = time.monotonic() - started
        response = bytes(writer.data).split(b"\r\n\r\n", 1)[1]
        health = json.loads(response.decode("utf-8"))
        self.assertLess(elapsed, 0.2)
        self.assertEqual(health["workspace"]["active_job_id"], receipt["job_id"])
        self.assertTrue(health["network"]["connected"])
        self.assertEqual(self.workspace.job(receipt["job_id"])["state"], "running")

    def test_http_code_submission_job_inspection_and_reconcile_routes(self):
        token = "test-token"
        discovery_writer = CaptureWriter()
        asyncio.run(_application(
            SimpleNamespace(method="GET", path="/v1/discovery",
                            headers={"authorization": "Bearer " + token}),
            None, discovery_writer, token, self.native, lambda: self.state,
            self.workspace))
        status, discovery = response_from(discovery_writer)
        self.assertEqual(status, 200)
        self.assertEqual(discovery["code_mode"]["protocol"],
                         "coffee-workspace-code-v1")
        self.assertEqual(discovery["framework"]["root_binding"], "workspace")
        self.assertIn("display", discovery["framework"]["area_names"])
        self.assertTrue(discovery["display_capture"]["authenticated"])
        self.assertEqual(discovery["display_capture"]["maximum_read_bytes"], 4096)

        body = json.dumps({"request_id": "http-test:1", "context_id": "default",
                           "expected_runtime": "runtime-test", "code": "6 * 7"})
        encoded = body.encode("utf-8")
        submit_writer = CaptureWriter()
        asyncio.run(_application(
            SimpleNamespace(method="POST", path="/v1/workspace/requests",
                            headers={"authorization": "Bearer " + token,
                                     "content-length": str(len(encoded))}),
            CaptureStream(encoded), submit_writer, token, self.native,
            lambda: self.state, self.workspace))
        status, receipt = response_from(submit_writer)
        self.assertEqual(status, 202)
        self.assertEqual(receipt["state"], "queued")

        job = wait_for_job(self.workspace, receipt["job_id"])
        self.assertEqual(job["result"]["value"], "42")
        job_writer = CaptureWriter()
        asyncio.run(_application(
            SimpleNamespace(method="GET", path="/v1/workspace/jobs/%d" % receipt["job_id"],
                            headers={"authorization": "Bearer " + token}),
            None, job_writer, token, self.native, lambda: self.state,
            self.workspace))
        status, value = response_from(job_writer)
        self.assertEqual(status, 200)
        self.assertEqual(value["result"]["value"], "42")

        reconcile_writer = CaptureWriter()
        asyncio.run(_application(
            SimpleNamespace(method="GET", path=("/v1/workspace/requests/http-test:1"
                                                  "?runtime_id=runtime-test"),
                            headers={"authorization": "Bearer " + token}),
            None, reconcile_writer, token, self.native, lambda: self.state,
            self.workspace))
        status, result = response_from(reconcile_writer)
        self.assertEqual(status, 200)
        self.assertEqual(result["status"], "recorded")
        self.assertEqual(result["job"]["job_id"], receipt["job_id"])


if __name__ == "__main__":
    unittest.main()
