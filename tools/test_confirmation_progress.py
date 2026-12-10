"""Behavioral witnesses for bounded OTA confirmation progress logging."""

import ast
import asyncio
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
TICK_MASK = (1 << 30) - 1


class FakeClock:
    def __init__(self):
        self.now_ms = 0

    def ticks_ms(self):
        return self.now_ms & TICK_MASK

    async def sleep_ms(self, milliseconds):
        self.now_ms += milliseconds
        await asyncio.sleep(0)


class ConfirmationTransport:
    def __init__(self, clock, completion_after_ms, fail_data_status=False):
        self.clock = clock
        self.completion_after_ms = completion_after_ms
        self.fail_data_status = fail_data_status
        self.confirmed_at = None
        self.status_samples = []
        self.data_samples = []
        self.confirm_calls = 0
        self.startup_confirmed_calls = 0

    def status(self):
        return {"state": "running"}

    def data_status(self):
        if self.fail_data_status and self.confirmed_at is not None:
            raise RuntimeError("diagnostic status unavailable")
        elapsed = (0 if self.confirmed_at is None else
                   self.clock.now_ms - self.confirmed_at)
        if self.confirmed_at is not None:
            self.data_samples.append(self.clock.ticks_ms())
        if elapsed < 2000:
            operation = "ota-confirm-running"
        else:
            operation = "ota-confirm-transaction"
        sample = len(self.data_samples)
        return {
            "storage_operation": operation,
            "storage_stack_min_free_bytes": 2400,
            "internal_heap_free_bytes": 13000 + sample,
            "internal_heap_largest_free_block": 9000 + sample,
        }

    def confirm_boot(self, release_id):
        self.confirm_calls += 1
        self.confirmed_at = self.clock.now_ms
        return {"job_id": 42, "state": "queued"}

    def boot_confirmation_status(self, job_id):
        self.status_samples.append(self.clock.ticks_ms())
        elapsed = self.clock.now_ms - self.confirmed_at
        state = ("completed" if elapsed >= self.completion_after_ms else "queued")
        return {"state": state}

    def startup_confirmed(self):
        self.startup_confirmed_calls += 1


class ConfirmationWorkspace:
    def status(self):
        return {"state": "running", "last_error": None}


def confirmation_runtime(completion_after_ms, fail_data_status=False):
    clock = FakeClock()
    transport = ConfirmationTransport(clock, completion_after_ms,
                                      fail_data_status=fail_data_status)
    events = []
    source = (ROOT / "firmware/main.py").read_text()
    module = ast.parse(source, filename="firmware/main.py")
    function = next(node for node in module.body
                    if isinstance(node, ast.AsyncFunctionDef) and
                    node.name == "_confirm_pending_image")
    isolated = ast.Module(body=[function], type_ignores=[])
    ast.fix_missing_locations(isolated)

    class FakeAsyncio:
        @staticmethod
        async def sleep_ms(milliseconds):
            await clock.sleep_ms(milliseconds)

    class FakeTime:
        @staticmethod
        def ticks_ms():
            return clock.ticks_ms()

    def ticks_diff(now, then):
        difference = (now - then) & TICK_MASK
        if difference >= (1 << 29):
            difference -= (1 << 30)
        return difference

    async def cleanup():
        events.append(("cache-cleanup", {
            "boot_confirmed": transport.startup_confirmed_calls,
            "job_complete": clock.now_ms - transport.confirmed_at >= completion_after_ms,
        }))

    namespace = {
        "asyncio": FakeAsyncio,
        "time": FakeTime,
        "_ticks_diff": ticks_diff,
        "_TRANSPORT": transport,
        "_WORKSPACE": ConfirmationWorkspace(),
        "_PROFILE": {"machine_io_enabled": False},
        "_RELEASE_ID": "release-under-test",
        "_LAST_ERROR": None,
        "_CONFIRMATION_STATUS_SAMPLE_MS": 1000,
        "_CONFIRMATION_STALL_LOG_MS": (30000, 120000),
        "_MAX_CONFIRMATION_PROGRESS_LOGS": 12,
        "server_ready": lambda: True,
        "healthy_for_confirmation": lambda *args: True,
        "boot_log": lambda stage, **fields: events.append((stage, fields)),
        "_cleanup_confirmed_release_cache": cleanup,
        "NativeTransportError": RuntimeError,
    }
    exec(compile(isolated, "firmware/main.py", "exec"), namespace)
    return clock, transport, events, namespace["_confirm_pending_image"]


class ConfirmationProgressTests(unittest.TestCase):
    def test_queue_poll_changes_and_long_stalls_are_bounded(self):
        clock, transport, events, confirm = confirmation_runtime(121000)

        asyncio.run(confirm())

        by_stage = {}
        for stage, fields in events:
            by_stage.setdefault(stage, []).append(fields)
        self.assertEqual(transport.confirm_calls, 1)
        self.assertEqual(transport.startup_confirmed_calls, 1)
        self.assertEqual(by_stage["cache-cleanup"], [
            {"boot_confirmed": 1, "job_complete": True}])
        self.assertEqual(by_stage["main:confirmation:queued"][0]["job_id"], 42)
        progress = by_stage["main:confirmation:progress"]
        self.assertEqual([item["operation"] for item in progress], [
            "ota-confirm-running", "ota-confirm-transaction",
            "ota-confirm-transaction"])
        self.assertEqual([item["job_state"] for item in progress], [
            "queued", "queued", "completed"])
        stalls = by_stage["main:confirmation:stall"]
        self.assertEqual([item["stall_after_ms"] for item in stalls],
                         [30000, 120000])
        self.assertTrue(all("internal_heap_free_bytes" in item and
                            "internal_heap_largest_free_block" in item and
                            "storage_stack_min_free_bytes" in item
                            for item in progress + stalls))
        self.assertLessEqual(len(progress), 12)
        self.assertLessEqual(len(events), 16)

        sample_ticks = transport.data_samples
        intervals = [((right - left) & TICK_MASK)
                     for left, right in zip(sample_ticks, sample_ticks[1:])]
        self.assertTrue(intervals)
        self.assertTrue(all(interval >= 1000 for interval in intervals))
        self.assertLessEqual(len(sample_ticks), clock.now_ms // 1000 + 2)

    def test_data_status_failure_does_not_change_confirmation_policy(self):
        _, transport, events, confirm = confirmation_runtime(
            1000, fail_data_status=True)

        asyncio.run(confirm())

        self.assertEqual(transport.startup_confirmed_calls, 1)
        self.assertTrue(any(stage == "main:confirmation:progress" and
                            fields["operation"] == "unavailable" and
                            fields["telemetry_error"] == "RuntimeError"
                            for stage, fields in events))
        self.assertFalse(any(stage == "main:confirmation:error"
                             for stage, _ in events))


if __name__ == "__main__":
    unittest.main()
