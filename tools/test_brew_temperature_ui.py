import ast
import asyncio
import unittest
from pathlib import Path
from types import SimpleNamespace

from firmware import brew_temperature as brew, display_dimensions, display_ui
from firmware.brew_temperature_display import compose_settings
from firmware.brew_temperature_ui import (SETTING_PAGES, SETTING_STEPS,
    SETTING_PLUS_X, SETTING_ROW_BASELINE, SETTING_ROW_CENTER_OFFSET,
    SETTING_ROW_STEP)
from firmware.brew_temperature_ui import BrewTemperatureUI
from firmware.task_view import TaskView
from firmware.connection import _wait_config_job
from tools.test_brew_temperature import make_service


class Clock:
    def __init__(self):
        self.now = 1000

    def __call__(self):
        return self.now


class TouchTransport:
    def __init__(self):
        self.events = []
        self.newest = 0
        self.available = True
        self.data_status_calls = 0
        self.touch_events_calls = 0
        self.data_status_error = None
        self.touch_events_error = None
        self.geometry = {"display_rotation": 0, "display_width": 240,
                         "display_height": 320,
                         "display_geometry_generation": 1}

    def data_status(self):
        self.data_status_calls += 1
        if self.data_status_error is not None:
            error = self.data_status_error
            self.data_status_error = None
            raise error
        return {"touch_input_available": int(self.available)}

    def touch_events(self, after_sequence, limit):
        self.touch_events_calls += 1
        if self.touch_events_error is not None:
            error = self.touch_events_error
            self.touch_events_error = None
            raise error
        records = [event for event in self.events
                   if event["sequence"] > after_sequence][:limit]
        return {"newest_sequence": self.newest, "lost": 0,
                "records": records, **self.geometry}


class SettingsService:
    def __init__(self):
        self.settings = dict(brew.DEFAULT_SETTINGS)
        self.revision = 1
        self.enabled = False
        self.steam_enabled = False
        self.preheat_enabled = False
        self.calls = []
        self.jobs = {}
        self.sample_age_ms = 0

    def current(self):
        return {"settings": dict(self.settings), "revision": self.revision,
                "steam_enabled": self.steam_enabled,
                "preheat_enabled": self.preheat_enabled}

    def settings_snapshot(self):
        return {"settings": dict(self.settings), "revision": self.revision}

    def status(self):
        return {"settings": dict(self.settings), "revision": self.revision,
                "enabled": self.enabled, "phase": "armed" if self.enabled else "disabled",
                "steam_enabled": self.steam_enabled,
                "preheat_enabled": self.preheat_enabled,
                "preheat_override_active": self.preheat_enabled,
                "reason": "waiting_for_brew_start" if self.enabled else "disabled",
                "brew_reference_temperature_c": self.settings["target_temperature_c"],
                "boiler_target_temperature_c": brew.boiler_target_c(self.settings),
                "sensor_temperature_c": 100.0,
                "sample_age_ms": self.sample_age_ms,
                "estimated_flow_ml_s": 0.0}

    def set_enabled(self, enabled):
        self.enabled = enabled
        return self.status()

    def request_update(self, values, expected_revision, request_id, runtime_id=None,
                       enable_after=None, steam_enable_after=None,
                       preheat_enable_after=None):
        self.calls.append((dict(values), expected_revision, request_id, runtime_id,
                           enable_after, steam_enable_after,
                           preheat_enable_after))
        candidate = dict(self.settings)
        candidate.update(values)
        if candidate == self.settings:
            if enable_after is not None:
                self.enabled = enable_after
            if steam_enable_after is not None:
                self.steam_enabled = steam_enable_after
            if preheat_enable_after is not None:
                self.preheat_enabled = preheat_enable_after
            return {"state": "completed", "config_job_id": None,
                    "revision": self.revision, "request_id": request_id,
                    "enabled": self.enabled,
                    "steam_enabled": self.steam_enabled,
                    "preheat_enabled": self.preheat_enabled}
        job_id = "job-%d" % len(self.calls)
        self.jobs[job_id] = {"config_job_id": job_id, "state": "queued"}
        return {"state": "queued", "config_job_id": job_id,
                "revision": self.revision, "request_id": request_id}

    def job(self, job_id):
        return dict(self.jobs[job_id])


def touch(sequence, x, y, pressed, was_pressed=False, was_released=False):
    return {"sequence": sequence, "x": x, "y": y,
            "pressed": pressed, "was_pressed": was_pressed,
            "was_released": was_released, "was_clicked": was_released,
            "distance_x": 0, "distance_y": 0}


def load_main_snapshot_functions(namespace):
    namespace["_display_dimensions"] = display_dimensions
    main_path = Path(__file__).resolve().parents[1] / "firmware" / "main.py"
    tree = ast.parse(main_path.read_text(encoding="utf-8"))
    names = {"_display_geometry", "_display_snapshot", "_state_snapshot",
             "_pressure_status_snapshot", "_service_touch_ui",
             "_service_display_snapshot"}
    functions = [node for node in tree.body
                 if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and
                 node.name in names]
    exec(compile(ast.Module(body=functions, type_ignores=[]), str(main_path),
                 "exec"), namespace)


