"""Host witnesses for the boot control owner's single-start/fail-safe path."""

import ast
import asyncio
import time
import unittest
from pathlib import Path
from types import SimpleNamespace

from firmware import coffee_control
from firmware.native_transport import CONTROL_OWNER_WAKE_UI
from firmware.connection import _wait_control_owner_request
from tools.test_coffee_control import FakeTransport


ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "firmware/main.py"


def load_owner_functions(namespace):
    source = MAIN.read_text(encoding="utf-8")
    for node in ast.parse(source).body:
        if isinstance(node, ast.Assign) and any(
                isinstance(target, ast.Name) and
                target.id == "CONTROL_WORKER_STACK_BYTES" for target in node.targets):
            exec(compile(ast.Module(body=[node], type_ignores=[]), str(MAIN), "exec"), namespace)
    start = source.index("def _control_worker_main():")
    end = source.index("\nasync def _service_touch_ui():", start)
    exec(compile(source[start:end], str(MAIN), "exec"), namespace)


class FakeControl:
    def __init__(self):
        self.state = "stopped"
        self.failures = []

    def owner_status(self):
        return {"state": self.state}

    def owner_starting(self):
        if self.state != "stopped":
            return False
        self.state = "starting"
        return True

    def owner_started(self):
        self.state = "ready"

    def owner_failed(self, error):
        self.state = "failed"
        self.failures.append(type(error).__name__)

    def process_owner_release(self):
        raise RuntimeError("owner loop failed")


class FakeThread:
    def __init__(self, fail=False):
        self.fail = fail
        self.starts = 0
        self.default_stack_size = 0
        self.started_stack_sizes = []

    def stack_size(self, size):
        previous = self.default_stack_size
        self.default_stack_size = size
        return previous

    def start_new_thread(self, target, args):
        self.starts += 1
        self.started_stack_sizes.append(self.default_stack_size)
        if self.fail:
            raise RuntimeError("thread creation failed")
        return 7


