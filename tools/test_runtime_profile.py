"""Focused witnesses for bounded task profiling and UART timing metrics."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source

from firmware.native_transport import NativeTransport, _runtime_profile_sample
from firmware.workspace import Workspace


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

    def test_profile_role_is_registered_at_each_long_lived_worker_entry(self):
        # DisplayUIRuntime starts the native display owner; it has no Python
        # worker entry that needs a role registration here.
        workers = (
            (ROOT / "firmware/brew_temperature_worker.py", "_storage_worker",
             "brew_storage"),
            (ROOT / "firmware/workspace.py", "_worker_main", "workspace"),
            (ROOT / "firmware/main.py", "_control_worker_main", "control"),
        )
        for path, method, role in workers:
            source = path.read_text(encoding="utf-8")
            start = source.index("def %s(" % method)
            following = source.find("\n    def ", start + 1)
            body = source[start:] if following < 0 else source[start:following]
            self.assertIn('register_profile_role("%s")' % role, body)


class RuntimeProfileBuildIntegrationTests(unittest.TestCase):
    def test_main_build_enables_counter_and_applies_pinned_kernel_patch(self):
        config_patch = (NATIVE / "sdkconfig-coffee-ota.patch").read_text(
            encoding="utf-8")
        for setting in (
                "CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y",
                "CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER=y",
                "CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U64=y"):
            self.assertIn("+" + setting, config_patch)

        build_script = (ROOT / "tools/build-firmware.sh").read_text(
            encoding="utf-8")
        self.assertIn("freertos-cpu-profile.patch", build_script)
        self.assertIn('git -C "$IDF_PATH" apply --unidiff-zero --check "$freertos_profile_patch"',
                      build_script)

        kernel_patch = (NATIVE / "freertos-cpu-profile.patch").read_text(
            encoding="utf-8")
        self.assertIn("TaskCpuStatus_t", kernel_patch)
        self.assertIn("TaskHandle_t xHandle;", kernel_patch)
        self.assertIn("pxCpuStatus->xHandle = pxTaskInfo->xHandle", kernel_patch)
        self.assertIn("pdFALSE", kernel_patch)
        self.assertIn("eReady, pdTRUE", kernel_patch)
        self.assertIn("uxArraySize >= uxCurrentNumberOfTasks", kernel_patch)
        self.assertIn("xTasksWaitingTermination", kernel_patch)
        self.assertIn("pxCurrentTCBs", kernel_patch)
        uart = read_native_source((NATIVE / "coffee_uart.c"))
        self.assertIn("dict_store(task, MP_QSTR_handle", uart)
        for field in ("psram_heap_free_bytes", "psram_heap_min_free_bytes",
                      "psram_heap_largest_free_block"):
            self.assertIn("MP_QSTR_" + field, uart)
        data_start = uart.index("static mp_obj_t coffee_uart_data_status(void)")
        data_end = uart.index("static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_data_status_obj",
                               data_start)
        self.assertNotIn("psram_caps", uart[data_start:data_end])
        resource_start = uart.index(
            "static mp_obj_t coffee_uart_resource_heap_snapshot(void)")
        resource_end = uart.index(
            "static MP_DEFINE_CONST_FUN_OBJ_0(coffee_uart_resource_heap_snapshot_obj",
            resource_start)
        self.assertIn("heap_caps_get_free_size(psram_caps)",
                      uart[resource_start:resource_end])
        status_start = uart.index("static mp_obj_t coffee_uart_status_dict(")
        status_end = uart.index("\nstatic mp_obj_t coffee_uart_status(", status_start)
        status = uart[status_start:status_end]
        self.assertIn(
            "dict_store(result, MP_QSTR_runtime_profile_available, mp_const_true);",
            status)
        self.assertIn(
            "dict_store(result, MP_QSTR_runtime_profile_available, mp_const_false);",
            status)

    def test_uart_histogram_reuses_capture_schema_three_timestamps(self):
        uart = read_native_source((NATIVE / "coffee_uart.c"))
        capture = (NATIVE / "transport_core.c").read_text(encoding="utf-8")
        self.assertIn("COFFEE_CAPTURE_SCHEMA_REVISION 3", uart)
        self.assertIn("coffee_rx_to_tx_histogram_record", uart)
        self.assertIn('"rx_read_us"', capture)
        self.assertIn('"tx_fifo_enqueued_us"', capture)

    def test_kernel_patch_applies_to_pinned_sdk_without_mutating_it(self):
        idf = Path(os.environ.get(
            "COFFEE_IDF_SOURCE",
            "/private/tmp/coffee-display-lifecycle-dependencies-20261018/esp-idf"))
        if not (idf / "components/freertos/FreeRTOS-Kernel/tasks.c").is_file():
            self.skipTest("pinned ESP-IDF checkout is not available")
        patch = str(NATIVE / "freertos-cpu-profile.patch")
        apply_check = subprocess.run(
            ["git", "-C", str(idf), "apply", "--unidiff-zero",
             "--check", patch],
            text=True, capture_output=True)
        if apply_check.returncode == 0:
            return
        reverse_check = subprocess.run(
            ["git", "-C", str(idf), "apply", "--unidiff-zero",
             "--reverse", "--check", patch],
            text=True, capture_output=True)
        self.assertEqual(reverse_check.returncode, 0,
                         apply_check.stdout + apply_check.stderr +
                         reverse_check.stdout + reverse_check.stderr)

    def test_uiflow_task_info_patch_preserves_64_bit_values(self):
        uiflow = Path(os.environ.get(
            "COFFEE_UIFLOW_SOURCE",
            "/private/tmp/coffee-display-lifecycle-dependencies-20261018/uiflow"))
        required_sources = (
            uiflow / "m5stack/modesp32.c",
            uiflow / "micropython/py/obj.h",
            uiflow / "micropython/ports/esp32/mpconfigport.h",
        )
        if not all(path.is_file() for path in required_sources):
            self.skipTest("pinned UIFlow source is not available")

        expected_blob = "4dc6a2c1a0a8a5dd7cc257bd60c747b81b1ec6bb"
        blob = subprocess.run(
            ["git", "-C", str(uiflow), "rev-parse", "HEAD:m5stack/modesp32.c"],
            text=True, capture_output=True)
        self.assertEqual(blob.returncode, 0, blob.stdout + blob.stderr)
        self.assertEqual(blob.stdout.strip(), expected_blob)
        source = subprocess.run(
            ["git", "-C", str(uiflow), "show", "HEAD:m5stack/modesp32.c"],
            capture_output=True)
        self.assertEqual(source.returncode, 0, source.stderr.decode("utf-8", "replace"))
        baseline = source.stdout.decode("utf-8")
        self.assertIn("uint32_t total_time;", baseline)
        self.assertIn("mp_obj_new_int_from_uint(task_array[i].ulRunTimeCounter)",
                      baseline)
        self.assertIn("MP_OBJ_NEW_SMALL_INT(total_time)", baseline)

        patch = NATIVE / "uiflow-runtime-stats-u64.patch"
        patch_text = patch.read_text(encoding="utf-8")
        self.assertIn("a/m5stack/modesp32.c", patch_text)
        self.assertNotIn("micropython/ports/esp32/modesp32.c", patch_text)
        build_script = (ROOT / "tools/build-firmware.sh").read_text(
            encoding="utf-8")
        self.assertIn("uiflow-runtime-stats-u64.patch", build_script)
        self.assertIn(expected_blob, build_script)
        self.assertIn(
            'uiflow_task_info_path="$workspace/uiflow/m5stack/modesp32.c"',
            build_script)

        with tempfile.TemporaryDirectory(prefix="coffee-uiflow-task-info-",
                                         dir="/private/tmp") as temporary:
            temp_root = Path(temporary)
            target = temp_root / "m5stack/modesp32.c"
            target.parent.mkdir()
            target.write_bytes(source.stdout)
            initialized = subprocess.run(
                ["git", "-C", str(temp_root), "init", "--quiet"],
                text=True, capture_output=True)
            self.assertEqual(initialized.returncode, 0,
                             initialized.stdout + initialized.stderr)
            added = subprocess.run(
                ["git", "-C", str(temp_root), "add", "m5stack/modesp32.c"],
                text=True, capture_output=True)
            self.assertEqual(added.returncode, 0, added.stdout + added.stderr)
            applied = subprocess.run(
                ["git", "-C", str(temp_root), "apply", "--unidiff-zero",
                 "--check", str(patch)], text=True, capture_output=True)
            self.assertEqual(applied.returncode, 0,
                             applied.stdout + applied.stderr)
            changed = subprocess.run(
                ["git", "-C", str(temp_root), "apply", "--unidiff-zero",
                 str(patch)], text=True, capture_output=True)
            self.assertEqual(changed.returncode, 0,
                             changed.stdout + changed.stderr)

            updated = target.read_text(encoding="utf-8")
            start = updated.index("static mp_obj_t esp32_idf_task_info(void)")
            end = updated.index(
                "static MP_DEFINE_CONST_FUN_OBJ_0(esp32_idf_task_info_obj,", start)
            function = updated[start:end]
            self.assertIn("configRUN_TIME_COUNTER_TYPE total_time;", function)
            self.assertIn("uxTaskGetSystemState(task_array, task_count_max, &total_time)",
                          function)
            self.assertIn(
                "mp_obj_new_int_from_ull((unsigned long long)task_array[i].ulRunTimeCounter)",
                function)
            self.assertIn(
                "mp_obj_new_int_from_ull((unsigned long long)total_time)",
                function)
            self.assertNotIn("uint32_t total_time;", function)
            self.assertNotIn(
                "mp_obj_new_int_from_uint(task_array[i].ulRunTimeCounter)",
                function)
            self.assertNotIn("MP_OBJ_NEW_SMALL_INT(total_time)", function)
            self.assertIn("mp_obj_new_int_from_ull", (uiflow / "micropython/py/obj.h")
                          .read_text(encoding="utf-8"))
            self.assertIn("MICROPY_LONGINT_IMPL_MPZ",
                          (uiflow / "micropython/ports/esp32/mpconfigport.h")
                          .read_text(encoding="utf-8"))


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
    assert(hist.incomplete == 2);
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
                                         dir="/private/tmp") as temporary:
            temp = Path(temporary)
            source = temp / "histogram.c"
            executable = temp / "histogram"
            source.write_text(harness, encoding="utf-8")
            built = subprocess.run([
                compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), str(source),
                str(NATIVE / "coffee_profile_metrics.c"), "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=ROOT, text=True,
                                    capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