class BrewTemperatureUITests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.transport = TouchTransport()
        self.service = SettingsService()
        self.wakes = []
        self.ui = BrewTemperatureUI(self.service, self.transport, "runtime-a",
                                    self.clock, wake=lambda: self.wakes.append(1))
        self.ui.start()

    def deliver(self, *events, lost=0):
        self.transport.events.extend(events)
        if events:
            self.transport.newest = max(self.transport.newest,
                                        events[-1]["sequence"])
        self.transport.touch_events = lambda after, limit: {
            "newest_sequence": self.transport.newest,
            "lost": lost,
            "records": [event for event in self.transport.events
                        if event["sequence"] > after][:limit]}
        self.ui.step()
        self.transport.events = []
        self.transport.touch_events = TouchTransport.touch_events.__get__(
            self.transport, TouchTransport)

    def test_right_swipe_opens_settings_and_is_consumed(self):
        self.deliver(touch(1, 100, 285, True, was_pressed=True),
                     touch(2, 145, 285, True),
                     touch(3, 180, 285, False, was_released=True))
        self.assertEqual(self.ui.snapshot()["page"], "settings")
        self.assertEqual(self.ui.snapshot()["last_action"], "swipe_settings")
        self.assertEqual(self.service.calls, [])
        self.assertEqual(self.wakes, [1])

    def test_owner_step_can_skip_status_without_skipping_touch_work(self):
        status_calls = []
        service_status = self.service.status

        def counted_status():
            status_calls.append(True)
            return service_status()

        self.service.status = counted_status
        result = self.ui.step()
        self.assertEqual(result["page"], "monitor")
        self.assertEqual(status_calls, [True],
                         "the public default step still returns its status")

        status_calls[:] = []
        self.transport.events.extend([
            touch(1, 100, 285, True, was_pressed=True),
            touch(2, 145, 285, True),
            touch(3, 180, 285, False, was_released=True)])
        self.transport.newest = 3
        self.assertIsNone(self.ui.step(return_status=False))
        self.assertEqual(status_calls, [],
                         "owner-only no-result steps avoid Brew status snapshots")
        self.assertEqual(self.ui._page, "settings",
                         "the no-result path must still consume touch gestures")

    def test_available_touch_owner_step_skips_heavy_data_status(self):
        initial_status_calls = self.transport.data_status_calls
        initial_touch_calls = self.transport.touch_events_calls
        for _ in range(5):
            self.assertIsNone(self.ui.step(return_status=False))
        self.assertEqual(self.transport.data_status_calls, initial_status_calls,
                         "availability was already established by start")
        self.assertEqual(self.transport.touch_events_calls,
                         initial_touch_calls + 5,
                         "each event-driven owner step reads the ring once")

    def test_settings_refresh_uses_revision_snapshot_without_native_status(self):
        self.service.settings["kp"] = 0.31
        self.service.revision += 1

        def no_full_status():
            raise AssertionError("draft refresh must not read full brew status")

        self.service.current = no_full_status
        self.service.status = no_full_status
        self.ui._refresh_draft(force=True)
        self.assertEqual(self.ui._draft["kp"], 0.31)
        self.assertEqual(self.ui._draft_revision, self.service.revision)

    def test_http_config_waiters_share_job_completion_and_cleanup(self):
        service, _clock, _transport, _control = make_service()
        receipt = service.request_update(
            {"kp": 0.25}, service.settings_snapshot()["revision"],
            "http-wait", "runtime-a")
        duplicate = service.request_update(
            {"kp": 0.25}, service.settings_snapshot()["revision"],
            "http-wait", "runtime-a")
        job_id = receipt["config_job_id"]
        self.assertEqual(duplicate["config_job_id"], job_id)

        async def wait_for_success():
            first = asyncio.create_task(_wait_config_job(service, job_id, 1000))
            second = asyncio.create_task(_wait_config_job(service, job_id, 1000))
            await asyncio.sleep(0)
            self.assertEqual(len(service._job_waiters[job_id]), 2)
            service.process_pending()
            return await asyncio.gather(first, second)

        completed = asyncio.run(wait_for_success())
        self.assertEqual([item["state"] for item in completed],
                         ["completed", "completed"])
        self.assertNotIn(job_id, service._job_waiters)

        cancelled = service.request_update(
            {"ki": 0.08}, service.settings_snapshot()["revision"],
            "http-cancel", "runtime-a")
        cancelled_id = cancelled["config_job_id"]

        async def cancel_waiter():
            task = asyncio.create_task(_wait_config_job(
                service, cancelled_id, 1000))
            await asyncio.sleep(0)
            self.assertEqual(len(service._job_waiters[cancelled_id]), 1)
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task

        asyncio.run(cancel_waiter())
        self.assertNotIn(cancelled_id, service._job_waiters)
        service.process_pending()

        timed_out = service.request_update(
            {"kd": 0.01}, service.settings_snapshot()["revision"],
            "http-timeout", "runtime-a")
        timed_out_id = timed_out["config_job_id"]
        pending = asyncio.run(_wait_config_job(service, timed_out_id, 5))
        self.assertEqual(pending["state"], "pending")
        self.assertNotIn(timed_out_id, service._job_waiters)
        service.process_pending()

        failed_service, _clock, _transport, _control = make_service()
        failed_service.storage.fail = "known"
        failed = failed_service.request_update(
            {"kp": 0.25}, 1, "http-failure", "runtime-a")

        async def wait_for_failure():
            task = asyncio.create_task(_wait_config_job(
                failed_service, failed["config_job_id"], 1000))
            await asyncio.sleep(0)
            failed_service.process_pending()
            return await task

        failed_result = asyncio.run(wait_for_failure())
        self.assertEqual(failed_result["state"], "failed")

    def test_debounce_job_notification_completes_deferred_brew_and_steam(self):
        class WakeFlag:
            def __init__(self):
                self.set_count = 0

            def set(self):
                self.set_count += 1

        service, clock, _native, _control = make_service()
        touch_transport = TouchTransport()
        ui = BrewTemperatureUI(service, touch_transport, "runtime-a",
                               clock.now_ms)
        ui.start()
        wake_flag = WakeFlag()
        service.bind_ui_wakeup(wake_flag)

        ui._adjust("kp", 0.01)
        ui._toggle_enabled()
        ui._toggle_steam_enabled()
        self.assertEqual(ui.next_deadline_ms(), 300)
        clock.ms += 300
        ui.step(return_status=False)
        job_id = ui._config_job_id
        self.assertIsNotNone(job_id)
        service.process_pending()
        self.assertEqual(wake_flag.set_count, 1)
        ui.step(return_status=False)
        self.assertTrue(service.status()["enabled"])
        self.assertTrue(service.status()["steam_enabled"])
        self.assertEqual(ui._save_state, "saved")

        failed_service, failed_clock, _native, _control = make_service()
        failed_service.storage.fail = "known"
        failed_ui = BrewTemperatureUI(failed_service, TouchTransport(),
                                      "runtime-a", failed_clock.now_ms)
        failed_ui.start()
        failed_ui._adjust("kp", 0.01)
        failed_ui._toggle_enabled()
        failed_ui._toggle_steam_enabled()
        failed_clock.ms += 300
        failed_ui.step(return_status=False)
        failed_service.process_pending()
        failed_ui.step(return_status=False)
        self.assertFalse(failed_service.status()["enabled"])
        self.assertFalse(failed_service.status()["steam_enabled"])
        self.assertEqual(failed_ui._save_state, "failed")

    def test_permanent_save_rejection_has_no_retry_deadline_or_repeat(self):
        class RejectedSave(Exception):
            code = "stale_revision"

        calls = []

        def reject_save(*_args, **_kwargs):
            calls.append(True)
            raise RejectedSave()

        self.service.request_update = reject_save
        self.ui._open_settings()
        self.ui._adjust("kp", 0.01)
        self.clock.now += 300
        self.ui.step(return_status=False)
        self.assertEqual(calls, [True])
        self.assertEqual(self.ui._save_error, "stale_revision")
        self.assertTrue(self.ui._dirty)
        self.assertIsNone(self.ui._save_due_ms)
        self.assertIsNone(self.ui.next_deadline_ms())

        self.clock.now += 10000
        self.assertIsNone(self.ui.next_deadline_ms())
        self.ui.step(return_status=False)
        self.assertEqual(calls, [True],
                         "time and unrelated owner wakes do not retry a conflict")

    def test_settings_busy_save_retries_only_after_blocking_job_completion(self):
        service, clock, _transport, _control = make_service()
        touch_transport = TouchTransport()
        ui = BrewTemperatureUI(service, touch_transport, "runtime-a",
                               clock.now_ms)
        ui.start()
        blocker = service.request_update({"ki": 0.08}, 1,
            "blocking-job", "runtime-a")
        ui._adjust("kp", 0.01)
        clock.ms += 300
        ui.step(return_status=False)
        self.assertEqual(ui._save_error, "settings_busy")
        self.assertEqual(ui._save_retry_blocking_job_id,
                         blocker["config_job_id"])
        self.assertIsNone(ui.next_deadline_ms())
        next_request = ui._request_sequence

        clock.ms += 10000
        self.assertIsNone(ui.next_deadline_ms())
        ui.step(return_status=False)
        self.assertEqual(ui._request_sequence, next_request,
                         "the pending edit does not poll while its blocker runs")

        service.storage.fail = "known"
        service.process_pending()
        service.storage.fail = None
        self.assertEqual(service.job(blocker["config_job_id"])["state"],
                         "failed")
        ui.step(return_status=False)
        self.assertIsNotNone(ui._config_job_id,
                             "the job completion event resumes the pending save")
        self.assertIsNone(ui._save_retry_blocking_job_id)
        service.process_pending()
        ui.step(return_status=False)
        self.assertEqual(ui._save_state, "saved")

    def test_owner_step_reports_and_drains_retained_touch_backlog(self):
        seen = []
        self.ui._handle_touch = lambda event: seen.append(event["sequence"])
        self.transport.events.extend(
            touch(sequence, 100, 100, True)
            for sequence in range(1, 21))
        self.transport.newest = 20

        self.assertIsNone(self.ui.step(return_status=False))
        self.assertEqual(seen, list(range(1, 17)))
        self.assertTrue(self.ui.has_pending_touch_backlog())
        self.assertIsNone(self.ui.step(return_status=False))
        self.assertEqual(seen, list(range(1, 21)))
        self.assertFalse(self.ui.has_pending_touch_backlog())

    def test_touch_reader_error_reprobes_availability_and_recovers(self):
        initial_status_calls = self.transport.data_status_calls
        initial_touch_calls = self.transport.touch_events_calls
        self.transport.touch_events_error = RuntimeError("reader unavailable")

        self.assertIsNone(self.ui.step(return_status=False))
        self.assertFalse(self.ui._touch_available)
        self.assertEqual(self.ui._last_input_error, "RuntimeError")
        self.assertEqual(self.transport.data_status_calls, initial_status_calls,
                         "the failed event read itself marks capability stale")
        self.assertEqual(self.transport.touch_events_calls, initial_touch_calls + 1)

        self.transport.available = False
        self.assertIsNone(self.ui.step(return_status=False))
        self.assertFalse(self.ui._touch_available)
        self.assertEqual(self.transport.data_status_calls, initial_status_calls + 1)
        self.assertEqual(self.transport.touch_events_calls, initial_touch_calls + 1,
                         "an unavailable native reader must not be polled again")

        self.transport.available = True
        self.transport.events.extend([
            touch(1, 100, 285, True, was_pressed=True),
            touch(2, 145, 285, True),
            touch(3, 180, 285, False, was_released=True)])
        self.transport.newest = 3
        self.assertIsNone(self.ui.step(return_status=False))
        self.assertTrue(self.ui._touch_available)
        self.assertEqual(self.transport.data_status_calls, initial_status_calls + 2)
        self.assertEqual(self.transport.touch_events_calls, initial_touch_calls + 2)
        self.assertEqual(self.ui._page, "settings",
                         "the first recovered batch still reaches gesture handling")
        self.assertEqual(self.ui._last_input_error, "RuntimeError")

    def test_data_status_error_retries_on_the_next_owner_wake(self):
        self.ui._touch_available = False
        initial_status_calls = self.transport.data_status_calls
        initial_touch_calls = self.transport.touch_events_calls
        self.transport.data_status_error = RuntimeError("status unavailable")

        self.assertIsNone(self.ui.step(return_status=False))
        self.assertFalse(self.ui._touch_available)
        self.assertEqual(self.ui._last_input_error, "RuntimeError")
        self.assertEqual(self.transport.data_status_calls, initial_status_calls + 1)
        self.assertEqual(self.transport.touch_events_calls, initial_touch_calls)

        self.assertIsNone(self.ui.step(return_status=False))
        self.assertTrue(self.ui._touch_available)
        self.assertEqual(self.transport.data_status_calls, initial_status_calls + 2)
        self.assertEqual(self.transport.touch_events_calls, initial_touch_calls + 1)

    def test_ui_snapshot_reuses_prepared_brew_state_and_keeps_default(self):
        original_status = self.service.status
        calls = []

        def counted_status():
            calls.append(True)
            return original_status()

        self.service.status = counted_status
        self.ui.snapshot()
        self.assertEqual(calls, [True], "snapshot without input keeps its old behavior")

        prepared = {"enabled": True, "phase": "controlling",
                    "reason": "active", "brew_reference_temperature_c": 96.0,
                    "boiler_target_temperature_c": 110.0,
                    "sensor_temperature_c": 97.0, "sample_age_ms": 5,
                    "estimated_flow_ml_s": 2.0}
        calls[:] = []
        snapshot = self.ui.snapshot(prepared)
        self.assertEqual(calls, [], "prepared state avoids another service read")
        self.assertTrue(snapshot["enabled"])
        self.assertEqual(snapshot["control_phase"], "controlling")
        self.assertEqual(snapshot["sensor_temperature_c"], 97.0)
        self.assertEqual(self.ui.status(prepared)["control_reason"], "active")
        self.assertEqual(calls, [], "status forwards the prepared state")

    def test_main_touch_loop_uses_the_no_status_owner_step(self):
        class StopLoop(BaseException):
            pass

        wake_flag = asyncio.Event()
        initial_touch_calls = self.transport.touch_events_calls

        async def observe_wait():
            await asyncio.sleep(0)
            self.assertEqual(self.transport.touch_events_calls,
                             initial_touch_calls + 1)
            await asyncio.sleep(0)
            self.assertEqual(self.transport.touch_events_calls,
                             initial_touch_calls + 1,
                             "the owner stays asleep while the UI is idle")
            self.transport.events.extend([
                touch(1, 100, 285, True, was_pressed=True),
                touch(2, 180, 285, False, was_released=True)])
            self.transport.newest = 2
            wake_flag.set()

        namespace = {
            "asyncio": asyncio,
            "_BREW_TEMP_UI": self.ui,
            "_UI_WAKE_FLAG": wake_flag,
        }
        load_main_snapshot_functions(namespace)

        async def run_once_after_wake():
            original_step = self.ui.step
            steps = []

            def stop_on_second_step(return_status=True):
                result = original_step(return_status)
                steps.append(return_status)
                if len(steps) == 2:
                    raise StopLoop()
                return result

            self.ui.step = stop_on_second_step
            asyncio.create_task(observe_wait())
            await namespace["_service_touch_ui"]()

        with self.assertRaises(StopLoop):
            asyncio.run(run_once_after_wake())
        self.assertEqual(self.ui._page, "settings")
        self.assertEqual(self.transport.touch_events_calls,
                         initial_touch_calls + 2)

    def test_main_owner_drains_touch_backlog_before_waiting(self):
        class StopLoop(BaseException):
            pass

        class StopAfterWait:
            def __init__(self):
                self.wait_calls = 0

            async def wait(self):
                self.wait_calls += 1
                raise StopLoop()

        seen = []
        self.ui._handle_touch = lambda event: seen.append(event["sequence"])
        self.transport.events.extend(
            touch(sequence, 100, 100, True)
            for sequence in range(1, 21))
        self.transport.newest = 20
        initial_calls = self.transport.touch_events_calls
        wake_flag = StopAfterWait()
        namespace = {
            "asyncio": asyncio,
            "_BREW_TEMP_UI": self.ui,
            "_UI_WAKE_FLAG": wake_flag,
        }
        load_main_snapshot_functions(namespace)
        with self.assertRaises(StopLoop):
            asyncio.run(namespace["_service_touch_ui"]())
        self.assertEqual(seen, list(range(1, 21)))
        self.assertEqual(self.transport.touch_events_calls, initial_calls + 2)
        self.assertEqual(wake_flag.wait_calls, 1)

    def test_ui_owner_installs_layout_on_wake_then_waits(self):
        class StopLoop(BaseException):
            pass
        class Wake:
            async def wait(self):
                raise StopLoop()
        serviced = []
        namespace = {"asyncio": asyncio, "_BREW_TEMP_UI": self.ui,
            "_UI_WAKE_FLAG": Wake(), "_RESOURCE_HISTORY_SAMPLER": None,
            "_DISPLAY_UI": type("Layout", (), {"service": lambda self: serviced.append(True)})()}
        load_main_snapshot_functions(namespace)
        with self.assertRaises(StopLoop):
            asyncio.run(namespace["_service_touch_ui"]())
        self.assertEqual(serviced, [True])

    def test_main_display_and_http_snapshots_read_brew_state_once(self):
        class CountingService:
            def __init__(self):
                self.calls = 0
                self.state = {"enabled": True, "phase": "controlling"}

            def status(self):
                self.calls += 1
                return self.state

        class SnapshotUI:
            _page = "settings"
            def __init__(self, service):
                self.service = service
                self.received = []

            def snapshot(self, brew_state=None):
                if brew_state is None:
                    brew_state = self.service.status()
                self.received.append(brew_state)
                return {"enabled": brew_state.get("enabled")}

            def status(self, brew_state=None):
                return self.snapshot(brew_state)

        service = CountingService()
        ui = SnapshotUI(service)
        machine_data = type("MachineData", (), {
            "snapshot": lambda _self: {"machine": True}})()
        namespace = {"_MACHINE_DATA": machine_data, "_TRANSPORT": machine_data, "_BREW_TEMP": service,
                     "_BREW_TEMP_UI": ui}
        load_main_snapshot_functions(namespace)

        display = namespace["_display_snapshot"]()
        self.assertEqual(service.calls, 1)
        self.assertIs(ui.received[-1], display["brew_temperature"],
                      "display UI should receive the exact displayed service state")

        service.calls = 0
        ui.received[:] = []
        scale_status = {"state": "ready", "connected": True,
                        "sample_valid": True, "sample_fresh": True,
                        "weight_cg": -125}
        namespace.update({
            "_RUNTIME_ID": "runtime", "_PROFILE_REVISION": "profile",
            "_RELEASE_ID": "release", "_FIRMWARE_VERSION": "version",
            "_BREW_TEMP_ERROR": None, "_TRANSPORT": type("Transport", (), {
                "status": lambda _self: {}, "data_status": lambda _self: {}})(),
            "_CONTROL_ERROR": None, "_CONTROL": None,
            "_ASYNC_LOOP_LAG_LAST_MS": 0, "_ASYNC_LOOP_LAG_MAX_MS": 0,
            "_ASYNC_LOOP_LAG_OVERRUNS": 0, "_DISPLAY_UI": None,
            "_DISPLAY_UI_ERROR": None, "_network_state": lambda: {},
            "_SCALE": type("Scale", (), {"status": lambda _self: scale_status})(),
            "_LAST_ERROR": None, "_RELEASE_CACHE_STATUS": {}})
        state = namespace["_state_snapshot"]()
        self.assertEqual(service.calls, 1)
        self.assertEqual(state["scale"], scale_status,
                         "the public controller snapshot carries native scale status")
        self.assertIs(ui.received[-1], state["brew_temperature"],
                      "HTTP UI and service fields should share one state snapshot")

    def test_left_swipe_returns_to_monitor_without_triggering_setting_tap(self):
        self.ui._open_settings()
        self.deliver(touch(1, 220, 285, True, was_pressed=True),
                     touch(2, 180, 285, True),
                     touch(3, 150, 285, False, was_released=True))
        self.assertEqual(self.ui.snapshot()["page"], "monitor")
        self.assertEqual(self.ui.snapshot()["last_action"], "swipe_back")
        self.assertEqual(self.service.calls, [])

    def test_tap_adjustment_is_debounced_and_status_does_not_overwrite_draft(self):
        self.ui._open_settings()
        plus_y = SETTING_ROW_BASELINE + SETTING_ROW_CENTER_OFFSET
        self.deliver(touch(1, SETTING_PLUS_X, plus_y, True, was_pressed=True),
                     touch(2, SETTING_PLUS_X, plus_y, False, was_released=True))
        self.assertEqual(self.ui.snapshot()["settings"]["target_temperature_c"], 94.1)
        self.clock.now += 100
        self.service.settings["kp"] = 0.3
        self.ui.step()
        self.assertEqual(self.ui.snapshot()["settings"]["target_temperature_c"], 94.1)
        self.assertEqual(self.ui.snapshot()["settings"]["kp"], 0.2)
        self.clock.now += 250
        status = self.ui.step()
        self.assertEqual(len(self.service.calls), 1)
        self.assertEqual(self.service.calls[0][0], {"target_temperature_c": 94.1})
        self.assertEqual(status["save_state"], "saving")

    def test_touch_loss_discards_incomplete_gesture(self):
        self.deliver(touch(1, 100, 285, True, was_pressed=True), lost=2)
        self.assertEqual(self.ui.snapshot()["page"], "monitor")
        self.assertEqual(self.ui.snapshot()["last_input_error"], "touch_events_lost")

    def test_enable_toggle_is_runtime_only_and_paging_is_tappable(self):
        self.ui._open_settings()
        self.deliver(touch(1, 80, 44, True, was_pressed=True),
                     touch(2, 80, 44, False, was_released=True))
        self.assertTrue(self.service.enabled)
        self.assertEqual(len(self.service.calls), 1)
        self.assertEqual(self.service.calls[0][1:],
                         (1, self.service.calls[0][2], "runtime-a", True,
                          None, None))
        self.assertEqual(self.service.jobs, {},
                         "runtime enablement must not create a durable settings job")
        self.deliver(touch(3, 210, 276, True, was_pressed=True),
                     touch(4, 210, 276, False, was_released=True))
        self.assertEqual(self.ui.snapshot()["page_index"], 1)

    def test_steam_toggle_is_separate_and_settings_expose_raw_target(self):
        self.ui._open_settings()
        self.deliver(touch(1, 150, 44, True, was_pressed=True),
                     touch(2, 150, 44, False, was_released=True))
        self.assertTrue(self.service.status()["steam_enabled"])
        self.assertFalse(self.service.status()["enabled"])
        self.assertTrue(self.service.calls[-1][-2])
        self.ui._page_index = SETTING_PAGES.index(
            ("steam_target_c", "steam_kp", "steam_ki"))
        fields = self.ui.snapshot()["fields"]
        self.assertIn("steam_target_c", [field["name"] for field in fields])
        self.assertEqual(self.service.status()["settings"]["steam_target_c"],
                         140.0)

    def test_preheat_toggle_is_separate_and_settings_expose_pid_gains(self):
        self.ui._open_settings()
        self.deliver(touch(1, 200, 44, True, was_pressed=True),
                     touch(2, 200, 44, False, was_released=True))
        self.assertTrue(self.service.status()["preheat_enabled"])
        self.assertFalse(self.service.status()["enabled"])
        self.assertTrue(self.service.calls[-1][-1])
        ui_state = self.ui.snapshot()
        self.assertEqual(ui_state["control_phase"], "preheat")
        commands = compose_settings({"brew_temperature_ui": ui_state,
            "brew_temperature": self.service.status(), "sample_age_ms": 0})
        self.assertIn(["drawString", "PRE: ON", 164, 36], commands)
        self.assertIn(["drawRightString", "preheat",
                       display_dimensions.WIDTH - 8, 54], commands)
        self.ui._page_index = SETTING_PAGES.index(
            ("preheat_kp", "preheat_ki", "preheat_kd"))
        self.assertEqual([field["name"] for field in self.ui.snapshot()["fields"]],
                         ["preheat_kp", "preheat_ki", "preheat_kd"])

    def test_preheat_gain_precision_displays_and_saves_small_steps(self):
        self.service.settings["preheat_kp"] = 0.022
        self.service.settings["preheat_ki"] = 0.000075
        self.ui._open_settings()
        self.ui._page_index = SETTING_PAGES.index(
            ("preheat_kp", "preheat_ki", "preheat_kd"))
        fields = self.ui.snapshot()["fields"]
        self.assertEqual([field["value"] for field in fields[:2]],
                         [0.022, 0.000075])
        commands = compose_settings({"brew_temperature_ui": self.ui.snapshot(),
            "brew_temperature": self.service.status(), "sample_age_ms": 0})
        drawn = [command[1] for command in commands
                 if command[0] == "drawString"]
        self.assertIn("0.022", drawn)
        self.assertIn("0.000075", drawn,
                      "nonzero preheat Ki remains visible at CoreS3 precision")
        self.assertEqual(SETTING_STEPS["preheat_kp"], 0.001)
        self.assertEqual(SETTING_STEPS["preheat_ki"], 0.000005)

        self.ui._adjust("preheat_kp", SETTING_STEPS["preheat_kp"])
        self.ui._adjust("preheat_ki", SETTING_STEPS["preheat_ki"])
        self.assertAlmostEqual(self.ui.snapshot()["settings"]["preheat_kp"],
                               0.023)
        self.assertAlmostEqual(self.ui.snapshot()["settings"]["preheat_ki"],
                               0.00008)
        self.clock.now += 300
        self.ui.step(return_status=False)
        saved = self.service.calls[-1][0]
        self.assertAlmostEqual(saved["preheat_kp"], 0.023)
        self.assertAlmostEqual(saved["preheat_ki"], 0.00008)

    def test_rendered_setting_control_centers_hit_the_matching_field_on_every_page(self):
        self.ui._open_settings()
        for page_index, fields in enumerate(SETTING_PAGES):
            self.ui._page_index = page_index
            self.ui._dirty = {}
            snapshot = {"brew_temperature_ui": self.ui.snapshot(),
                        "brew_temperature": self.service.status(),
                        "sample_age_ms": 0}
            commands = compose_settings(snapshot)
            circles = [command for command in commands
                       if command[0] == "drawCircle"]
            self.assertEqual(len(circles), len(fields) * 2)
            for row, field in enumerate(fields):
                row_y = SETTING_ROW_BASELINE + row * SETTING_ROW_STEP
                field_spec = next(item for item in
                    snapshot["brew_temperature_ui"]["fields"]
                    if item["name"] == field)
                self.assertIn(["drawString", field_spec["label"], 8, row_y],
                              commands)
                self.assertTrue(any(command[0] == "drawString" and
                                    command[2:4] == [8, row_y + 14]
                                    for command in commands),
                                "field value occupies a separate line")
                self.assertEqual(circles[row * 2 + 1][1:3],
                    [SETTING_PLUS_X, row_y + SETTING_ROW_CENTER_OFFSET])
                before = self.ui.snapshot()["settings"][field]
                x, y = circles[row * 2 + 1][1:3]
                self.ui._handle_tap(x, y)
                after = self.ui.snapshot()["settings"][field]
                self.assertAlmostEqual(after - before,
                    SETTING_STEPS[field],
                    msg="rendered plus center must edit %s on page %d" %
                    (field, page_index))
                self.ui._dirty = {}

    def test_rotation_generation_drains_old_gesture_and_landscape_controls_match(self):
        from firmware import display_dimensions

        self.ui._open_settings()
        self.ui._gesture = {"x": 210, "y": 285, "moved": False}
        self.transport.geometry = {"display_rotation": 1,
            "display_width": 320, "display_height": 240,
            "display_geometry_generation": 2}
        self.ui.step()
        self.assertIsNone(self.ui._gesture,
            "a geometry generation change discards the in-progress old touch")
        self.assertEqual((display_dimensions.WIDTH, display_dimensions.HEIGHT),
                         (320, 240))
        self.assertEqual(self.ui._geometry_rotation, 1)
        before = self.ui.snapshot()["settings"]["target_temperature_c"]
        layout = display_dimensions.settings_layout()
        self.deliver(touch(1, layout["plus_x"],
                           layout["row_baseline"] + layout["row_center_offset"],
                           True, was_pressed=True),
                     touch(2, layout["plus_x"],
                           layout["row_baseline"] + layout["row_center_offset"],
                           False, was_released=True))
        self.assertEqual(self.ui.snapshot()["settings"]["target_temperature_c"],
                         before + SETTING_STEPS["target_temperature_c"])

    def test_landscape_task_hit_strip_stays_below_readings_and_metrics(self):
        from firmware import display_dimensions

        display_dimensions.configure(1, 320, 240, 2)
        view = TaskView.__new__(TaskView)
        actions = []
        view.action = lambda action: actions.append(action) or True
        view._view = "brew"
        self.assertTrue(view.handle_touch({"x": 20, "y": 194}))
        self.assertEqual(actions, [],
            "landscape metric taps must not trigger the bottom action strip")
        self.assertTrue(view.handle_touch({"x": 20, "y": 224}))
        self.assertEqual(actions, ["up"])
        view._view = "ready"
        self.assertTrue(view.handle_touch({"x": 160, "y": 194}))
        self.assertEqual(actions, ["up"])
        self.assertTrue(view.handle_touch({"x": 160, "y": 224}))
        self.assertEqual(actions, ["up", "override"])

    def test_first_settings_page_has_visible_back_action_and_later_pages_prev(self):
        self.ui._open_settings()
        commands = compose_settings({"brew_temperature_ui": self.ui.snapshot(),
            "brew_temperature": self.service.status(), "sample_age_ms": 0})
        labels = [command[1] for command in commands if command[0] == "drawString"]
        self.assertIn("< Back", labels)
        self.assertNotIn("< Prev", labels)
        self.ui._handle_tap(20, 276)
        self.assertEqual(self.ui.snapshot()["page"], "monitor")
        self.assertEqual(self.ui.snapshot()["last_action"], "settings_back")

        self.ui._open_settings()
        self.ui._page_index = 1
        commands = compose_settings({"brew_temperature_ui": self.ui.snapshot(),
            "brew_temperature": self.service.status(), "sample_age_ms": 0})
        labels = [command[1] for command in commands if command[0] == "drawString"]
        self.assertIn("< Prev", labels)
        self.ui._handle_tap(20, 276)
        self.assertEqual(self.ui.snapshot()["page_index"], 0)

    def test_runtime_off_is_immediate_while_preserving_numeric_draft(self):
        self.ui._open_settings()
        self.service.set_enabled(True)
        self.ui._adjust("kp", 0.01)
        self.ui._config_job_id = "pending-save"
        self.assertTrue(self.ui.snapshot()["dirty"])
        before_calls = len(self.service.calls)
        self.ui._toggle_enabled()
        self.assertFalse(self.service.enabled)
        self.assertEqual(len(self.service.calls), before_calls + 1)
        self.assertFalse(self.ui.snapshot()["settings"]["kp"] ==
                         self.service.settings["kp"])
        self.assertTrue(self.ui.snapshot()["dirty"])
        self.assertEqual(self.ui._config_job_id, "pending-save",
                         "OFF must not discard the pending numeric save receipt")
        self.assertIsNone(self.ui._toggle_after_save)
        self.assertEqual(len(self.wakes), 2,
                         "the immediate OFF result wakes the CoreS3 display")

    def test_activation_guard_error_is_rendered_on_the_settings_page(self):
        self.ui._open_settings()
        self.ui._save_error = "Target + E exceeds 150 C"
        commands = compose_settings({"brew_temperature_ui": self.ui.snapshot(),
            "brew_temperature": self.service.status(), "sample_age_ms": 0})
        self.assertIn(["drawString", "Target + E exceeds 150 C", 8, 241], commands)

    def test_settings_layout_binds_the_native_sensor_and_its_freshness(self):
        self.ui._open_settings()
        for age in (0, 501):
            self.service.sample_age_ms = age
            commands = compose_settings({"brew_temperature_ui": self.ui.snapshot(),
                "brew_temperature": self.service.status(), "sample_age_ms": 501 - age})
            self.assertIn(["drawValue", "sensor_temperature", "%.1f C", "STALE", 92, 54, False], commands)
            self.assertIn(["setTextColor", ["sensor_fresh", display_ui.ACCENT, display_ui.AMBER], display_ui.BACKGROUND], commands)



    def test_arm_after_editing_back_to_saved_values_runs_on_noop_save(self):
        self.ui._open_settings()
        self.ui._adjust("target_temperature_c", 0.1)
        self.ui._adjust("target_temperature_c", -0.1)
        self.assertEqual(self.ui.snapshot()["settings"]["target_temperature_c"], 94.0)
        self.ui._toggle_enabled()
        self.assertFalse(self.service.enabled)
        self.assertTrue(self.ui._toggle_after_save)
        self.clock.now += 300
        self.ui.step()
        self.assertTrue(self.service.enabled,
                        "a no-op settings save still applies the deferred arm action")
        self.assertEqual(len(self.service.calls), 2)


if __name__ == "__main__":
    unittest.main()
