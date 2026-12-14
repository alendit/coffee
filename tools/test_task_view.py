import unittest
from unittest import mock

from firmware.brew_temperature_ui import BrewTemperatureUI
from firmware import brew_temperature
from firmware.task_view import (TaskView, TRACE_BINS, TRACE_MISSING,
    TRACE_PRESSURE_MISSING, TRACE_PRESSURE_UNOBSERVED,
    berlin_midnight_utc_us)
from tools.test_brew_temperature import make_service


class Clock:
    def __init__(self, value=1000):
        self.value = value

    def __call__(self):
        return self.value


class Service:
    def __init__(self):
        self.settings = dict(brew_temperature.DEFAULT_SETTINGS)
        self.revision = 1
        self.enabled = True
        self.updates = []
        self.graph_settings = {"mask": 0x1f, "revision": 0,
                               "state": "default", "error": None}

    def status(self):
        return {"settings": dict(self.settings), "revision": self.revision,
                "enabled": self.enabled,
                "graph_settings": dict(self.graph_settings)}

    def current(self):
        return self.status()

    def settings_snapshot(self):
        return {"settings": dict(self.settings), "revision": self.revision}

    def request_update(self, values, revision, request_id, runtime_id=None):
        self.updates.append((dict(values), revision, request_id, runtime_id))
        self.settings.update(values)
        self.revision += 1
        return {"state": "completed", "revision": self.revision}

    def set_enabled(self, enabled):
        self.enabled = enabled
        return self.status()


class Transport:
    def __init__(self):
        self.selected = {"id": "espresso", "revision": 1, "name": "Morning",
                         "coffee_weight_g": 18.0, "target_output_g": 36.0,
                         "target_time_s": 28.0, "target_temperature_c": 94.0}
        self.live_recipe = dict(self.selected)
        self.jobs = {}
        self.issued = []
        self.next_id = 1
        self.pump_state = {"idle_generation": 11,
            "desired_generation": 1,
            "worker_available": True, "shot_active": False,
            "shot_id": None, "desired_valid": True,
            "selected_recipe_id": "espresso", "selected_recipe_revision": 1,
            "selected_percent": 100, "override_pending": False,
            "override_active": False, "desired_percent": 100,
            "set_ack_uncertain": False, "recovery_pending": False,
            "readiness": "waiting",
            "dimmer_level_valid": True, "dimmer_level_percent": 0,
            "frequency_valid": False, "frequency_hz": None,
            "calibration_ready": False, "error": None}
        self.pump_calls = []
        self.touch_records = []
        self.touch_newest = 0
        self.catalog = {}
        self.machine_state = machine(1000000)
        self.model = {
            "view": "ready", "monotonic_us": 1000000, "on_since_us": 1,
            "start_us": None, "normal_brew_start_us": None,
            "recipe": dict(self.selected), "recipe_name": self.selected["name"],
            "timestamp": "—", "values": {
                "machine_on": 1, "ready": 1, "cold": 0,
                "temperature": 94.0, "target": 94.0, "override": 1,
                "dose": 18.0, "output": 36.0, "duration": 28.0,
                "recipe_temperature": 94.0, "heater": 30.0, "flow": 0.4,
                "pressure": 8.0, "pump": 100.0, "total_time": 0.0,
                "coffee_time": None, "average_flow": None,
                "shot_loading": 0, "preinfusion": 0,
                "preinfusion_fault": 0, "steam_override": 0,
                "steam_active": 0, "steam_target": None,
                "bluetooth": 0, "bluetooth_enabled": 1,
            },
            "trace": bytes(TRACE_BINS * 4),
            "pump_trace": bytes(TRACE_BINS),
            "pressure_trace": bytes(TRACE_BINS),
            "trace_revision": 1, "trace_target_s": 40.0,
            "trace_observed_span_s": 0.0,
            "bloom_start_s": None, "bloom_end_s": None,
            "pump_start_s": None,
        }
        self.contexts = []

    def data_status(self):
        return {"touch_input_available": 1, "shot_store_state": "ready"}

    def display_model(self):
        result = dict(self.model)
        result["values"] = dict(self.model["values"])
        recipe = self.model.get("recipe") or self.selected
        if result.get("view") not in ("brew", "result"):
            recipe = self.selected
        result["recipe"] = dict(recipe)
        result["recipe_name"] = recipe.get("name", "—")
        if result.get("view") not in ("brew", "result"):
            result["values"].update({
                "dose": recipe.get("coffee_weight_g"),
                "output": recipe.get("target_output_g"),
                "duration": recipe.get("target_time_s"),
                "recipe_temperature": recipe.get("target_temperature_c"),
            })
        return result

    def display_context(self, context):
        self.contexts.append(dict(context))
        return True

    def snapshot(self):
        return dict(self.machine_state)

    def touch_events(self, after, limit):
        return {"newest_sequence": self.touch_newest, "lost": 0,
                "records": [event for event in self.touch_records
                            if event["sequence"] > after][:limit]}

    def recipe_selected(self):
        return dict(self.selected)

    def shot_live_recipe(self):
        return dict(self.live_recipe)

    def pump_strength_status(self):
        return dict(self.pump_state)

    def pump_strength_override(self, percent, expected_shot_id=None,
                               expected_idle_generation=None):
        self.pump_calls.append(("override", percent, expected_shot_id,
                                expected_idle_generation))
        return True

    def pump_strength_reset(self, expected_shot_id=None,
                            expected_idle_generation=None):
        self.pump_calls.append(("reset", expected_shot_id,
                                expected_idle_generation))
        return True

    def _issue(self, operation, args):
        job_id = self.next_id
        self.next_id += 1
        self.issued.append((operation, args, job_id))
        self.jobs[job_id] = {"state": "queued"}
        return {"job_id": job_id, "state": "queued"}

    def recipe_page(self, offset=0, limit=8, include_archived=False):
        return self._issue("recipe_page", (offset, limit, include_archived))

    def recipe_detail(self, recipe_id, revision):
        return self._issue("recipe_detail", (recipe_id, revision))

    def recipe_select(self, recipe_id, revision):
        self._pending_selection = (recipe_id, revision)
        return self._issue("recipe_select", (recipe_id, revision))

    def shot_page(self, offset=0, limit=8):
        return self._issue("shot_page", (offset, limit))

    def shot_detail(self, shot_id):
        return self._issue("shot_detail", (shot_id,))

    def shot_samples(self, shot_id, offset=0, limit=16):
        return self._issue("shot_samples", (shot_id, offset, limit))

    def shot_recording_samples(self, shot_id, offset=0, limit=80,
                               columns=False, thermal=False, history=False):
        return self._issue("shot_recording_samples",
                           (shot_id, offset, limit, columns, thermal, history))

    def shot_scale_events(self, shot_id, offset=0, limit=16):
        return self._issue("shot_scale_events", (shot_id, offset, limit))

    def shot_pressure_events(self, shot_id, offset=0, limit=16):
        return self._issue("shot_pressure_events", (shot_id, offset, limit))

    def shot_job(self, job_id):
        return dict(self.jobs[job_id])

    def finish(self, job_id, value):
        self.jobs[job_id] = {"state": "completed", "value": value}
        operation = next(item[0] for item in self.issued if item[2] == job_id)
        if operation == "recipe_select":
            recipe_id, revision = self._pending_selection
            self.selected = dict(self.catalog.get((recipe_id, revision), {
                "id": recipe_id, "revision": revision, "name": "Light",
                "coffee_weight_g": 17.0, "target_output_g": 34.0,
                "target_time_s": 25.0, "target_temperature_c": 93.0}))
            self.model["recipe"] = dict(self.selected)
            self.model["recipe_name"] = self.selected.get("name", "—")


class StatisticsTransport(Transport):
    def __init__(self):
        super().__init__()
        self.machine_state["shot_history_revision"] = 1

    def shot_statistics_page(self, from_utc_us, to_utc_us,
                             snapshot_rowid=None, before_start_utc_us=None,
                             before_id=None, limit=8):
        return self._issue("shot_statistics_page", (from_utc_us, to_utc_us,
            snapshot_rowid, before_start_utc_us, before_id, limit))

    def stop_input_snapshot(self):
        raise AssertionError("statistics must consume the existing machine snapshot")


def machine(now_us, timer="ready", temperature=94.0, timer_text="READY"):
    return {"monotonic_us": now_us, "sample_age_ms": 0,
            "timer_state": timer, "timer_text": timer_text,
            "temperature_c": temperature, "heater_percent": 30,
            "temperature_graph_60s": [], "heater_graph_60s": [],
            "temperature_graph_times_us": [], "scale_flow_history_60s": [],
            "steam_mode_known": True, "steam_mode": False}


class TaskViewTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.service = Service()
        self.transport = Transport()
        self.view = TaskView(self.service, self.transport, "runtime-a")

    def test_explicit_task_view_actions_report_activity(self):
        events = []
        view = TaskView(self.service, self.transport, "runtime-a",
                        activity=lambda: events.append("interaction"))
        view._machine_on = True
        self.assertTrue(view.action("right"))
        self.assertEqual(events, ["interaction"])
        self.assertFalse(view.action("unsupported"))
        self.assertEqual(events, ["interaction"])

    def test_active_stage_units_distinguish_cup_time_and_estimated_inlet_flow(self):
        self.view._view = "brew"
        self.view._machine = {}
        self.view._scale = {"connected": True, "state": "connected"}
        model = {"recipe_name": "Time shot", "recipe": {"stage_count": 1},
            "values": {"profile_stage": 0, "profile_target": 2.5,
                "profile_water": 4.0}}
        for pump, unit in ((2, "estimated_inlet_mL/s"), (4, "cup_g/s")):
            model["values"]["profile_pump"] = pump
            stage = self.view._native_task_snapshot(model, {})["active_stage"]
            self.assertEqual(stage["pump"], "water_flow" if pump == 2 else "time")
            self.assertEqual(stage["target_unit"], unit)
            self.assertEqual(stage["target"], 2.5)

    def test_monthly_statistics_pages_gesture_completion_and_rollover(self):
        transport = StatisticsTransport()
        today_start = berlin_midnight_utc_us(2026, 11, 21)
        now = [today_start + 12 * 60 * 60 * 1000000]
        view = TaskView(self.service, transport, "runtime-stats",
                        clock_us=lambda: now[0])

        view.step()
        first_query = transport.issued[-1]
        self.assertEqual(first_query[0], "shot_statistics_page")
        self.assertEqual(first_query[1], (
            berlin_midnight_utc_us(2026, 11, 1),
            now[0] + 1, None, None, None, 8))
        first_id = first_query[2]
        start_a = today_start + 9 * 60 * 60 * 1000000
        start_b = today_start + 12 * 60 * 60 * 1000000
        transport.finish(first_id, {"snapshot_rowid": 41, "items": [
            {"id": "today-a", "start_utc_us": start_a, "dry_dose_g": 17.5},
            {"id": "today-b", "start_utc_us": start_b, "dry_dose_g": None}],
            "next_cursor": {"start_utc_us": start_b, "id": "today-b"}})
        view.step()
        second_query = transport.issued[-1]
        self.assertFalse(view.snapshot()["statistics"]["loaded"])
        self.assertEqual(second_query[1], (
            berlin_midnight_utc_us(2026, 11, 1),
            now[0] + 1, 41, start_b, "today-b", 8))
        older_start = berlin_midnight_utc_us(2026, 11, 18) + \
            11 * 60 * 60 * 1000000
        transport.finish(second_query[2], {"snapshot_rowid": 41, "items": [
            {"id": "older", "start_utc_us": older_start, "dry_dose_g": 17.0}],
            "next_cursor": None})
        view.step()
        totals = view.snapshot()["statistics"]
        self.assertEqual(totals["today_count"], "2")
        self.assertEqual(totals["today_dose"], "~17.5 g*")
        self.assertEqual(totals["month_count"], "3")
        self.assertEqual(totals["month_dose"], "~34.5 g*")
        self.assertEqual(totals["date_label"], "21 NOV")
        self.assertEqual(totals["month_label"], "NOV 2026")
        self.assertEqual(totals["month_name"], "November")
        self.assertEqual(totals["day_counts"], (0,) * 17 + (1, 0, 0, 2))
        self.assertEqual(transport.contexts[-1]["statistics"]["day_counts"],
                         totals["day_counts"])
        self.assertEqual(totals["weeks"], [
            ("1", 0), ("2-8", 0), ("9-15", 0), ("16-21", 3)])
        ui = BrewTemperatureUI(self.service, transport, "runtime-stats",
                              self.clock, task_view=view)
        self.assertEqual(ui.next_deadline_ms(), 12 * 60 * 60 * 1000)

        self.assertTrue(view.handle_touch({"gesture": "up"}))
        self.assertEqual(view.snapshot()["view"], "statistics")
        self.assertEqual(transport.contexts[-1]["view"], "statistics")
        self.assertTrue(view.handle_touch({"gesture": "down"}))
        self.assertEqual(view.snapshot()["view"], "ready")

        view.action("up")
        transport.model["view"] = "brew"
        transport.machine_state["timer_state"] = "shot"
        view.step()
        self.assertEqual(view.snapshot()["view"], "brew")
        self.assertEqual(transport.contexts[-1]["view"], "brew")

        transport.model["view"] = "result"
        transport.machine_state["timer_state"] = "last-shot"
        transport.machine_state["shot_history_revision"] = 2
        view.step()
        self.assertEqual(view.snapshot()["view"], "result")
        self.assertEqual(transport.issued[-1][0], "shot_statistics_page")
        self.assertEqual(transport.contexts[-1]["view"], "result")
        completion_query = transport.issued[-1]
        transport.finish(completion_query[2], {"snapshot_rowid": 42,
            "items": [], "next_cursor": None})
        view.step()
        transport.model["view"] = "ready"
        transport.machine_state["timer_state"] = "ready"
        view.step()

        now[0] = berlin_midnight_utc_us(2026, 11, 22) + 1000000
        view.step()
        rollover_query = transport.issued[-1]
        self.assertEqual(rollover_query[0], "shot_statistics_page")
        self.assertEqual(rollover_query[1][:2], (
            berlin_midnight_utc_us(2026, 11, 1), now[0] + 1))

    def test_standby_days_cross_berlin_summer_time_and_month_end(self):
        transport = StatisticsTransport()
        april = berlin_midnight_utc_us(2026, 4, 1)
        now = [april - 1]
        view = TaskView(self.service, transport, "runtime-stats-calendar",
                        clock_us=lambda: now[0])
        view.step()
        # March 29 is a 23-hour Sunday. Midnight starts the sixth visible week.
        monday = berlin_midnight_utc_us(2026, 3, 30)
        transport.finish(transport.issued[-1][2], {"snapshot_rowid": 3, "items": [
            {"id": "sunday", "start_utc_us": monday - 1},
            {"id": "monday", "start_utc_us": monday},
            {"id": "late", "start_utc_us": april - 1}], "next_cursor": None})
        view.step()
        march = view.snapshot()["statistics"]
        self.assertEqual(march["day_counts"], (0,) * 28 + (1, 1, 1))
        self.assertEqual(march["weeks"], [
            ("1", 0), ("2-8", 0), ("9-15", 0), ("16-22", 0),
            ("23-29", 1), ("30-31", 2)])
        self.assertEqual(march["month_dose"], "--")

        now[0] = april
        view.step()
        self.assertEqual(transport.issued[-1][1][:2], (april, april + 1))
        transport.finish(transport.issued[-1][2], {"snapshot_rowid": 3,
            "items": [], "next_cursor": None})
        view.step()
        empty = view.snapshot()["statistics"]
        self.assertEqual(empty["month_name"], "April")
        self.assertEqual(empty["day_counts"], (0,))
        self.assertEqual(empty["month_count"], "0")
        self.assertEqual(empty["weeks"], [("1", 0)])

    def test_statistics_error_retries_on_statistics_wake(self):
        transport = StatisticsTransport()
        now = berlin_midnight_utc_us(2026, 11, 21) + 10 * 60 * 60 * 1000000
        view = TaskView(self.service, transport, "runtime-stats-retry",
                        clock_us=lambda: now)
        view.step()
        query_id = transport.issued[-1][2]
        transport.jobs[query_id] = {"state": "failed", "error": "storage unavailable"}
        view.step()
        self.assertEqual(view.snapshot()["statistics_error"], "storage unavailable")
        self.assertTrue(view.handle_touch({"gesture": "up"}))
        self.assertEqual(view.snapshot()["view"], "statistics")
        self.assertTrue(view.handle_touch({"gesture": "up"}))
        view.step()
        self.assertEqual(transport.issued[-1][0], "shot_statistics_page")
        self.assertNotEqual(transport.issued[-1][2], query_id)

    def test_statistics_swipes_use_the_existing_touch_event_owner(self):
        transport = StatisticsTransport()
        view = TaskView(self.service, transport, "runtime-stats-touch",
                        clock_us=lambda: berlin_midnight_utc_us(2026, 11, 21) +
                            12 * 60 * 60 * 1000000)
        ui = BrewTemperatureUI(self.service, transport, "runtime-stats-touch",
                               self.clock, task_view=view)
        geometry = {"display_rotation": 1, "display_width": 320,
                    "display_height": 240, "display_geometry_generation": 2}
        read_events = transport.touch_events
        transport.touch_events = lambda after, limit: {
            **read_events(after, limit), **geometry}
        ui.start()
        ui.step()
        query_id = transport.issued[-1][2]
        transport.finish(query_id, {"snapshot_rowid": 1, "items": [],
                                    "next_cursor": None})
        ui.step()

        def send(*records):
            transport.touch_records = records
            ui.step()

        def swipe(start, end):
            middle = tuple((a + b) // 2 for a, b in zip(start, end))
            records = []
            for point, pressed, was_pressed, was_released in (
                    (start, True, True, False),
                    (middle, True, False, False),
                    (end, True, False, False),
                    (end, False, False, True)):
                transport.touch_newest += 1
                records.append({"sequence": transport.touch_newest,
                    **geometry, "x": point[0], "y": point[1],
                    "pressed": pressed, "was_pressed": was_pressed,
                    "was_released": was_released, "touch_count": 1})
            send(*records)

        swipe((100, 112), (100, 48))
        self.assertEqual(view.snapshot()["view"], "statistics")
        self.assertEqual(ui.status()["task_view"]["view"], "statistics")
        swipe((100, 48), (100, 112))
        self.assertEqual(view.snapshot()["view"], "ready")
        transport.model["view"] = "brew"
        ui.step()
        self.assertEqual(view.snapshot()["view"], "brew")

    def test_history_query_waits_for_the_active_statistics_page(self):
        transport = StatisticsTransport()
        now = berlin_midnight_utc_us(2026, 11, 21) + 12 * 60 * 60 * 1000000
        view = TaskView(self.service, transport, "runtime-stats-queue",
                        clock_us=lambda: now)
        view.step()
        statistics_job = transport.issued[-1]
        self.assertEqual(statistics_job[0], "shot_statistics_page")
        self.assertTrue(view.action("right"))
        self.assertEqual(view._query["kind"], "statistics")
        self.assertEqual(view._pending_query["kind"], "history")
        transport.finish(statistics_job[2], {"snapshot_rowid": 1,
            "items": [], "next_cursor": None})
        view.step()
        self.assertEqual(transport.issued[-1][0], "shot_page")
        self.assertEqual(view._query["kind"], "history")

    def test_steam_releases_the_statistics_overlay_until_next_user_entry(self):
        transport = StatisticsTransport()
        now = berlin_midnight_utc_us(2026, 11, 21) + 12 * 60 * 60 * 1000000
        view = TaskView(self.service, transport, "runtime-stats-steam",
                        clock_us=lambda: now)
        view.step()
        job_id = transport.issued[-1][2]
        transport.finish(job_id, {"snapshot_rowid": 1, "items": [],
                                  "next_cursor": None})
        view.step()
        self.assertTrue(view.action("up"))
        self.assertEqual(view.snapshot()["view"], "statistics")

        transport.model["values"]["steam"] = 1
        transport.machine_state["steam_mode"] = True
        view.step()
        self.assertEqual(view.snapshot()["view"], "ready")
        transport.model["values"]["steam"] = 0
        transport.machine_state["steam_mode"] = False
        view.step()
        self.assertEqual(view.snapshot()["view"], "ready",
            "ending steam does not reopen a statistics view it had preempted")

    def test_statistics_waits_for_valid_clock_and_reuses_cached_day_bounds(self):
        from firmware import task_view as task_view_module
        transport = StatisticsTransport()
        now = [1500000000000000]
        view = TaskView(self.service, transport, "runtime-stats-clock",
                        clock_us=lambda: now[0])
        original = task_view_module.berlin_date_from_utc_us
        with mock.patch.object(task_view_module, "berlin_date_from_utc_us",
                               wraps=original) as civil_date:
            view.step()
            self.assertEqual(transport.issued, [])
            self.assertFalse(view._statistics_display["loaded"])
            self.assertIsNone(view._statistics_next_midnight_us)

            now[0] = berlin_midnight_utc_us(2026, 11, 21) + \
                12 * 60 * 60 * 1000000
            view.step()
            self.assertEqual(transport.issued[-1][0], "shot_statistics_page")
            self.assertEqual(civil_date.call_count, 2)
            job_id = transport.issued[-1][2]
            transport.finish(job_id, {"snapshot_rowid": 1,
                "items": [], "next_cursor": None})
            view.step()
            self.assertEqual(civil_date.call_count, 2,
                "ordinary wakes compare cached Berlin bounds without date conversion")

    def test_history_axis_covers_full_machine_duration_and_clips_flow_samples(self):
        recipe = self.transport.selected
        detail = {"start_monotonic_us": 1000000, "end_monotonic_us": 81000000}
        self.assertEqual(self.view._detail_trace_target(recipe, detail), 80.0)
        self.assertEqual(self.view._trace_target({}), 40.0)
        self.assertEqual(self.view._trace_target({"target_time_s": 600}), 610.0)
        self.assertGreaterEqual(self.view._trace_target(recipe, 1000), 1000)
        self.view.step()
        self.view.action("right")
        self.transport.finish(self.transport.issued[-1][2],
                              {"offset": 0, "items": [{"id": "long"}]})
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2],
                              dict(detail, id="long", recipe=recipe))
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2], {
            "next_offset": 2, "eof": True, "items": [{
                "interval_end_us": 41000000, "temperature_mean_c": 93.0,
                "heat_percent": 40, "pump_strength_percent": 0,
                "quality_flags": 0}, {
                "interval_end_us": 81000000, "temperature_mean_c": 94.0,
                "heat_percent": 50, "quality_flags": 0}]})
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2], {
            "next_offset": 1, "eof": True, "items": [{
                "kind": "sample", "received_us": 81000000,
                "reported_flow_cg_s": 325, "quality_flags": 0}]})
        self.view.step()
        history = self.view.snapshot()
        self.assertEqual(history["trace_target_s"], 80.0)
        offset = int(80 * (TRACE_BINS - 1) / 80) * 4
        self.assertEqual(history["trace"][offset:offset + 4], bytes((172, 3, 50, 250)),
                         "stored flow above the axis ceiling clips instead of disappearing")
        pump_trace = history["pump_trace"]
        self.assertEqual(pump_trace[int(40 * (TRACE_BINS - 1) / 80)], 0)
        self.assertEqual(pump_trace[int(80 * (TRACE_BINS - 1) / 80)],
                         TRACE_MISSING,
                         "legacy nullable pump samples stay graph gaps")

    def test_startup_selection_reconciles_on_shot_store_ready_edge(self):
        transport = Transport()
        unspecified = {"id": "unspecified", "revision": 1,
            "name": "Unspecified", "target_temperature_c": None}
        pinoro = {"id": "pinoro", "revision": 1, "name": "Pinoro",
            "coffee_weight_g": 20.0, "target_output_g": 40.0,
            "target_time_s": 30.0, "target_temperature_c": 94.0}
        transport.selected = dict(unspecified)
        transport.catalog[("pinoro", 1)] = pinoro
        recipe_reads = []
        status_reads = []
        store = {"shot_store_state": "starting"}
        transport.recipe_selected = lambda: (
            recipe_reads.append(True) or dict(transport.selected))
        transport.data_status = lambda: (status_reads.append(True) or dict(store))
        clock = Clock(1000)
        view = TaskView(self.service, transport, "runtime-startup")
        self.assertEqual(len(recipe_reads), 1,
                         "construction sees the native starting snapshot once")
        self.assertEqual(view.snapshot()["recipe"]["name"], "Unspecified")

        view.step()
        self.assertEqual(len(status_reads), 1)
        self.assertEqual(len(recipe_reads), 1)
        store["shot_store_state"] = "ready"
        transport.selected = dict(pinoro)
        view.step()
        self.assertEqual(len(status_reads), 2)
        self.assertEqual(len(recipe_reads), 2)
        self.assertEqual(view.snapshot()["recipe"]["name"], "Pinoro")
        self.assertEqual(view.snapshot()["recipe"]["target_output_g"], 40.0)
        for _ in range(10):
            clock.value += 20
            view.step()
        self.assertEqual(len(status_reads), 2,
                         "successful startup sync needs no heartbeat")
        self.assertEqual(len(recipe_reads), 2,
                         "successful startup sync reads selected recipe only once")

    def test_startup_selection_failures_preserve_current_recipe_and_retry(self):
        transport = Transport()
        unspecified = {"id": "unspecified", "revision": 1,
            "name": "Unspecified", "target_temperature_c": None}
        pinoro = {"id": "pinoro", "revision": 1, "name": "Pinoro",
            "coffee_weight_g": 20.0, "target_output_g": 40.0,
            "target_time_s": 30.0, "target_temperature_c": 94.0}
        transport.selected = dict(unspecified)
        recipe_reads = []
        status_reads = []

        def recipe_selected():
            recipe_reads.append(True)
            if len(recipe_reads) == 2:
                raise RuntimeError("transient selected recipe read failure")
            return dict(transport.selected)

        def data_status():
            status_reads.append(True)
            if len(status_reads) == 1:
                raise RuntimeError("transient status failure")
            return {"shot_store_state": "ready"}

        transport.recipe_selected = recipe_selected
        transport.data_status = data_status
        clock = Clock(1000)
        view = TaskView(self.service, transport, "runtime-retry")
        view.step()
        self.assertEqual(view.snapshot()["recipe"]["name"], "Unspecified",
                         "status failure cannot clear a valid constructor snapshot")
        self.assertEqual(len(recipe_reads), 1)
        clock.value += 250
        view.step()
        self.assertEqual(view.snapshot()["recipe"]["name"], "Unspecified",
                         "selected-read failure cannot replace a valid recipe")
        self.assertEqual(len(recipe_reads), 2)
        transport.selected = dict(pinoro)
        clock.value += 250
        view.step()
        self.assertEqual(view.snapshot()["recipe"]["name"], "Pinoro")
        self.assertEqual(len(status_reads), 3)
        self.assertEqual(len(recipe_reads), 3)

    def test_pending_user_selection_wins_startup_reconciliation(self):
        transport = Transport()
        unspecified = {"id": "unspecified", "revision": 1,
            "name": "Unspecified", "target_temperature_c": None}
        pinoro = {"id": "pinoro", "revision": 1, "name": "Pinoro",
            "coffee_weight_g": 20.0, "target_output_g": 40.0,
            "target_time_s": 30.0, "target_temperature_c": 94.0}
        transport.selected = dict(unspecified)
        transport.catalog[("pinoro", 1)] = pinoro
        recipe_reads = []
        status_reads = []
        transport.recipe_selected = lambda: (
            recipe_reads.append(True) or dict(transport.selected))
        transport.data_status = lambda: (
            status_reads.append(True) or {"shot_store_state": "ready"})
        clock = Clock(1000)
        view = TaskView(self.service, transport, "runtime-user-select")
        self.assertTrue(view.action("select_recipe", recipe_id="pinoro",
                                    revision=1))
        job_id = transport.issued[-1][2]
        view.step()
        self.assertEqual(len(status_reads), 0,
                         "a pending user selection defers startup sync")
        self.assertEqual(len(recipe_reads), 1)

        transport.finish(job_id, {})
        view.step()
        self.assertEqual(view.snapshot()["recipe"]["name"], "Pinoro")
        self.assertEqual(len(status_reads), 1)
        self.assertEqual(len(recipe_reads), 3,
                         "the completed selection and one startup read both see Pinoro")
        for _ in range(5):
            clock.value += 250
            view.step()
        self.assertEqual(len(status_reads), 1)
        self.assertEqual(len(recipe_reads), 3)

    def test_recipe_selection_is_cached_and_changes_only_the_idle_target(self):
        self.view.step()
        self.assertTrue(self.view.action("left"))
        job_id = self.transport.issued[-1][2]
        recipes = [dict(self.transport.selected),
                   {"id": "light", "revision": 2, "name": "Light",
                    "coffee_weight_g": 17.0, "target_output_g": 34.0,
                    "target_time_s": 25.0, "target_temperature_c": 93.0}]
        self.transport.finish(job_id, {"items": recipes, "offset": 0,
                                       "next_offset": 2, "eof": True})
        self.view.step()
        self.assertTrue(self.view.action("down"))
        select_job = self.transport.issued[-1][2]
        self.transport.finish(select_job, {})
        self.view.step()
        self.assertEqual(self.view.snapshot()["recipe"]["name"], "Light")
        self.assertEqual(self.service.settings["target_temperature_c"], 93.0)
        self.assertEqual(self.service.updates[-1][0],
                         {"target_temperature_c": 93.0})

    def test_ready_chart_taps_leave_the_override_to_the_footer(self):
        from firmware import display_dimensions
        self.addCleanup(display_dimensions.configure, display_dimensions.ROTATION,
                        generation=display_dimensions.GENERATION)
        self.view.step()
        for rotation in (0, 1):
            width, height = display_dimensions.configure(rotation)
            before = self.service.enabled
            # The time axis moved into the old portrait touch region.
            self.view.handle_touch({"x": width // 2, "y": height - 42})
            self.assertEqual(self.service.enabled, before)
            self.view.handle_touch({"x": width // 2, "y": height - 16})
            self.assertEqual(self.service.enabled, not before)

    def test_touch_swipes_cover_the_content_and_bottom_arrow_selects_recipe(self):
        from firmware import display_dimensions
        display_dimensions.configure(0, 240, 320, 1)
        self.view.step()
        ui = BrewTemperatureUI(self.service, self.transport, "runtime-a",
                               self.clock, task_view=self.view)
        ui.start()

        def send(*events):
            self.transport.touch_records.extend(events)
            self.transport.touch_newest = events[-1]["sequence"]
            ui.step()
            self.transport.touch_records = []

        def touch(sequence, x, y, pressed, down=False, up=False):
            return {"sequence": sequence, "x": x, "y": y,
                    "pressed": pressed, "was_pressed": down,
                    "was_released": up}

        send(touch(1, 90, 42, True, down=True),
             touch(2, 60, 43, True), touch(3, 12, 43, False, up=True))
        self.assertEqual(self.view.snapshot()["view"], "recipes",
                         "a left swipe starts above the former bottom-only band")
        page_job = self.transport.issued[-1][2]
        recipes = [dict(self.transport.selected),
                   {"id": "light", "revision": 2, "name": "Light",
                    "coffee_weight_g": 17.0, "target_output_g": 34.0,
                    "target_time_s": 25.0, "target_temperature_c": 93.0}]
        self.transport.finish(page_job, {"items": recipes, "offset": 0,
                                         "next_offset": 2, "eof": True})
        ui.step()
        send(touch(4, 200, 292, True, down=True),
             touch(5, 200, 292, False, up=True))
        select_job = self.transport.issued[-1][2]
        self.assertEqual(self.transport.issued[-1][0], "recipe_select")
        self.transport.finish(select_job, {})
        ui.step()
        self.assertEqual(self.view.snapshot()["recipe"]["name"], "Light")

    def test_glass_and_strip_contacts_route_once_and_plan_yields_to_brew(self):
        # M5GFX rotates the CoreS3 strip with the LCD, so portrait touch
        # records can have negative x. These are the delivered coordinates.
        for rotation, size, strip_left, strip_right, plan_down, plan_up in (
                (0, (240, 320), ((-3, 150), (-39, 150)), ((-18, 150), (55, 150)),
                 ((-20, 90), (-20, 154)), ((-20, 154), (-20, 90))),
                (1, (320, 240), ((168, 253), (100, 253)), ((130, 251), (195, 251)),
                 ((155, 215), (155, 251)), ((155, 251), (155, 200)))):
            with self.subTest(rotation=rotation):
                transport = Transport()
                service = Service()
                view = TaskView(service, transport, "runtime-a")
                ui = BrewTemperatureUI(service, transport, "runtime-a",
                                       self.clock, task_view=view)
                geometry = {"display_rotation": rotation,
                            "display_width": size[0], "display_height": size[1],
                            "display_geometry_generation": 2}
                ring_read = transport.touch_events
                transport.touch_events = lambda after, limit: {
                    **ring_read(after, limit), **geometry}
                ui.start()

                def point(position, *, press=False, release=False, button=False, count=1):
                    transport.touch_newest += 1
                    return {"sequence": transport.touch_newest, **geometry,
                            "x": position[0], "y": position[1], "pressed": not release,
                            "was_pressed": press, "was_released": release,
                            "touch_count": count, "center_button": button}

                def send(*records):
                    transport.touch_records = records
                    ui.step()

                def swipe(start, end, *, button=False):
                    middle = tuple((a + b) // 2 for a, b in zip(start, end))
                    send(point(start, press=True, button=button), point(middle))
                    send(point(end), point(end, release=True))

                def state(expected):
                    self.assertEqual(view.snapshot()["view"], expected)

                swipe((35, 65), (121, 69))
                state("history")
                transport.finish(transport.issued[-1][2], {"offset": 0, "items": []})
                ui.step()
                swipe((92, 65), (92, 110))
                self.assertEqual(view.snapshot()["history_items"], [])
                swipe((125, 80), (40, 80))
                state("ready")
                swipe(*strip_right, button=True)
                state("history")
                swipe((125, 80), (40, 80))
                state("ready")
                swipe(*strip_left, button=True)
                state("recipes")
                swipe((35, 65), (121, 69))
                state("ready")

                swipe(*plan_down)
                state("plan")
                self.assertEqual(transport.contexts[-1]["plan"]["page"], 1)
                swipe((175, 81), (80, 82))
                self.assertEqual(transport.contexts[-1]["plan"]["page"], 2)
                swipe((175, 81), (80, 82))
                self.assertEqual(transport.contexts[-1]["plan"]["page"], 2)
                swipe(*plan_up, button=True)
                state("ready")
                swipe(*plan_down)
                transport.model["view"] = "brew"
                ui.step()
                state("brew")

    def test_center_button_requests_power_from_standby_and_after_a_ready_hold(self):
        requested = []
        view = TaskView(self.service, self.transport, "runtime-a", power=requested.append)
        ui = BrewTemperatureUI(self.service, self.transport, "runtime-a",
                               self.clock, task_view=view)
        ui.start()

        def send(x, y, at_us, pressed, *, button=False):
            self.transport.touch_newest += 1
            self.transport.touch_records = ({
                "sequence": self.transport.touch_newest, "touch_count": 1,
                "x": x, "y": y, "at_us": at_us, "pressed": pressed,
                "was_pressed": pressed, "was_released": not pressed,
                "center_button": button,
            },)
            ui.step()

        def press(held_us):
            send(-20, 150, 2000000, True, button=True)
            send(-20, 150, 2000000 + held_us, False)

        model = self.transport.model
        model["view"] = "standby"
        model["values"].update(machine_on=0, ready=0)
        send(120, 150, 1000000, True)
        send(120, 150, 1100000, False)
        send(-20, 150, 1500000, False)
        self.assertEqual(requested, [])
        press(100000)
        self.assertEqual(requested, [True])

        model["view"] = "ready"
        model["values"]["machine_on"] = 1
        press(1000000)
        self.assertEqual(requested, [True])
        model["values"]["ready"] = 1
        press(999999)
        self.assertEqual(requested, [True])
        press(1000000)
        self.assertEqual(requested, [True, False])
        model["view"] = "brew"
        press(1000000)
        self.assertEqual(requested, [True, False])

    def test_incomplete_contact_never_becomes_a_swipe_or_tap(self):
        ui = BrewTemperatureUI(self.service, self.transport, "runtime-a",
                               self.clock, task_view=self.view)
        ui.start()
        start = {"x": 100, "y": 100, "pressed": True, "was_pressed": True,
                 "touch_count": 1}
        end = {"x": 100, "y": 190, "pressed": False, "was_released": True,
               "touch_count": 1}
        pending = {"x": 100, "y": 155, "pressed": True, "touch_count": 1}
        for reset in ("second contact", "lost", "rotation"):
            with self.subTest(reset=reset):
                read = self.transport.touch_events
                sequence = self.transport.touch_newest
                self.transport.touch_newest = sequence + 1
                self.transport.touch_records = [{**start, "sequence": sequence + 1}]
                ui.step()
                reset_batch = {"lost": 1} if reset == "lost" else {}
                if reset == "rotation":
                    reset_batch.update(display_rotation=0, display_width=240,
                        display_height=320, display_geometry_generation=5)
                if reset == "second contact":
                    pending = {**pending, "touch_count": 2}
                self.transport.touch_newest = sequence + 3
                self.transport.touch_records = [
                    {**pending, "sequence": sequence + 2},
                    {**end, "sequence": sequence + 3}]
                self.transport.touch_events = lambda after, limit: {
                    **read(after, limit), **reset_batch}
                ui.step()
                self.transport.touch_events = read
                pending = {**pending, "touch_count": 1}
                self.assertEqual(self.view.snapshot()["view"], "ready")
                self.assertTrue(self.service.enabled)

    def test_plan_snapshots_selection_and_uses_the_existing_brew_settings(self):
        self.transport.selected.update(pump_strength_percent=52,
            preinfusion_enabled=True, preinfusion_start_percent=24,
            preinfusion_target_pressure_mbar=2500,
            pressurized_bloom_duration_s=2.5, bloom_duration_s=6.5,
            target_output_g=38, target_time_s=32)
        self.transport.pump_state.update(flow_enabled=True, flow_model_flow_valid=True,
            flow_settings={"max_pressure_mbar": 8700, "handoff_pressure_mbar": 4350},
            preinfusion_pressure_timeout_s=30)

        class Control:
            def output_stop_snapshot(self, include_requests=False):
                return {"enabled": True}

        self.service.control = Control()
        self.assertTrue(self.view.action("down"))
        overview = self.transport.contexts[-1]["plan"]
        self.assertEqual(overview["rows"], (
            ("Preinfusion", "24% drive"),
            ("Pressurized bloom", "2.5 bar"), ("Bloom", "Pump off"),
            ("Handoff", "52% drive"), ("Extraction", "1.19 g/s water"),
            ("Stop", "38.0 g predicted")))
        self.transport.selected = dict(self.transport.selected, revision=2, target_time_s=20)
        self.view.action("left")
        self.assertIn(("Advance", "2.5 bar pressure"),
                      self.transport.contexts[-1]["plan"]["rows"])
        self.assertIn(("Abort after", "30 s"),
                      self.transport.contexts[-1]["plan"]["rows"])
        self.view.action("left")
        self.assertIn(("Hold for", "2.5 s"),
                      self.transport.contexts[-1]["plan"]["rows"])
        self.view.action("left")
        self.assertIn(("Advance", "6.5 s"), self.transport.contexts[-1]["plan"]["rows"])
        self.view.action("left")
        rows = self.transport.contexts[-1]["plan"]["rows"]
        self.assertIn(("Advance at", "4.35 bar"), rows)
        self.assertIn(("or cup flow", "1.19 g/s"), rows)
        self.view.action("left")
        rows = self.transport.contexts[-1]["plan"]["rows"]
        self.assertIn(("Pressure cap", "Up to 8.7 bar"), rows)
        self.assertIn(("Finish", "38.0 g predicted"), rows)
        self.assertEqual(self.view.snapshot()["recipe"]["revision"], 1)
        self.assertEqual(self.transport.issued, [])

    def test_staged_plan_reads_the_opened_revision_and_returns_from_the_finish_page(self):
        self.transport.selected.update(profile_kind="stages", stage_count=1)
        self.assertTrue(self.view.action("down"))
        operation, arguments, job_id = self.transport.issued[-1]
        self.assertEqual((operation, arguments), ("recipe_detail", ("espresso", 1)))
        opened = dict(self.transport.selected)
        self.transport.selected = dict(opened, revision=2)
        opened["profile"] = {"definition": {"version": 1, "stages": [
            {"name": "Fill", "pump": {"target": "water_flow", "end": 4},
             "limit": {"target": "pressure", "value": 7},
             "exits": [{"axis": "stage_water", "op": "gte", "value": 65,
                        "action": "advance"}]}],
            "finish": [{"axis": "cup_weight", "op": "gte", "value": 36,
                        "action": "finish"}]}}
        self.transport.finish(job_id, opened)
        self.view.step()
        overview = self.transport.contexts[-1]["plan"]
        self.assertEqual(overview["rows"], (("Fill", "4 mL/s"), ("Stop", "36 g predicted")))
        self.view.action("left")
        rows = self.transport.contexts[-1]["plan"]["rows"]
        self.assertIn(("Limit", "7 bar"), rows)
        self.assertIn(("Advance", "Stage water >= 65mL"), rows)
        self.view.action("left")
        self.assertIn(("Finish", "36 g predicted"), self.transport.contexts[-1]["plan"]["rows"])
        self.view.action("up")
        self.assertEqual(self.view.snapshot()["view"], "ready")
        self.assertEqual(self.view.snapshot()["recipe"]["revision"], 2)
        self.assertEqual(len(self.transport.issued), 1)

    def test_recipe_paging_selects_each_boundary_and_wraps_in_both_directions(self):
        recipes = [{"id": "recipe-%d" % index, "revision": 1,
                    "name": "R%d" % index, "coffee_weight_g": 18.0,
                    "target_output_g": 36.0, "target_time_s": 28.0,
                    "target_temperature_c": 94.0}
                   for index in range(10)]
        self.transport.catalog = {(item["id"], item["revision"]): item
                                  for item in recipes}
        self.transport.selected = dict(recipes[-1])
        self.view = TaskView(self.service, self.transport, "runtime-a")
        self.view.step()
        self.view.action("left")
        first_job = self.transport.issued[-1][2]
        self.transport.finish(first_job, {"offset": 0, "next_offset": 8,
            "eof": False, "items": recipes[:8]})
        self.view.step()
        second_page = self.transport.issued[-1]
        self.assertEqual(second_page[0], "recipe_page")
        self.assertEqual(second_page[1][0], 8,
                         "entry locates the already selected recipe beyond page one")
        self.transport.finish(second_page[2], {"offset": 8, "next_offset": 10,
            "eof": True, "items": recipes[8:]})
        self.view.step()
        self.assertEqual(self.view.snapshot()["recipe"]["id"], "recipe-9")
        self.assertEqual(self.view.snapshot()["recipe_index"], 10)
        self.assertIsNone(self.view.snapshot()["recipe_count"],
                          "an eight-item page is not advertised as the global count")

        self.view.action("down")
        page_zero = self.transport.issued[-1]
        self.assertEqual(page_zero[0], "recipe_page")
        self.assertEqual(page_zero[1][0], 0)
        self.transport.finish(page_zero[2], {"offset": 0, "next_offset": 8,
            "eof": False, "items": recipes[:8]})
        self.view.step()
        select_zero = self.transport.issued[-1]
        self.assertEqual(select_zero[0], "recipe_select")
        self.assertEqual(select_zero[1][0], "recipe-0")
        self.transport.finish(select_zero[2], {})
        self.view.step()
        self.assertEqual(self.view.snapshot()["recipe"]["id"], "recipe-0")

        self.view.action("up")
        scan_page = self.transport.issued[-1]
        self.assertEqual(scan_page[0], "recipe_page")
        self.transport.finish(scan_page[2], {"offset": 0, "next_offset": 8,
            "eof": False, "items": recipes[:8]})
        self.view.step()
        last_page = self.transport.issued[-1]
        self.assertEqual(last_page[1][0], 8)
        self.transport.finish(last_page[2], {"offset": 8, "next_offset": 10,
            "eof": True, "items": recipes[8:]})
        self.view.step()
        select_last = self.transport.issued[-1]
        self.assertEqual(select_last[0], "recipe_select")
        self.assertEqual(select_last[1][0], "recipe-9")

    def test_midshot_attach_keeps_native_entries_and_pinned_names_after_recipe_edit(self):
        from firmware.connection_state import _browser_task_view
        recipe = dict(self.transport.selected, revision=3, stage_count=4, profile_kind="stages")
        self.transport.model.update(view="brew", recipe=recipe, shot_id="pinned",
            weight_trace=bytes([0, 0, 2, 255] + [254] * (TRACE_BINS - 4)),
            target_pressure_trace=bytes([15, 15, 28, 255] + [254] * (TRACE_BINS - 4)),
            stage_start_ms=[0, 2599, 15199], start_us=1000000)
        self.transport.model["values"].update(profile_stage=2, profile_pump=3,
            profile_target=2.77, stage_fraction=.1451)
        self.view.step()
        operation, arguments, job = self.transport.issued[-1]
        self.assertEqual((operation, arguments), ("recipe_detail", (recipe["id"], 3)))
        self.transport.selected = dict(recipe, revision=4, name="Edited during brewing")
        self.transport.finish(job, dict(recipe, profile={"definition": {
            "stages": [{"name": name} for name in ("Soak", "Soak", "Ramp", "Extract")]}}))
        self.view.step()
        status = self.view.snapshot()
        self.assertEqual(status["recipe"]["revision"], 3)
        self.assertEqual(status["stage_start_ms"], [0, 2599, 15199])
        self.assertEqual(status["active_stage"]["fraction"], .1451)
        self.assertEqual(self.transport.contexts[-1]["stage_names"][2], "Ramp")
        browser = _browser_task_view(self.view.status(packed_traces=True))
        self.assertEqual(browser["chart_trace"]["units"][-2:], ["half_g", "target_decibar"])
        self.assertEqual(browser["chart_trace"]["rows"][2][-2:], [2, 28])
        self.assertNotIn("target_pressure_trace", browser)
        self.transport.model.update(view="result", stage_start_ms=[0, 2599, 15199, 25399],
                                    review_stop="weight stop", timestamp="12.12.2026 07:29 UTC",
                                    trace_observed_span_s=55.755, pump_start_s=4.605)
        self.transport.model["values"]["total_time"] = 48.4
        self.view.step()
        self.assertEqual(self.view.status()["review_stop"], "weight stop")
        self.assertEqual(self.view.status()["timestamp"], "12.12.2026 07:29 UTC")
        from firmware import display_dimensions
        for rotation in (0, 1):
            display_dimensions.configure(rotation)
            left, span, center = display_dimensions.review_stage_strip()
            tap = {"x": left + round(span * (4.605 + 16.65) / 55.755), "y": center}
            self.view.handle_touch(tap)
            context = self.transport.contexts[-1]
            self.assertEqual(context["inspected_stage"], 2)
            self.assertEqual(context["timestamp"], "Ramp 10.2 s")
            self.assertEqual(context["stage_end_ms"], 48400)
            self.view.handle_touch(tap)
            self.assertNotIn("inspected_stage", self.transport.contexts[-1])

    def test_strip_inspection_handles_a_two_ms_marker_and_partial_history(self):
        from firmware import display_dimensions
        self.view.step()
        self.view.action("right")
        self.transport.finish(self.transport.issued[-1][2], {"offset": 0, "total_count": 1,
            "items": [{"id": "stopped"}]})
        self.view.step()
        recipe = dict(self.transport.selected, revision=2, profile_kind="stages", stage_count=4)
        self.transport.selected = dict(recipe, revision=3)
        self.transport.finish(self.transport.issued[-1][2], {"id": "stopped", "recipe": recipe,
            "start_monotonic_us": 1000000, "end_monotonic_us": 21000000,
            "status": "interrupted", "last_weight_delta_cg": 132,
            "stage_trace": [
                {"elapsed_ms": 0, "stage": 0, "reason": "entered"},
                {"elapsed_ms": 1, "stage": 0, "reason": "pump_on"},
                {"elapsed_ms": 2, "stage": 0, "reason": "stage_exit", "action": 1},
                {"elapsed_ms": 9500, "stage": 1, "reason": "stage_exit", "action": 1}]})
        self.view.step()
        for kind in ("shot_samples", "shot_scale_events", "shot_pressure_events"):
            self.assertEqual(self.transport.issued[-1][0], kind)
            self.transport.finish(self.transport.issued[-1][2],
                                  {"offset": 0, "next_offset": 0, "items": [], "eof": True})
            self.view.step()
        operation, args, job = self.transport.issued[-1]
        self.assertEqual((operation, args), ("recipe_detail", (recipe["id"], 2)))
        self.transport.finish(job, dict(recipe, profile={"definition": {
            "stages": [{"name": "Fill"}, {"name": "Fill"}, {}, {"name": "Skipped"}]}}))
        self.view.step()
        for rotation in (0, 1):
            display_dimensions.configure(rotation)
            left, span, center = display_dimensions.review_stage_strip()
            self.view.handle_touch({"x": left, "y": center})
            context = self.transport.contexts[-1]
            self.assertEqual(context["stage_start_ms"], [0, 2, 9500])
            self.assertEqual(context["stage_end_ms"], 9500)
            self.assertEqual(context["timestamp"], "Fill 0.002 s")
            self.assertEqual(context["review_stop"], "Partial / Interrupted")
            self.assertEqual(context["values"]["yield_g"], 1.32)
            self.view.handle_touch({"x": left + span - 1, "y": center})
            self.assertNotIn("inspected_stage", self.transport.contexts[-1])
            self.view.handle_touch({"x": display_dimensions.WIDTH - 18, "y": 36})
            self.assertEqual(self.transport.contexts[-1]["values"]["review_details"], 1)
            self.view.handle_touch({"x": left + 1, "y": 10})
        self.view.handle_touch({"gesture": "left"})
        self.assertEqual(self.view.snapshot()["view"], "ready")

    def test_recovered_history_uses_page_extent_without_inventing_a_stop(self):
        self.view.step()
        self.view.action("right")

        def finish(kind, value):
            operation, _, job = self.transport.issued[-1]
            self.assertEqual(operation, kind)
            self.transport.finish(job, value)
            self.view.step()

        finish("shot_page", {"offset": 0, "total_count": 1, "items": [{"id": "recovered"}]})
        recipe = dict(self.transport.selected, revision=2, profile_kind="stages",
                      stage_count=4, target_time_s=0)
        finish("shot_detail", {"id": "recovered", "recipe": recipe, "status": "interrupted",
            "start_monotonic_us": 6000000, "requested_monotonic_us": 1000000,
            "end_monotonic_us": None, "last_weight_delta_cg": 132,
            "stage_trace": [
                {"elapsed_ms": 0, "stage": 0, "reason": "entered"},
                {"elapsed_ms": 1, "stage": 0, "reason": "pump_on"},
                {"elapsed_ms": 2, "stage": 0, "reason": "stage_exit", "action": 1},
                {"elapsed_ms": 9500, "stage": 1, "reason": "stage_exit", "action": 1}]})
        finish("shot_samples", {"offset": 0, "next_offset": 1, "eof": False, "items": [
            {"interval_end_us": 6500000, "pump_strength_percent": 71, "temperature_mean_c": 92}]})
        finish("shot_samples", {"offset": 1, "next_offset": 2, "eof": True, "items": [
            {"interval_end_us": 51000000, "pump_strength_percent": 0}]})
        finish("shot_scale_events", {"offset": 0, "next_offset": 0, "items": [], "eof": True})
        finish("shot_pressure_events", {"offset": 0, "next_offset": 1, "eof": True, "items": [
            {"received_us": 52000000, "kind": "sample", "pressure_valid": True,
             "has_filtered_pressure": True, "filtered_pressure_millibar": 6500}]})
        context = self.transport.contexts[-1]
        self.assertIsNone(context["values"]["total_time"])
        self.assertEqual(context["review_stop"], "Partial / Interrupted")
        self.assertEqual(context["stage_start_ms"], [0, 2, 9500])
        self.assertEqual(context["stage_end_ms"], 9500)
        self.assertEqual(context["trace_observed_span_s"], 51)
        def slot(seconds):
            return int(seconds * (TRACE_BINS - 1) / context["trace_target_s"])
        self.assertEqual(context["pump_trace"][slot(5.5)], 71)
        self.assertEqual(context["pump_trace"][slot(50)], 0)
        self.assertEqual(context["pressure_trace"][slot(51)], 65)
        self.assertEqual(int.from_bytes(context["trace"][4*slot(5.5):4*slot(5.5)+2], "little"), 920)

    def test_history_queries_preserve_recorded_values_and_publish_native_context(self):
        self.view.step()
        initial_trace_revision = 0
        self.view.action("right")
        page_job = self.transport.issued[-1][2]
        self.transport.finish(page_job, {"offset": 0, "total_count": 18,
            "items": [{"id": "shot-a"}]})
        self.view.step()
        detail_job = self.transport.issued[-1][2]
        recipe = dict(self.transport.selected)
        detail = {"id": "shot-a", "recipe": recipe,
                  "start_monotonic_us": 1000000, "end_monotonic_us": 6000000,
                  "start_utc_us": 1700000000000000,
                  "cup_onset_us": 2000000, "cup_duration_us": 4000000,
                  "scale_baseline_weight_cg": 1000,
                  "last_weight_delta_cg": 9900, "scale_quality_flags": 4}
        self.transport.finish(detail_job, detail)
        self.view.step()
        samples_job = self.transport.issued[-1][2]
        samples = {"offset": 0, "next_offset": 1, "eof": False,
                   "items": [
                       {"interval_end_us": 2000000, "temperature_mean_c": 91.0,
                        "heat_percent": 50, "heater_observations": 1, "quality_flags": 0},
                   ]}
        self.transport.finish(samples_job, samples)
        self.view.step()
        self.assertIsNone(self.view.snapshot()["temperature_min_c"],
                          "do not show partial history statistics")
        samples_job = self.transport.issued[-1][2]
        samples = {"offset": 1, "next_offset": 4, "eof": True,
                   "items": [
                       {"interval_end_us": 5000000, "temperature_mean_c": 93.0,
                        "heat_percent": 25, "heater_observations": 3, "quality_flags": 0},
                       {"interval_end_us": 5500000, "temperature_mean_c": 0.0,
                        "heat_percent": 100, "heater_observations": 100, "quality_flags": 1},
                       {"interval_end_us": 7000000, "temperature_mean_c": 149.0,
                        "heat_percent": 100, "heater_observations": 100, "quality_flags": 0},
                   ]}
        self.transport.finish(samples_job, samples)
        self.view.step()
        flow_job = self.transport.issued[-1][2]
        flow = {"offset": 0, "next_offset": 2, "eof": True,
                "items": [
                    {"kind": "sample", "received_us": 2000000,
                     "reported_flow_cg_s": 80, "filtered_weight_cg": 1200,
                     "quality_flags": 0},
                    {"kind": "sample", "received_us": 5000000,
                     "reported_flow_cg_s": 100, "filtered_weight_cg": 4600,
                     "quality_flags": 0},
                    {"kind": "quality", "received_us": 7000000,
                     "quality_flags": 1},
                ]}
        self.transport.finish(flow_job, flow)
        self.view.step()
        pressure_job = self.transport.issued[-1][2]
        self.assertEqual(self.transport.issued[-1][0], "shot_pressure_events")
        self.transport.finish(pressure_job, {"offset": 0, "next_offset": 5,
            "eof": True, "items": [
                {"kind": "sample", "received_us": 2000000,
                 "generation": 1, "pressure_valid": True,
                 "has_filtered_pressure": True,
                 "filtered_pressure_millibar": 15000, "quality_flags": 0},
                {"kind": "quality", "received_us": 3000000,
                 "generation": 1, "reason": "i2c_error",
                 "loss_first_received_us": 3000000,
                 "loss_last_received_us": 3000000,
                 "quality_flags": 2},
                {"kind": "sample", "received_us": 4000000,
                 "generation": 2, "pressure_valid": True,
                 "has_filtered_pressure": True,
                 "filtered_pressure_millibar": 15500, "quality_flags": 0},
                {"kind": "sample", "received_us": 5000000,
                 "generation": 2, "pressure_valid": True,
                 "has_filtered_pressure": True,
                 "filtered_pressure_millibar": 16000, "quality_flags": 0},
                {"kind": "sample", "received_us": 7000000,
                 "generation": 2, "pressure_valid": True,
                 "has_filtered_pressure": True,
                 "filtered_pressure_millibar": 10000, "quality_flags": 0},
            ]})
        self.view.step()

        state = self.view.snapshot()
        self.assertEqual(state["view"], "history")
        self.assertFalse(state["history_loading"])
        self.assertEqual(state["total_duration_s"], 5.0)
        self.assertEqual(state["coffee_duration_s"], 4.0)
        self.assertEqual(state["average_flow_g_s"], 9.0)
        self.assertEqual(state["temperature_min_c"], 91.0)
        self.assertEqual(state["temperature_max_c"], 93.0)
        self.assertEqual(state["average_heat_percent"], 31.25,
                         "weight by heater observations and exclude bad samples and tail")
        self.assertGreater(state["trace_revision"], initial_trace_revision,
                           "history pages advance the unified chart revision")
        self.assertEqual(len(state["trace"]), TRACE_BINS * 4)
        pressure_trace = state["pressure_trace"]
        self.assertEqual(len(pressure_trace), TRACE_BINS)
        self.assertEqual(pressure_trace[1], 150,
                         "recorded 15 bar remains above the 12 bar display scale")
        self.assertEqual(pressure_trace[3], TRACE_PRESSURE_MISSING,
                         "timestamped fault breaks the historical line")
        self.assertEqual(pressure_trace[7], 160)
        self.assertEqual(pressure_trace[11], TRACE_PRESSURE_UNOBSERVED,
                         "pressure after machine end is not assigned to this shot")
        public = self.view.status()
        self.assertIsInstance(public["trace"], list)
        self.assertEqual(len(public["trace"]), TRACE_BINS * 4)
        packed = self.view.status(packed_traces=True)
        self.assertIsInstance(packed["trace"], bytes)
        self.assertEqual(len(packed["trace"]), TRACE_BINS * 4)
        context = self.transport.contexts[-1]
        self.assertEqual(context["view"], "history")
        self.assertEqual(context["recipe_name"], "Morning")
        self.assertEqual(context["timestamp"], "14.11.2023 22:13 UTC")
        self.assertEqual(context["values"]["dose"], 18.0)
        self.assertEqual(context["values"]["total_time"], 5.0)
        self.assertEqual(context["values"]["average_flow"], 9.0)
        self.assertEqual(context["values"]["index"], 1)
        self.assertEqual(context["values"]["count"], 18)
        self.assertEqual(context["trace"], packed["trace"])
        self.assertEqual(context["pressure_trace"], packed["pressure_trace"])

        frozen_recipe = dict(recipe, name="Shot snapshot", revision=2)
        self.transport.selected = dict(recipe, id="later", revision=4,
                                       name="Later selection")
        self.transport.model.update(view="result", recipe=frozen_recipe,
                                    recipe_name="Shot snapshot")
        self.transport.model["values"].update(total_time=5.0, coffee_time=4.0,
            average_flow=9.0, dose=18.0, output=36.0, duration=28.0,
            recipe_temperature=94.0, temperature_min=91.0,
            temperature_max=93.0, average_heat=31.25)
        result = self.view.snapshot()
        self.assertEqual(result["view"], "result",
                         "native auto-view replaces manual history after shot completion")
        self.assertEqual(result["recipe"]["name"], "Shot snapshot",
                         "the native frozen shot recipe survives a newer selection")
        self.assertEqual(result["total_duration_s"], 5.0)
        self.assertEqual(result["average_flow_g_s"], 9.0)
        self.assertEqual(result["temperature_min_c"], state["temperature_min_c"])
        self.assertEqual(result["temperature_max_c"], state["temperature_max_c"])
        self.assertEqual(result["average_heat_percent"], state["average_heat_percent"])

    def test_history_phases_and_all_traces_use_the_recorded_request_origin(self):
        self.view.step()
        self.view.action("right")
        self.transport.finish(self.transport.issued[-1][2],
            {"offset": 0, "items": [{"id": "phases"}]})
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2], {
            "id": "phases", "recipe": dict(self.transport.selected, preinfusion_enabled=True),
            "requested_monotonic_us": 2000000, "start_monotonic_us": 14300000,
            "normal_brew_start_us": 17500000, "end_monotonic_us": 29800000,
            "scale_tail_end_us": 35300000})
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2], {
            "next_offset": 1, "eof": True, "items": [{
                "interval_end_us": 17500000, "temperature_mean_c": 94.0,
                "heat_percent": 40, "heater_observations": 1,
                "pump_strength_percent": 80, "quality_flags": 0}]})
        self.view.step()
        thermal_job = self.transport.issued[-1][2]
        self.assertEqual(self.transport.issued[-1][:2],
            ("shot_recording_samples", ("phases", 0, 16, True, True, True)))
        self.transport.finish(thermal_job, {"offset": 0, "next_offset": 2,
            "eof": True, "items": [
                [1, 30100000, 4, 0, 0, 104000, 10000, 0, 0, 1,
                 0, 0, 1, 0, 30100000, 0, None, None, 0, None, 0],
                [2, 34300000, 4, 0, 0, None, None, None, None, 1,
                 0, 0, 1, None, None, 0, None, None, 0, None, 0],
            ]})
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2], {
            "next_offset": 2, "eof": True, "items": [
                {"kind": "sample", "received_us": 17500000,
                 "reported_flow_cg_s": 125, "quality_flags": 0},
                {"kind": "sample", "received_us": 30100000,
                 "reported_flow_cg_s": 0, "quality_flags": 0}]})
        self.view.step()
        self.transport.finish(self.transport.issued[-1][2], {
            "next_offset": 2, "eof": True, "items": [{
                "kind": "sample", "received_us": 17500000, "generation": 1,
                "pressure_valid": True, "has_filtered_pressure": True,
                "filtered_pressure_millibar": 9000, "quality_flags": 0}, {
                "kind": "sample", "received_us": 30100000, "generation": 1,
                "pressure_valid": True, "has_filtered_pressure": True,
                "filtered_pressure_millibar": 0, "quality_flags": 0}]})
        self.view.step()
        context = self.transport.contexts[-1]
        self.assertEqual(context["values"]["preheat_time"], 12.3)
        self.assertEqual(context["values"]["preinfusion_time"], 3.2)
        self.assertEqual(context["values"]["brewing_time"], 12.3)
        self.assertEqual(context["values"]["total_time"], 15.5)
        self.assertEqual(context["pump_start_s"], 12.3)
        self.assertEqual(context["trace_observed_span_s"], 33.3)
        self.assertEqual(context["values"]["finishing_time"], 5.5)
        self.assertEqual(context["trace_target_s"], 60.0)
        self.assertEqual(context["trace"][19 * 4:20 * 4], bytes((172, 3, 40, 125)))
        self.assertEqual(context["pump_trace"][19], 80)
        self.assertEqual(context["pressure_trace"][19], 90)
        tail_bin = int(28.1 * 75 / 60.0)
        self.assertEqual(context["trace"][tail_bin * 4:tail_bin * 4 + 4],
            bytes((172, 3, 0, 0)),
            "finishing keeps real temperature and heater zero plus valid flow zero")
        self.assertEqual(context["pump_trace"][tail_bin], 254,
            "a thermal sample during finishing supplies no pump measurement")
        self.assertEqual(context["pressure_trace"][tail_bin], 0,
            "measured zero pressure remains visible through finishing")
        absent_bin = int(32.3 * 75 / 60.0)
        self.assertEqual(context["trace"][absent_bin * 4:absent_bin * 4 + 3],
            bytes((254, 255, 254)),
            "absent recovery sensor readings remain unobserved")
        self.assertEqual(context["trace"][0:4], bytes((254, 255, 254, 254)),
            "history leaves unrecorded preheat samples empty")
        from firmware import display_dimensions
        left, span, center = display_dimensions.review_stage_strip()
        for at, caption in ((1, "Preheat 12.3 s"), (13, "Preinfusion 3.2 s"),
                            (20, "Brewing 12.3 s"), (30, "Finishing 5.5 s")):
            self.view.handle_touch({"x": left + round(span * at / 33.3), "y": center})
            self.assertEqual(self.transport.contexts[-1]["timestamp"], caption)

    def test_history_arrows_select_the_shot_at_the_drawn_positions(self):
        from firmware import display_dimensions
        self.view.step()
        for rotation in (0, 1):
            display_dimensions.configure(rotation)
            self.view.action("right")
            self.transport.finish(self.transport.issued[-1][2], {
                "offset": 0, "total_count": 2,
                "items": [{"id": "shot-a"}, {"id": "shot-b"}]})
            self.view.step()
            self.transport.jobs[self.transport.issued[-1][2]] = {"state": "failed"}
            self.view.step()
            nav = display_dimensions.history_navigation()
            self.view.handle_touch({"x": nav["down_x"], "y": nav["y"]})
            self.assertEqual(self.transport.issued[-1][:2], ("shot_detail", ("shot-b",)))
            self.transport.jobs[self.transport.issued[-1][2]] = {"state": "failed"}
            self.view.step()
            self.view.handle_touch({"x": nav["up_x"], "y": nav["y"]})
            self.assertEqual(self.transport.issued[-1][:2], ("shot_detail", ("shot-a",)))

    def test_history_pressure_gap_survives_page_boundary(self):
        view = TaskView(self.service, self.transport, "runtime-a")
        shot_id = "history-gap"
        view._view = "history"
        view._view_generation = 4
        view._history = [{"id": shot_id}]
        view._history_index = 0
        detail = {"id": shot_id,
            "recipe": {"target_time_s": 28.0},
            "start_monotonic_us": 1000000,
            "end_monotonic_us": 10000000}
        view._history_detail = detail
        fault_at = 3030000
        sample_at = 3100000
        target = view._detail_trace_target(detail["recipe"], detail)
        fault_bin = view._pressure_trace_index(
            (fault_at - detail["start_monotonic_us"]) / 1000000.0, target)
        recovery_bin = view._pressure_trace_index(
            (sample_at - detail["start_monotonic_us"]) / 1000000.0, target)
        self.assertEqual(fault_bin, recovery_bin)

        first_page = {"offset": 0, "next_offset": 1, "eof": False,
            "items": [{"kind": "quality", "received_us": fault_at,
                "generation": 1, "sequence": 1, "quality_flags": 2,
                "reason": "i2c_error", "loss_first_received_us": fault_at,
                "loss_last_received_us": fault_at}]}
        view._consume_pressure_events(first_page, {
            "kind": "history_pressure", "shot_id": shot_id,
            "offset": 0, "count": 0, "target": target, "generation": None})
        queued = view._query
        self.assertEqual(queued["kind"], "history_pressure")
        self.assertTrue(queued["metadata"]["gap_pending"])
        self.assertEqual(queued["metadata"]["gap_bin"], fault_bin)
        second_page = {"offset": 1, "next_offset": 2, "eof": True,
            "items": [{"kind": "sample", "received_us": sample_at,
                "generation": 1, "sequence": 2, "quality_flags": 0,
                "pressure_valid": True, "has_filtered_pressure": True,
                "filtered_pressure_millibar": 7000}]}
        self.transport.finish(queued["job_id"], second_page)
        view._poll_query()
        self.assertEqual(view._history_pressure_trace[fault_bin],
            TRACE_PRESSURE_MISSING,
            "same-bin recovery on the next page must not overwrite the fault gap")

    def test_native_snapshot_reports_steam_enablement_separately_from_activity(self):
        values = self.transport.model["values"]
        values["override"] = 0
        for enabled, active in ((False, False), (True, True), (True, False)):
            values["steam_override"] = int(enabled)
            values["steam_active"] = int(active)
            task = self.view.snapshot()
            self.assertIs(task["steam_override_enabled"], enabled)
            self.assertIs(task["steam_override_active"], active)
            self.assertFalse(task["recipe_override"])
    def test_native_projection_reports_cleaning_status_and_flush_uncertainty(self):
        self.transport.machine_state.update(timer_state="cleaning",
            cleaning_flush_count=3, cleaning_flush_count_uncertain=True,
            steam_mode=True, steam_mode_known=True)
        state = self.view.snapshot()
        self.assertEqual(state["timer_state"], "cleaning")
        self.assertEqual(state["cleaning_flush_count"], 3)
        self.assertTrue(state["cleaning_flush_count_uncertain"])
        self.assertTrue(state["steam_mode_known"])
    def test_browser_recipe_selection_completes_while_machine_is_standby(self):
        self.transport.model["view"] = "standby"
        self.transport.model["values"].update(machine_on=0, ready=0)
        self.transport.machine_state.update(timer_state="off", temperature_c=None)
        saved = dict(self.transport.selected, revision=2,
                     preinfusion_enabled=True, preinfusion_start_percent=60,
                     preinfusion_target_pressure_mbar=4000, bloom_duration_s=5)
        self.transport.catalog[(saved["id"], 2)] = saved
        self.assertTrue(self.view.action("select_recipe", recipe_id=saved["id"],
                                         revision=2))
        job_id = self.transport.issued[-1][2]
        self.view.step()
        self.transport.finish(job_id, {})
        self.view.step()
        self.assertEqual(self.view.status()["recipe"], saved)
        self.assertEqual(self.view.status()["view"], "standby")

    def test_pump_strength_status_and_scoped_actions_use_native_authority(self):
        self.view.step()
        status = self.view.status()["pump_strength"]
        expected = dict(self.transport.pump_state)
        expected.update({"reported_level_valid": True,
                         "reported_level_percent": 0})
        self.assertEqual(status, expected)
        self.transport.pump_state["dimmer_level_valid"] = False
        self.transport.pump_state["dimmer_level_percent"] = None
        unknown = self.view.status()["pump_strength"]
        self.assertFalse(unknown["reported_level_valid"])
        self.assertIsNone(unknown["reported_level_percent"])
        self.transport.pump_state["dimmer_level_valid"] = True
        self.transport.pump_state["dimmer_level_percent"] = 0
        self.assertTrue(self.view.action("pump_strength_override",
            pump_strength_percent=0, expected_idle_generation=11))
        self.assertEqual(self.transport.pump_calls[-1],
                         ("override", 0, None, 11))

        self.transport.pump_state.update({"shot_active": True,
            "shot_id": "shot-live", "shot_recipe_percent": 100,
            "override_active": False, "idle_generation": 12})
        self.transport.model["view"] = "brew"
        self.transport.machine_state["timer_state"] = "shot"
        self.assertTrue(self.view.action("pump_strength_override",
            pump_strength_percent=100, expected_shot_id="shot-live"))
        self.assertEqual(self.transport.pump_calls[-1],
                         ("override", 100, "shot-live", None))
        self.assertTrue(self.view.action("pump_strength_reset",
            expected_shot_id="shot-live"))
        self.assertEqual(self.transport.pump_calls[-1],
                         ("reset", "shot-live", None))
        self.transport.pump_state.update({"set_ack_uncertain": True,
            "recovery_pending": True,
            "readiness": "error", "error": "set_no_ack"})
        latched = self.view.status()["pump_strength"]
        self.assertTrue(latched["set_ack_uncertain"])
        self.assertTrue(latched["recovery_pending"])
        self.assertEqual(latched["readiness"], "error")
        self.assertEqual(latched["error"], "set_no_ack")

    def test_recipe_target_uses_temperature_service_jobs_and_reconciles_a_b_a(self):
        service, _clock, _native, _control = make_service()
        query_transport = Transport()
        view = TaskView(service, query_transport, "runtime-a")
        view.step()
        request_ids = []
        original_request = service.request_update

        def capture_request(values, revision, request_id, **kwargs):
            request_ids.append(request_id)
            return original_request(values, revision, request_id, **kwargs)

        service.request_update = capture_request
        for recipe_id, revision, target in (("light", 2, 93.0),
                                            ("dark", 3, 95.0),
                                            ("light", 2, 93.0)):
            view._selected_recipe = {"id": recipe_id, "revision": revision,
                                     "target_temperature_c": target}
            view._apply_selected_target()
            pending = view._target_apply_pending
            self.assertIsNotNone(pending)
            self.assertTrue(service.process_pending())
            view.step()
            self.assertIsNone(view._target_apply_pending)
            self.assertEqual(service.current()["settings"][
                "target_temperature_c"], target)
        self.assertEqual(len(set(request_ids)), 3,
                         "A→B→A uses three distinct service request IDs")

        service.storage.fail = "known"
        view._selected_recipe = {"id": "failed", "revision": 1,
                                 "target_temperature_c": 92.0}
        view._apply_selected_target()
        self.assertTrue(service.process_pending())
        view.step()
        self.assertEqual(view.snapshot()["target_apply_error"],
                         "storage_write_failed")

    def test_recipe_target_uses_real_temperature_service_job_and_unique_transitions(self):
        service, _clock, _native, _control = make_service()
        view = TaskView(service, self.transport, "runtime-a")
        view.step()
        transitions = (("light", 2, 93.0), ("dark", 3, 95.0),
                       ("light", 2, 93.0))
        request_ids = []
        for recipe_id, revision, target in transitions:
            view._selected_recipe = {"id": recipe_id, "revision": revision,
                                     "target_temperature_c": target}
            view._apply_selected_target()
            pending = view._target_apply_pending
            self.assertIsNotNone(pending)
            request_ids.append(service._requests[-1]["request_id"])
            self.assertTrue(service.process_pending())
            view.step()
            self.assertEqual(service.current()["settings"][
                "target_temperature_c"], target)
            self.assertIsNone(view._target_apply_pending)
        self.assertEqual(len(set(request_ids)), 3,
                         "A→B→A transitions cannot replay a stale completed receipt")

        service.storage.fail = "known"
        view._selected_recipe = {"id": "failed", "revision": 1,
                                 "target_temperature_c": 92.0}
        view._apply_selected_target()
        self.assertTrue(service.process_pending())
        view.step()
        self.assertEqual(view.snapshot()["target_apply_error"],
                         "storage_write_failed")


if __name__ == "__main__":
    unittest.main()
