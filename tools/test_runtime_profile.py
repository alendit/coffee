"""Focused witnesses for bounded task profiling and UART timing metrics."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from firmware.native_transport import NativeTransport, _runtime_profile_sample
from firmware.workspace import Workspace
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"


def raw_snapshot(runtime_id, sampled_at_us, generation, tasks,
                 counter_valid=True):
    return {
        "ok": True,
        "busy": False,
        "runtime_id": runtime_id,
        "sampled_at_us": sampled_at_us,
        "task_list_generation": generation,
        "task_list_generation_bits": 32,
        "task_id_bits": 32,
        "counter_bits": 64,
        "counter_hz": 1000000,
        "core_count": 2,
        "counter_valid": counter_valid,
        "capacity": 64,
        "task_count": len(tasks),
        "snapshot_us": 50,
        "native_total_us": 75,
        "tasks": tasks,
    }


def task(task_id, name, runtime_us, role=None, state="ready"):
    return {"id": task_id, "name": name, "runtime_us": runtime_us,
            "role": role, "state": state, "priority": 1, "core": None}


class RuntimeProfileSamplerTests(unittest.TestCase):
    def test_resource_snapshot_does_not_advance_health_profile_baseline(self):
        raw = raw_snapshot("boot-a", 2000, 4, [
            task(1, "control", 200, "control")])
        raw["tasks"][0]["handle"] = 0x3fce1000

        class Driver:
            def profile_snapshot(self):
                return raw

        native = NativeTransport({}, "profile", "boot-a", Driver())
        baseline = raw_snapshot("boot-a", 1000, 3,
                                [task(1, "control", 100, "control")])
        native._profile_previous = baseline
        self.assertEqual(native.resource_task_snapshot(), raw)
        self.assertIs(native._profile_previous, baseline)

    def test_idle_tasks_are_included_and_share_uses_two_core_capacity(self):
        baseline = raw_snapshot("boot-a", 1000000, 9, [
            task(1, "IDLE0", 1000), task(2, "IDLE1", 2000),
            task(3, "mp_thread", 3000, "brew_storage"),
            task(4, "wifi", 4000),
        ])
        first, previous = _runtime_profile_sample(baseline, None)
        self.assertTrue(first["baseline_only"])
        self.assertEqual([row["name"] for row in first["tasks"][:2]],
                         ["IDLE0", "IDLE1"])

        current = raw_snapshot("boot-a", 2000000, 9, [
            task(1, "IDLE0", 501000), task(2, "IDLE1", 502000),
            task(3, "mp_thread", 603000, "brew_storage"),
            task(4, "wifi", 404000),
        ])
        sample, _ = _runtime_profile_sample(current, previous)
        self.assertTrue(sample["complete"])
        self.assertEqual(sample["interval_us"], 1000000)
        self.assertEqual(sample["tasks"][2]["role"], "brew_storage")
        self.assertAlmostEqual(
            sum(row["cpu_share_percent"] for row in sample["tasks"]),
            100.0, places=6)
        self.assertEqual(sample["isr_accounting"],
                         "charged_to_interrupted_task")

    def test_task_lifecycle_diff_and_transient_churn_invalidate_interval(self):
        previous_raw = raw_snapshot("boot-a", 1000, 10, [
            task(1, "IDLE0", 100), task(2, "worker", 200),
        ])
        _baseline, previous = _runtime_profile_sample(previous_raw, None)
        changed = raw_snapshot("boot-a", 1001000, 12, [
            task(1, "IDLE0", 500100), task(3, "new", 200),
        ])
        result, _ = _runtime_profile_sample(changed, previous)
        self.assertFalse(result["complete"])
        self.assertEqual(result["created_ids"], [3])
        self.assertEqual(result["deleted_ids"], [2])
        self.assertTrue(result["tasks"][0]["delta_valid"])

        transient = raw_snapshot("boot-a", 2001000, 14, [
            task(1, "IDLE0", 900100), task(3, "new", 500200),
        ])
        result, _ = _runtime_profile_sample(transient, changed)
        self.assertFalse(result["complete"])
        self.assertTrue(result["transient_task_churn"])
        self.assertEqual(result["created_ids"], [])
        self.assertEqual(result["deleted_ids"], [])

    def test_boot_time_and_counter_discontinuities_rebaseline(self):
        previous, _ = _runtime_profile_sample(
            raw_snapshot("boot-a", 1000, 1, [task(1, "IDLE0", 100)]), None)
        rebooted, _ = _runtime_profile_sample(
            raw_snapshot("boot-b", 500, 1, [task(1, "IDLE0", 20)]), previous)
        self.assertTrue(rebooted["baseline_only"])
        self.assertTrue(rebooted["reset_detected"])
        self.assertEqual(rebooted["reset_reason"], "runtime_id_changed")

        wrapped, _ = _runtime_profile_sample(
            raw_snapshot("boot-b", 400, 1, [task(1, "IDLE0", 10)]), rebooted)
        self.assertTrue(wrapped["baseline_only"])
        self.assertTrue(wrapped["reset_detected"])
        self.assertEqual(wrapped["reset_reason"], "timebase_decreased")

        previous, _ = _runtime_profile_sample(
            raw_snapshot("boot-c", 1000, 0xfffffffe,
                         [task(1, "IDLE0", 100)]), None)
        generation_wrap, _ = _runtime_profile_sample(
            raw_snapshot("boot-c", 2000, 1, [task(1, "IDLE0", 200)]),
            previous)
        self.assertTrue(generation_wrap["baseline_only"])
        self.assertTrue(generation_wrap["task_generation_wrapped"])
        self.assertTrue(generation_wrap["task_identity_ambiguous"])

    def test_invalid_previous_counter_sample_is_not_used_as_delta_baseline(self):
        _first, previous = _runtime_profile_sample(
            raw_snapshot("boot-a", 1000, 1, [task(1, "worker", 100)],
                         counter_valid=False), None)
        result, baseline = _runtime_profile_sample(
            raw_snapshot("boot-a", 2000, 1, [task(1, "worker", 200)]),
            previous)
        self.assertTrue(result["baseline_only"])
        self.assertEqual(result["baseline_reason"],
                         "previous_counter_discontinuity")
        self.assertIsNone(result["tasks"][0]["delta_us"])
        recovered, _ = _runtime_profile_sample(
            raw_snapshot("boot-a", 3000, 1, [task(1, "worker", 400)]),
            baseline)
        self.assertTrue(recovered["tasks"][0]["delta_valid"])
        self.assertEqual(recovered["tasks"][0]["delta_us"], 200)

    def test_per_task_counter_wrap_marks_only_ambiguous_interval(self):
        previous, _ = _runtime_profile_sample(
            raw_snapshot("boot-a", 1000, 3, [
                task(1, "IDLE0", 500), task(2, "IDLE1", 600),
            ]), None)
        current = raw_snapshot("boot-a", 2000, 3, [
            task(1, "IDLE0", 20), task(2, "IDLE1", 800),
        ])
        result, _ = _runtime_profile_sample(current, previous)
        self.assertFalse(result["complete"])
        self.assertTrue(result["counter_wrap_detected"])
        self.assertEqual(result["counter_wrap_ids"], [1])
        self.assertFalse(result["tasks"][0]["delta_valid"])
        self.assertTrue(result["tasks"][1]["delta_valid"])

    def test_native_busy_and_capacity_errors_do_not_reuse_old_interval(self):
        class Driver:
            def __init__(self):
                self.rows = []

            def profile_snapshot(self):
                return self.rows.pop(0)

        driver = Driver()
        driver.rows = [
            raw_snapshot("boot-a", 1000, 1, [task(1, "IDLE0", 10)]),
            {"ok": False, "busy": True},
            {"ok": False, "error": "capacity_exceeded",
             "required_task_count": 65, "capacity": 64},
            raw_snapshot("boot-a", 3000, 1, [task(1, "IDLE0", 30)]),
        ]
        native = NativeTransport({}, "profile", "boot-a", driver)
        self.assertTrue(native.runtime_profile_snapshot()["baseline_only"])
        self.assertTrue(native.runtime_profile_snapshot()["busy"])
        self.assertEqual(native.runtime_profile_snapshot()["error"],
                         "capacity_exceeded")
        after_overflow = native.runtime_profile_snapshot()
        self.assertTrue(after_overflow["baseline_only"])
        self.assertEqual(after_overflow["interval_us"], 0)

    def test_health_area_discovers_profile_without_polling_it_in_snapshot(self):
        class Native:
            def __init__(self):
                self.profile_calls = 0

            def __getattr__(self, _name):
                return lambda *args, **kwargs: None

            def runtime_profile_snapshot(self):
                self.profile_calls += 1
                return {"ok": True}

            def status(self):
                return {"state": "running"}

            def data_status(self):
                return {"running": True}

        workspace = Workspace.__new__(Workspace)
        workspace.workspace_id = "controller"
        workspace.runtime_id = "boot-a"
        workspace.native = Native()
        workspace.state_provider = lambda: {"network": {}}
        workspace.profile = {"interfaces": {}}
        workspace.profile_revision = "a" * 64
        workspace.display_ui = None
        workspace.control_service = None
        workspace.machine_data = None
        workspace.brew_temperature = None
        workspace.brew_temperature_ui = None
        workspace.status = lambda: {"state": "ready"}
        framework = workspace._build_framework()
        health_area = framework.area("health")
        health = health_area.describe()
        operation_names = [item["name"] for item in health["operations"]]
        self.assertIn("runtime_profile", operation_names)
        self.assertIn("workspace.area('health').runtime_profile()",
                      health["examples"])
        self.assertEqual(health_area.runtime_profile(), {"ok": True})
        self.assertEqual(workspace.native.profile_calls, 1)
        workspace.health_snapshot()
        self.assertEqual(workspace.native.profile_calls, 1)


class NativeProfileRoleTests(unittest.TestCase):
    def test_status_reports_runtime_accounting_availability(self):
        class Driver:
            def __init__(self, available):
                self.available = available

            def status(self):
                return {"runtime_profile_available": self.available}

            def profile_snapshot(self):
                return {"ok": False, "error": "runtime_stats_disabled"}

        self.assertFalse(NativeTransport(
            {}, "profile", "boot-a", Driver(False)).status()[
                "runtime_profile_available"])
        self.assertTrue(NativeTransport(
            {}, "profile", "boot-a", Driver(True)).status()[
                "runtime_profile_available"])

    def test_transport_wrapper_forwards_worker_labels(self):
        class Driver:
            def __init__(self):
                self.roles = []

            def profile_role(self, role):
                self.roles.append(role)

        driver = Driver()
        native = NativeTransport({}, "profile", "boot-a", driver)
        for role in ("brew_storage", "display_ui", "workspace", "control"):
            self.assertTrue(native.profile_role(role))
        self.assertEqual(driver.roles,
                         ["brew_storage", "display_ui", "workspace", "control"])


class RuntimeProfileBuildIntegrationTests(unittest.TestCase):
    def test_built_kernel_has_wide_microsecond_task_accounting(self):
        if not os.environ.get("COFFEE_DIAG_BUILD_PATH"):
            self.skipTest("requires the firmware build configuration")
        build = Path(os.environ["COFFEE_DIAG_BUILD_PATH"])
        config = json.loads((build / "config/sdkconfig.json").read_text())
        for key in ("FREERTOS_USE_TRACE_FACILITY", "FREERTOS_GENERATE_RUN_TIME_STATS",
                    "FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER", "FREERTOS_RUN_TIME_COUNTER_TYPE_U64"):
            self.assertTrue(config[key], key)
        subprocess.run(["git", "apply", "--unidiff-zero", "--reverse", "--check",
                        str(NATIVE / "freertos-cpu-profile.patch")],
                       cwd=os.environ["COFFEE_IDF_SOURCE"], check=True)

    @unittest.skipUnless(os.environ.get("MICROPYTHON_SOURCE"), "requires MicroPython")
    def test_task_info_preserves_64_bit_values(self):
        binding_path = Path(os.environ["MICROPYTHON_SOURCE"]) / "ports/esp32/modesp32.c"

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = binding_path.read_text()
            start = source.index("static mp_obj_t esp32_idf_task_info(")
            end = source.index("\n}", start) + 2
            (root / "task_info.inc").write_text(source[start:end])
            binary = root / "task-info"
            subprocess.run(["cc", "-std=c99", "-Werror=incompatible-pointer-types",
                            "-I", str(root), str(ROOT / "tools/fixtures/task_info_counters.c"),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], cwd=root, check=True)


class UartLatencyHistogramTests(unittest.TestCase):
    def test_bounded_bins_incomplete_samples_and_saturation(self):
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        harness = r'''
#include "coffee_profile_metrics.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>

int main(void) {
    coffee_rx_to_tx_histogram_t hist = {};
    coffee_rx_to_tx_histogram_record(&hist, 0, 100, true);
    assert(hist.incomplete == 0);
    for (uint32_t value = 100; value <= 2501; value = value == 100 ? 101 :
            value == 101 ? 250 : value == 250 ? 251 : value == 251 ? 500 :
            value == 500 ? 501 : value == 501 ? 1000 : value == 1000 ? 1001 :
            value == 1001 ? 2500 : value == 2500 ? 2501 : 2502) {
        coffee_rx_to_tx_histogram_record(&hist, 1000, 1000 + value, true);
        if (value == 2501) break;
    }
    assert(hist.buckets[0] == 1);
    assert(hist.buckets[1] == 2);
    assert(hist.buckets[2] == 2);
    assert(hist.buckets[3] == 2);
    assert(hist.buckets[4] == 2);
    assert(hist.buckets[5] == 1);
    assert(hist.max_us == 2501);

    coffee_rx_to_tx_histogram_record(&hist, 2000, 0, false);
    coffee_rx_to_tx_histogram_record(&hist, 3000, 2999, true);
    assert(hist.incomplete == 2 && !hist.saturated);
    coffee_rx_to_tx_histogram_record(&hist, 1, (uint64_t)UINT32_MAX + 2, true);
    assert(hist.max_us == UINT32_MAX && hist.saturated && hist.buckets[5] == 2);
    hist.saturated = 0;
    hist.buckets[0] = UINT32_MAX;
    hist.incomplete = UINT32_MAX;
    coffee_rx_to_tx_histogram_record(&hist, 4000, 4100, true);
    coffee_rx_to_tx_histogram_record(&hist, 5000, 0, false);
    assert(hist.buckets[0] == UINT32_MAX);
    assert(hist.incomplete == UINT32_MAX);
    assert(hist.saturated == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="coffee-profile-metrics-",
                                         dir="/tmp") as temporary:
            temp = Path(temporary)
            source = temp / "histogram.c"
            executable = temp / "histogram"
            source.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(source),
                *rust_link_args(), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