class ControlOwnerBootTests(unittest.TestCase):
    def namespace(self, *, thread=None, control=None, brew=None):
        fake_time = SimpleNamespace(
            ticks_us=lambda: 1,
            ticks_ms=lambda: 1,
            monotonic_ns=lambda: 1000,
            sleep_ms=lambda _milliseconds: None)
        namespace = {
            "time": fake_time,
            "_ticks_diff": lambda later, earlier: later - earlier,
            "_monotonic_us": fake_time.ticks_us,
            "_thread": thread or FakeThread(),
            "_CONTROL": control or FakeControl(),
            "_TRANSPORT": SimpleNamespace(profile_role=lambda _role: True),
            "_CONTROL_ERROR": None,
            "_LAST_CONTROL_CYCLE_START_US": None,
            "CONTROL_OWNER_WAKE_UI": CONTROL_OWNER_WAKE_UI,
        }
        if brew is not None:
            namespace["_BREW_TEMP"] = brew
        load_owner_functions(namespace)
        return namespace

    def test_worker_start_is_idempotent_for_starting_and_ready_states(self):
        thread = FakeThread()
        control = FakeControl()
        namespace = self.namespace(thread=thread, control=control)

        self.assertTrue(namespace["_start_control_worker"]())
        self.assertEqual(control.state, "starting")
        self.assertTrue(namespace["_start_control_worker"]())
        self.assertEqual(thread.starts, 1)

        control.state = "ready"
        self.assertTrue(namespace["_start_control_worker"]())
        self.assertEqual(thread.starts, 1)

    def test_python_owner_failures_do_not_disable_native_brew_owner(self):
        thread = FakeThread(fail=True)
        control = FakeControl()
        reasons = []
        brew = SimpleNamespace(fail_safe=reasons.append)
        namespace = self.namespace(thread=thread, control=control, brew=brew)

        self.assertFalse(namespace["_start_control_worker"]())
        self.assertEqual(control.state, "failed")
        self.assertEqual(reasons, [])

        control = FakeControl()
        reasons = []
        brew = SimpleNamespace(fail_safe=reasons.append)
        namespace = self.namespace(control=control, brew=brew)
        namespace["_control_worker_main"]()
        self.assertEqual(control.state, "failed")
        self.assertEqual(control.failures, ["RuntimeError"])
        self.assertEqual(reasons, [])
        self.assertEqual(namespace["_CONTROL_ERROR"], "RuntimeError")

    def test_worker_stack_is_reserved_without_changing_later_threads(self):
        for fail in (False, True):
            with self.subTest(fail=fail):
                thread = FakeThread(fail=fail)
                thread.default_stack_size = 6144
                namespace = self.namespace(thread=thread)

                self.assertEqual(namespace["_start_control_worker"](), not fail)
                self.assertEqual(thread.started_stack_sizes, [10 * 1024])
                self.assertEqual(thread.default_stack_size, 6144)

    def test_http_request_waiters_wake_together_and_unregister_on_cancel(self):
        control = coffee_control.ControlService(FakeTransport())
        control.owner_starting()
        control.owner_started()
        control.manual_control._manual_snapshot_direct = \
            lambda: {"available": True}
        waiters_at_wake = [None]
        wake_calls = []
        control.bind_asyncio_wake_main_task(lambda: wake_calls.append(
            all(waiter.is_set() for waiter in waiters_at_wake[0])))
        request = control.submit_manual_snapshot()

        async def wait_twice():
            first = asyncio.create_task(_wait_control_owner_request(
                control, request, timeout_ms=1000))
            second = asyncio.create_task(_wait_control_owner_request(
                control, request, timeout_ms=1000))
            await asyncio.sleep(0)
            self.assertEqual(len(request["_waiters"]), 2)
            waiters_at_wake[0] = list(request["_waiters"])
            control.process_owner_request()
            return await asyncio.gather(first, second)

        self.assertEqual(asyncio.run(wait_twice()),
                         [{"available": True}, {"available": True}])
        self.assertEqual(wake_calls, [True],
                         "all request flags publish before one main-task wake")

        cancelled = control.submit_manual_snapshot()

        async def cancel_wait():
            task = asyncio.create_task(_wait_control_owner_request(
                control, cancelled, timeout_ms=1000))
            await asyncio.sleep(0)
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task

        asyncio.run(cancel_wait())
        self.assertEqual(cancelled["_waiters"], [])
        control.process_owner_request()

        timed_out = control.submit_manual_snapshot()
        with self.assertRaises(coffee_control.ControlError) as caught:
            asyncio.run(_wait_control_owner_request(
                control, timed_out, timeout_ms=5))
        self.assertEqual(caught.exception.code, "service_busy")
        self.assertEqual(timed_out["_waiters"], [])

    def test_native_ui_reason_publishes_flag_before_main_task_wake(self):
        transport = FakeTransport()
        transport._control_owner_wait = lambda _timeout: CONTROL_OWNER_WAKE_UI
        control = coffee_control.ControlService(transport)
        control.owner_starting()
        control.owner_started()
        order = []

        class UiFlag:
            def set(self):
                order.append("flag")

        control.bind_ui_wakeup(UiFlag())
        control.bind_asyncio_wake_main_task(lambda: order.append("wake"))
        self.assertTrue(control._wait_for_owner_work())
        self.assertEqual(order, ["flag", "wake"])
        self.assertEqual(control._owner_last_wake_reasons,
                         CONTROL_OWNER_WAKE_UI)

    def test_python_control_cycle_has_no_brew_algorithm_callback(self):
        source = MAIN.read_text(encoding="utf-8")
        start = source.index("def _control_worker_main():")
        end = source.index("\nasync def _service_touch_ui():", start)
        body = source[start:end]
        self.assertNotIn("_BREW_TEMP", body)
        self.assertNotIn("_BREW_TEMP.owner_step", body)

    def test_idle_wait_resets_cycle_gap_without_fixed_sleep(self):
        class StopWorker(Exception):
            pass

        class FakeTime:
            def __init__(self):
                self.now_us = 0
                self.sleeps = []

            def ticks_us(self):
                self.now_us += 100
                return self.now_us

            def ticks_ms(self):
                return self.now_us // 1000

            def monotonic_ns(self):
                return self.now_us * 1000

            def sleep_ms(self, milliseconds):
                self.sleeps.append(milliseconds)
                raise StopWorker()

        class LoopControl:
            def __init__(self):
                self.state = "stopped"
                self.wait_count = 0
                self._owner_last_wake_reasons = 0
                self.recorded_gaps = []
                self.overruns = []
                self.failures = []

            def owner_started(self):
                self.state = "ready"

            def process_owner_release(self):
                return False

            def process_owner_request(self):
                return False

            def step(self, _limit):
                return None

            def record_owner_step(self, _heartbeat, _duration, overrun,
                                  _subphases, cycle_gap):
                self.recorded_gaps.append(cycle_gap)
                self.overruns.append(overrun)

            def _wait_for_owner_work(self):
                self.wait_count += 1
                if self.wait_count == 1:
                    return True
                raise StopWorker()

            def owner_failed(self, error):
                self.state = "failed"
                self.failures.append(type(error).__name__)

        control = LoopControl()
        clock = FakeTime()
        namespace = self.namespace(control=control)
        namespace["time"] = clock
        namespace["_monotonic_us"] = clock.ticks_us
        namespace["_control_worker_main"]()

        self.assertEqual(clock.sleeps, [])
        self.assertEqual(control.wait_count, 2)
        self.assertEqual(control.recorded_gaps, [None, None])
        self.assertEqual(control.overruns, [False, False])
        self.assertEqual(control.failures, ["StopWorker"])

    def test_ui_only_native_wake_does_not_run_an_unrelated_control_step(self):
        class StopWorker(Exception):
            pass

        class UiWakeControl:
            def __init__(self):
                self.state = "stopped"
                self._owner_last_wake_reasons = 0
                self.wait_count = 0
                self.steps = 0
                self.failures = []

            def owner_started(self):
                self.state = "ready"

            def process_owner_release(self):
                return False

            def process_owner_request(self):
                return False

            def step(self, _limit):
                self.steps += 1

            def record_owner_step(self, *_args):
                return None

            def _wait_for_owner_work(self):
                self.wait_count += 1
                if self.wait_count == 1:
                    self._owner_last_wake_reasons = CONTROL_OWNER_WAKE_UI
                    return True
                raise StopWorker()

            def owner_failed(self, error):
                self.state = "failed"
                self.failures.append(type(error).__name__)

        control = UiWakeControl()
        namespace = self.namespace(control=control)
        namespace["CONTROL_OWNER_WAKE_UI"] = CONTROL_OWNER_WAKE_UI
        namespace["_control_worker_main"]()
        self.assertEqual(control.steps, 1)
        self.assertEqual(control.wait_count, 2)
        self.assertEqual(control.failures, ["StopWorker"])

if __name__ == "__main__":
    unittest.main()
