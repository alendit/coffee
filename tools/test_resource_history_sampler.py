"""Production sampler cadence, task-role/HWM joins, and row schema witnesses."""
import ast
import json
from pathlib import Path
from types import SimpleNamespace
import unittest

from firmware import resource_history as resource_history_module
from firmware.resource_history import ResourceHistorySampler, task_resource_snapshot


class ResourceHistorySamplerTests(unittest.TestCase):
    def test_normal_main_sampler_tick_does_not_read_resource_metrics(self):
        sampler = ResourceHistorySampler()
        ble = {"state": "disabled", "connected": False,
               "start_requested": False}
        sampler.admitted(1000, "boot", ble)

        class Transport:
            def __init__(self):
                self.status_calls = 0
                self.heap_calls = 0

            def data_status(self):
                self.status_calls += 1
                return {"storage_state": "ready", "resource_history_state": 1}

            def resource_heap_snapshot(self):
                self.heap_calls += 1
                return {"psram_heap_available": True}

        transport = Transport()
        main_path = Path(__file__).resolve().parents[1] / "firmware" / "main.py"
        tree = ast.parse(main_path.read_text(encoding="utf-8"))
        function = next(node for node in tree.body
                        if isinstance(node, ast.FunctionDef) and
                        node.name == "_maybe_record_resource_history")
        namespace = {
            "_RESOURCE_HISTORY_SAMPLER": sampler,
            "_RESOURCE_HISTORY_STORAGE_READY": True,
            "_RESOURCE_HISTORY_DISABLED": False,
            "_TRANSPORT": transport,
            "time": SimpleNamespace(ticks_ms=lambda: 1100),
        }
        module = ast.fix_missing_locations(ast.Module(body=[function], type_ignores=[]))
        exec(compile(module, str(main_path), "exec"), namespace)
        namespace["_maybe_record_resource_history"]({}, ble)
        self.assertEqual(transport.status_calls, 0)
        self.assertEqual(transport.heap_calls, 0)

    def test_storage_probe_boot_period_and_ble_transition_coalescing(self):
        sampler = ResourceHistorySampler()
        disabled = {"state": "disabled", "connected": False,
                    "start_requested": False}
        self.assertEqual(sampler.due(0, False, disabled), "storage_probe")
        sampler.attempted(0, "storage_probe")
        self.assertIsNone(sampler.due(999, False, disabled))
        self.assertEqual(sampler.due(1000, False, disabled), "storage_probe")

        self.assertEqual(sampler.due(1000, True, disabled), "boot")
        sampler.attempted(1000, "boot")
        self.assertIsNone(sampler.due(1001, True, disabled))
        self.assertEqual(sampler.due(6000, True, disabled), "boot")
        sampler.attempted(6000, "boot")
        sampler.admitted(6000, "boot", disabled)
        self.assertIsNone(sampler.due(6001, True, disabled))
        self.assertEqual(sampler.due(306000, True, disabled), "periodic")
        sampler.admitted(306000, "periodic", disabled)

        initializing = {"state": "initializing", "connected": False,
                        "start_requested": True}
        self.assertIsNone(sampler.due(306001, True, initializing))
        ready = {"state": "ready", "connected": False,
                 "start_requested": True}
        self.assertEqual(sampler.due(311000, True, ready),
                         "ble_initialization")
        sampler.admitted(311000, "ble_initialization", ready)

        reconnecting = {"state": "reconnecting", "connected": False,
                        "start_requested": True}
        self.assertIsNone(sampler.due(312000, True, reconnecting))
        # The newest transition is coalesced and emitted only after the bound.
        self.assertEqual(sampler.due(341000, True, reconnecting),
                         "ble_transition")
        sampler.admitted(341000, "ble_transition", reconnecting)
        connected = {"state": "connected", "connected": True,
                     "start_requested": True}
        self.assertIsNone(sampler.due(342000, True, connected))
        # Returning to the recorded state cancels an unlogged transient.
        self.assertIsNone(sampler.due(371000, True, reconnecting))

    def test_task_roles_join_stack_bytes_by_handle_and_keep_unknowns_null(self):
        profile = {
            "ok": True, "counter_valid": False,
            "sampled_at_us": 123456, "task_list_generation": 9,
            "counter_bits": 64, "counter_hz": 1000000, "core_count": 2,
            "tasks": [
                {"id": 41, "handle": 0x1001, "role": "control",
                 "runtime_us": 900},
                {"id": 42, "handle": 0x1002, "role": "workspace",
                 "runtime_us": 800},
                {"id": 43, "handle": 0x1003, "role": None,
                 "name": "coffee_storage",
                 "runtime_us": 700},
            ],
        }
        task_info = (5000, [
            (0x1001, "mp_thread", 0, 2, 1200, 6840, 1),
            (0x1002, "mp_thread", 0, 1, 900, 3120, 0),
        ])
        result = task_resource_snapshot(profile, task_info)
        self.assertTrue(result["available"])
        self.assertFalse(result["counter_valid"])
        self.assertEqual(result["sampled_at_us"], 123456)
        self.assertEqual(result["roles"]["control"], {
            "task_id": 41, "runtime_us": 900,
            "stack_high_water_bytes": 6840})
        self.assertEqual(result["roles"]["workspace"]["stack_high_water_bytes"],
                         3120)
        self.assertEqual(result["roles"]["storage"], {
            "task_id": 43, "runtime_us": 700,
            "stack_high_water_bytes": None})
        self.assertEqual(result["roles"]["display_ui"], {
            "task_id": None, "runtime_us": None,
            "stack_high_water_bytes": None})

    def test_profile_failure_marks_role_metrics_unknown(self):
        result = task_resource_snapshot(
            {"ok": False, "busy": True, "error": "busy"}, None)
        self.assertFalse(result["available"])
        self.assertEqual(result["error"], "busy")
        self.assertTrue(all(row["stack_high_water_bytes"] is None
                            for row in result["roles"].values()))

    def test_resource_sampler_row_schema_producer_and_max_bound(self):
        sampler = ResourceHistorySampler()
        profiles = {"profile": {
            "ok": True, "counter_valid": True,
            "sampled_at_us": 999000, "task_list_generation": 12,
            "task_list_generation_bits": 32, "task_id_bits": 32,
            "counter_bits": 64, "counter_hz": 1000000, "core_count": 2,
            "tasks": [
                {"id": 20, "handle": 0x1001, "role": "control",
                 "name": "mp_thread", "runtime_us": 100000},
                {"id": 21, "handle": 0x1002, "role": "workspace",
                 "name": "mp_thread", "runtime_us": 100001},
                {"id": 22, "handle": 0x1003, "role": "display_ui",
                 "name": "mp_thread", "runtime_us": 100002},
                {"id": 23, "handle": 0x1004, "role": None,
                 "name": "coffee_storage", "runtime_us": 100003},
            ]}}
        task_rows = [(0x1001, "mp_thread", 0, 2, 1, 5000, 1),
                     (0x1002, "mp_thread", 0, 1, 1, 4900, 0),
                     (0x1003, "mp_thread", 0, 1, 1, 4800, 0),
                     (0x1004, "coffee_storage", 0, 4, 1, 4700, 0)]
        network = {"connected": True, "rssi": -63}
        control = {"last_step_us": 240, "max_step_us": 900,
                   "overruns": 2, "cycle_gap_max_us": 3000}
        psram = {"psram_heap_available": True,
                 "psram_heap_free_bytes": 8000000,
                 "psram_heap_min_free_bytes": 7800000,
                 "psram_heap_largest_free_block": 4000000}
        old_gc = resource_history_module.gc
        resource_history_module.gc = SimpleNamespace(
            mem_free=lambda: 45000, mem_alloc=lambda: 15000)
        tick = [1000]

        def monotonic_us():
            tick[0] += 100
            return tick[0]

        sampler.configure(
            {"runtime_id": "device-runtime", "boot_id": "b" * 32,
             "firmware_version": "20261025090000", "release_id": "a" * 64,
             "profile_revision": "c" * 64, "control_stack_bytes": 10240},
            network_provider=lambda: network,
            control_provider=lambda: control,
            task_profile_provider=lambda: profiles["profile"],
            task_info_provider=lambda: (5000, task_rows),
            heap_provider=lambda: psram,
            wall_time_provider=lambda: 1800000000,
            monotonic_us_provider=monotonic_us)
        diagnostics = {
            "display_sampled_at_us": 999000,
            "internal_heap_free_bytes": 30000,
            "internal_heap_min_free_bytes": 25000,
            "internal_heap_largest_free_block": 20000,
            "resource_history_state": 1,
            "resource_history_queue_depth": 0,
            "resource_history_queue_high_water": 1,
            "resource_history_dropped": 0,
            "resource_history_errors": 0,
            "resource_history_rows": 5,
            "resource_history_last_write_us": 2000,
            "resource_history_max_write_us": 4000,
        }
        try:
            line = sampler.build_line(
                diagnostics, {"timer_state": "ready"},
                {"state": "connected", "connected": True,
                 "start_requested": True, "stage": "notifications"},
                "ble_initialization", machine_on=False)
            row = json.loads(line)
            self.assertLessEqual(len(line.encode("utf-8")), 2048)
            self.assertEqual(row["schema"], "coffee-resource-v1")
            self.assertEqual(row["runtime_id"], "device-runtime")
            self.assertEqual(row["boot_id"], "b" * 32)
            self.assertEqual(row["sample"]["uptime_us"], 999000)
            self.assertTrue(row["sample"]["utc_valid"])
            self.assertEqual(row["heap"]["internal_min_free_bytes"], 25000)
            self.assertEqual(row["heap"]["psram_largest_free_block"], 4000000)
            self.assertEqual(row["heap"]["micropython_gc_free_bytes"], 45000)
            self.assertEqual(row["control"]["configured_stack_bytes"], 10240)
            self.assertEqual(row["tasks"]["roles"]["control"][
                "stack_high_water_bytes"], 5000)
            self.assertEqual(row["tasks"]["roles"]["storage"][
                "task_id"], 23)
            self.assertEqual(row["logging"]["max_write_us"], 4000)
            self.assertEqual(row["workload"]["wifi"]["rssi"], -63)
            self.assertEqual(row["producer"]["collector_only_us"], 100)
            self.assertIsNone(row["producer"]["previous_admission_us"])

            sampler.finish_producer(1200)
            next_line = sampler.build_line(
                diagnostics, {"timer_state": "ready"},
                {"state": "connected", "connected": True}, "periodic",
                machine_on=False)
            producer = json.loads(next_line)["producer"]
            self.assertEqual(producer["previous_admission_us"], 1200)
            self.assertEqual(producer["max_admission_us"], 1200)

            # Exercise the bound with full-width counters, heap values, IDs,
            # and stack marks; no resource fields may be silently truncated.
            max_u32 = 0xffffffff
            max_u64 = 0xffffffffffffffff
            max_diagnostics = dict(diagnostics)
            max_diagnostics.update({
                "display_sampled_at_us": max_u64,
                "internal_heap_free_bytes": max_u32,
                "internal_heap_min_free_bytes": max_u32,
                "internal_heap_largest_free_block": max_u32,
                "psram_heap_free_bytes": max_u32,
                "psram_heap_min_free_bytes": max_u32,
                "psram_heap_largest_free_block": max_u32,
                "resource_history_queue_high_water": max_u32,
                "resource_history_dropped": max_u32,
                "resource_history_errors": max_u32,
                "resource_history_rows": max_u32,
                "resource_history_last_write_us": max_u64,
                "resource_history_max_write_us": max_u64,
            })
            psram.update({"psram_heap_free_bytes": max_u32,
                          "psram_heap_min_free_bytes": max_u32,
                          "psram_heap_largest_free_block": max_u32})
            sampler.configure(
                {"runtime_id": "r" * 23, "boot_id": "c" * 32,
                 "firmware_version": "20261025090000", "release_id": "a" * 64,
                 "profile_revision": "b" * 64, "control_stack_bytes": 10240},
                network_provider=lambda: {"connected": True, "rssi": -127},
                control_provider=lambda: {
                    "last_step_us": max_u32, "max_step_us": max_u32,
                    "overruns": max_u32, "cycle_gap_max_us": max_u32},
                task_profile_provider=lambda: {
                    "ok": True, "counter_valid": True,
                    "sampled_at_us": max_u64, "task_list_generation": max_u32,
                    "task_list_generation_bits": 32, "task_id_bits": 32,
                    "counter_bits": 64, "counter_hz": max_u32, "core_count": 2,
                    "tasks": [{"id": max_u32, "handle": max_u32,
                               "role": role, "name": "max-task-name",
                               "runtime_us": max_u64}
                              for role in ("control", "workspace", "display_ui")] +
                             [{"id": max_u32, "handle": max_u32, "role": None,
                               "name": "coffee_storage", "runtime_us": max_u64}]},
                task_info_provider=lambda: (max_u64, [
                    (max_u32, "max-task-name", 0, 1, max_u64, 0xffff, 1)] * 3 +
                    [(max_u32, "coffee_storage", 0, 4, max_u64, 0xffff, 0)]),
                heap_provider=lambda: psram,
                wall_time_provider=lambda: 1800000000,
                monotonic_us_provider=monotonic_us)
            sampler._samples_admitted = max_u32 - 1
            sampler.finish_producer(max_u64)
            max_line = sampler.build_line(
                max_diagnostics, {"timer_state": "last-shot"},
                {"state": "reconnecting", "connected": False,
                 "start_requested": True, "stage": "characteristic_discovery"},
                "periodic", machine_on=True)
            self.assertLessEqual(len(max_line.encode("utf-8")), 2048)
            self.assertGreater(len(max_line.encode("utf-8")),
                               len(line.encode("utf-8")))
        finally:
            resource_history_module.gc = old_gc


if __name__ == "__main__":
    unittest.main()
