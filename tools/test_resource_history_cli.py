"""Export receipt and offline comparison tests for resource history."""
import base64
import json
from pathlib import Path
import tempfile
import unittest

from tools import resource_history
from tools.workspace_connection import WorkspaceConnectionError


def sample(runtime_id, uptime, runtime_us, stack_free, connected=False,
           firmware_version="20261025090000", boot_id=None, sequence=1,
           mode="ready", counter_bits=64, generation=7,
           control_task_id=5, omit_control=False):
    roles = {
        "control": {"task_id": control_task_id, "runtime_us": runtime_us,
                    "stack_high_water_bytes": stack_free},
        "workspace": {"task_id": 6, "runtime_us": runtime_us // 2,
                      "stack_high_water_bytes": 3000},
        "display_ui": {"task_id": 7, "runtime_us": 100,
                       "stack_high_water_bytes": 2000},
        "storage": {"task_id": 8, "runtime_us": 200,
                    "stack_high_water_bytes": 2500},
    }
    if omit_control:
        roles.pop("control")
    return {
        "schema": "coffee-resource-v1", "origin": "resource",
        "runtime_id": runtime_id,
        "boot_id": boot_id or "session-" + runtime_id,
        "firmware_version": firmware_version,
        "release_id": "a" * 64, "profile_revision": "b" * 64,
        "sample": {"reason": "periodic", "sequence": sequence,
                   "uptime_us": uptime,
                   "utc_us": 1800000000000000, "utc_valid": True},
        "heap": {"internal_free_bytes": 30000 - runtime_us,
                 "internal_largest_free_block": 20000,
                 "psram_available": True, "psram_free_bytes": 8000000,
                 "psram_largest_free_block": 4000000,
                 "micropython_gc_free_bytes": 50000},
        "control": {"configured_stack_bytes": 16384},
        "tasks": {"available": True, "counter_valid": True,
                   "sampled_at_us": uptime, "counter_bits": counter_bits,
                   "counter_hz": 1000000, "core_count": 2,
                   "task_list_generation": generation,
                   "task_list_generation_bits": 32, "task_id_bits": 32,
                   "roles": roles},
        "workload": {"mode": mode, "machine_on": False,
                     "ble": {"state": "disabled", "connected": connected},
                     "wifi": {"connected": True}},
        "logging": {"last_write_us": 100, "max_write_us": 200},
        "producer": {"collector_only_us": 50,
                     "previous_admission_us": 75,
                     "max_admission_us": 125},
    }


class FakeConnection:
    def __init__(self, files):
        self.files = files
        self.posts = []
        self.jobs = {}
        self.next_job_id = 1

    def request(self, method, path, payload=None):
        if method == "GET" and path == "/v1/logs":
            return {"files": [{"name": name, "size_bytes": len(data)}
                              for name, data in self.files.items()]}
        if method == "POST" and path == "/v1/logs/range":
            self.posts.append(dict(payload))
            data = self.files[payload["filename"]]
            offset = payload["offset"]
            page = data[offset:offset + payload["length"]]
            job_id = self.next_job_id
            self.next_job_id += 1
            self.jobs[job_id] = {
                "kind": "log_range", "filename": payload["filename"],
                "state": "completed", "length": len(page),
                "next_offset": offset + len(page),
                "eof": offset + len(page) >= len(data),
                "data_base64": base64.b64encode(page).decode("ascii"),
            }
            return {"job_id": job_id}
        if method == "GET" and path.startswith("/v1/jobs/"):
            return dict(self.jobs[int(path.rsplit("/", 1)[1])])
        raise AssertionError((method, path, payload))


class ResourceHistoryCliTests(unittest.TestCase):
    def test_fetch_uses_bounded_ranges_and_writes_complete_files(self):
        current = b'{"schema":"coffee-resource-v1"}\n' * 180
        previous = b'{"schema":"coffee-resource-v1","old":true}\n'
        connection = FakeConnection({
            "capture-20261025T000000Z.jsonl": b"ignored capture\n",
            "resource-history.jsonl": current,
            "resource-history-previous.jsonl": previous,
        })
        client = type("Client", (), {"connection": connection,
                                     "hello": {"runtime_id": "boot-a"}})()
        with tempfile.TemporaryDirectory(prefix="coffee-resource-fetch-") as temp:
            result = resource_history.fetch_resource_history(client, temp)
            self.assertEqual(result["runtime_id"], "boot-a")
            self.assertEqual(Path(temp, "resource-history.jsonl").read_bytes(), current)
            self.assertEqual(Path(temp, "resource-history-previous.jsonl").read_bytes(),
                             previous)
        self.assertEqual([item["offset"] for item in connection.posts], [0, 4096, 0])
        self.assertTrue(all(0 < item["length"] <= resource_history.MAX_PAGE_BYTES
                            for item in connection.posts))

    def test_fetch_preserves_the_catalogued_prefix_when_log_appends(self):
        original = b"a" * 5000
        appended = b"b" * 2000

        class GrowingConnection(FakeConnection):
            grew = False

            def request(self, method, path, payload=None):
                if method == "POST" and path == "/v1/logs/range" and not self.grew:
                    self.grew = True
                    self.files["resource-history.jsonl"] += appended
                return super().request(method, path, payload)

        connection = GrowingConnection({"resource-history.jsonl": original})
        client = type("Client", (), {"connection": connection,
                                     "hello": {"runtime_id": "boot-a"}})()
        with tempfile.TemporaryDirectory(prefix="coffee-resource-prefix-") as temp:
            resource_history.fetch_resource_history(client, temp)
            self.assertEqual(Path(temp, "resource-history.jsonl").read_bytes(),
                             original)
        self.assertEqual([item["length"] for item in connection.posts], [4096, 904])

    def test_unknown_range_admission_is_not_replayed(self):
        class UnknownConnection(FakeConnection):
            def request(self, method, path, payload=None):
                if method == "GET" and path == "/v1/logs":
                    return {"files": [{"name": "resource-history.jsonl",
                                       "size_bytes": 10}]}
                if method == "POST" and path == "/v1/logs/range":
                    self.posts.append(dict(payload))
                    raise WorkspaceConnectionError("unknown", "unknown_outcome")
                return super().request(method, path, payload)

        connection = UnknownConnection({})
        client = type("Client", (), {"connection": connection,
                                     "hello": {"runtime_id": "boot-a"}})()
        with tempfile.TemporaryDirectory(prefix="coffee-resource-unknown-") as temp:
            with self.assertRaises(WorkspaceConnectionError):
                resource_history.fetch_resource_history(client, temp)
        self.assertEqual(len(connection.posts), 1)

    def test_inconsistent_range_offsets_are_rejected(self):
        class BadOffsetConnection(FakeConnection):
            def request(self, method, path, payload=None):
                value = super().request(method, path, payload)
                if method == "GET" and path.startswith("/v1/jobs/"):
                    value["next_offset"] += 1
                return value

        connection = BadOffsetConnection({"resource-history.jsonl": b"x\n"})
        with self.assertRaises(resource_history.ResourceHistoryError):
            resource_history._range_page(connection, "resource-history.jsonl", 0)

    def test_fetch_rejects_self_consistent_page_larger_than_requested_prefix(self):
        class OversizedReceiptConnection(FakeConnection):
            def request(self, method, path, payload=None):
                if method == "GET" and path == "/v1/logs":
                    return {"files": [{"name": "resource-history.jsonl",
                                       "size_bytes": 5000}]}
                if method == "POST" and path == "/v1/logs/range" and \
                        payload.get("offset") == 4096:
                    self.posts.append(dict(payload))
                    offset = payload["offset"]
                    page = self.files[payload["filename"]][offset:offset + 1000]
                    job_id = self.next_job_id
                    self.next_job_id += 1
                    self.jobs[job_id] = {
                        "kind": "log_range", "filename": payload["filename"],
                        "state": "completed", "length": len(page),
                        "next_offset": offset + len(page), "eof": False,
                        "data_base64": base64.b64encode(page).decode("ascii"),
                    }
                    return {"job_id": job_id}
                return super().request(method, path, payload)

        connection = OversizedReceiptConnection({
            "resource-history.jsonl": b"x" * 6000})
        client = type("Client", (), {"connection": connection,
                                     "hello": {"runtime_id": "boot-a"}})()
        with tempfile.TemporaryDirectory(prefix="coffee-resource-overlong-") as temp:
            with self.assertRaisesRegex(
                    resource_history.ResourceHistoryError,
                    "exceeds or mismatches its requested prefix"):
                resource_history.fetch_resource_history(client, temp)
        self.assertEqual([item["length"] for item in connection.posts], [4096, 904])

    def test_offline_report_separates_workloads_and_reports_counter_resets(self):
        rows = [sample("boot-a", 1000000, 100, 6000, sequence=1),
                sample("boot-a", 301000000, 150, 5900, connected=True,
                       sequence=2, mode="brew"),
                sample("boot-a", 601000000, 200, 5800, sequence=3),
                sample("boot-a", 901000000, 300, 5700, sequence=4),
                sample("boot-a", 1201000000, 1, 5600, sequence=5),
                sample("boot-a", 1501000000, 150, 5500, sequence=6),
                sample("boot-a", 1801000000, 200, 5400, sequence=7),
                sample("boot-a", 1000000, 50, 5000,
                       boot_id="reboot-with-repeated-runtime-id", sequence=1),
                sample("boot-b", 1000000, 50, 5000),
                sample("boot-c", 1000000, 90, 4500,
                       firmware_version="20261025090001"),
                sample("format", 1000000, 100, 5000,
                       boot_id="format-session", sequence=1),
                sample("format", 301000000, 200, 4800,
                       boot_id="format-session", sequence=2, counter_bits=32),
                sample("missing", 1000000, 100, 5000,
                       boot_id="missing-session", sequence=1),
                sample("missing", 301000000, 200, 4800,
                       boot_id="missing-session", sequence=2, omit_control=True),
                sample("missing", 601000000, 300, 4600,
                       boot_id="missing-session", sequence=3),
                sample("identity", 1000000, 100, 5000,
                       boot_id="identity-session", sequence=1),
                sample("identity", 301000000, 200, 4800,
                       boot_id="identity-session", sequence=2,
                       control_task_id=55),
                sample("generation", 1000000, 100, 5000,
                       boot_id="generation-session", sequence=1),
                sample("generation", 301000000, 200, 4800,
                       boot_id="generation-session", sequence=2, generation=8),
                sample("uptime", 1000000, 100, 5000,
                       boot_id="uptime-session", sequence=1),
                sample("uptime", 500000, 200, 4800,
                       boot_id="uptime-session", sequence=2),
                sample("gap", 1000000, 100, 5000,
                       boot_id="gap-session", sequence=1),
                sample("gap", 601000000, 300, 4600,
                       boot_id="gap-session", sequence=3),
                sample("middle-reset", 1000000, 100, 5000,
                       boot_id="middle-reset-session", sequence=1),
                sample("middle-reset", 301000000, 1, 4800,
                       boot_id="middle-reset-session", sequence=2),
                sample("middle-reset", 601000000, 150, 4600,
                       boot_id="middle-reset-session", sequence=3)]
        with tempfile.TemporaryDirectory(prefix="coffee-resource-analysis-") as temp:
            path = Path(temp) / "resource-history.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in rows) +
                            json.dumps({"schema": "coffee-resource-v1",
                                        "runtime_id": "bad", "sample": None}) +
                            "\n{'\"truncated\":\n", encoding="utf-8")
            report = resource_history.analyze_resource_history([path])
        self.assertEqual(report["valid_samples"], 26)
        self.assertEqual(report["invalid_line_count"], 2)
        self.assertEqual(len(report["groups"]), 12)
        first = next(group for group in report["groups"]
                     if group["runtime_id"] == "boot-a" and
                     group["boot_id"] == "session-boot-a" and
                     group["workload"]["ble_connected"] is False)
        self.assertEqual(first["control_stack_min_free_bytes"], 5400)
        self.assertEqual(first["control_stack_peak_used_bytes"], 10984)
        self.assertEqual(first["collector_only_us_max"], 50)
        producer = next(item for item in report["producer_by_build_boot"]
                        if item["boot_id"] == "session-boot-a")
        self.assertEqual(producer["previous_admission_us_max"], 75)
        self.assertEqual(producer["producer_admission_high_water_us_max"], 125)
        self.assertFalse(first["task_runtime_counter_delta"]["control"]["comparable"])
        cpu = first["task_runtime_counter_delta"]["control"]
        self.assertIsNone(cpu["delta_us"])
        self.assertEqual(cpu["valid_cpu_time_us"], 299)
        self.assertEqual(cpu["valid_interval_count"], 3)
        self.assertAlmostEqual(cpu["one_core_share_percent"],
                               299 * 100.0 / 900000000, places=12)
        self.assertAlmostEqual(cpu["all_core_share_percent"],
                               cpu["one_core_share_percent"] / 2, places=12)
        self.assertEqual(cpu["rejected_intervals"], {
            "counter_decreased": 1, "workload_changed": 2})
        reset = next(group for group in report["groups"]
                     if group["runtime_id"] == "boot-a" and
                     group["boot_id"] == "session-boot-a" and
                     group["workload"]["ble_connected"] is True)
        self.assertFalse(reset["task_runtime_counter_delta"]["control"]["comparable"])
        self.assertEqual(reset["task_runtime_counter_delta"]["control"][
            "rejected_intervals"], {"workload_changed": 2})
        repeated_runtime = next(group for group in report["groups"]
                                if group["runtime_id"] == "boot-a" and
                                group["boot_id"] ==
                                "reboot-with-repeated-runtime-id")
        self.assertEqual(repeated_runtime["samples"], 1)
        self.assertFalse(repeated_runtime["task_runtime_counter_delta"][
            "control"]["comparable"])
        for boot_id, reason in (("format-session", "counter_format_changed"),
                                ("missing-session", "task_role_missing"),
                                ("identity-session", "task_identity_changed"),
                                ("generation-session", "task_generation_changed"),
                                ("uptime-session", "uptime_reset"),
                                ("gap-session", "sample_sequence_gap")):
            group = next(item for item in report["groups"]
                         if item["boot_id"] == boot_id)
            control = group["task_runtime_counter_delta"]["control"]
            self.assertFalse(control["comparable"], boot_id)
            self.assertIn(reason, control["rejected_intervals"], boot_id)
        middle_reset = next(item for item in report["groups"]
                            if item["boot_id"] == "middle-reset-session")
        cpu = middle_reset["task_runtime_counter_delta"]["control"]
        self.assertFalse(cpu["comparable"])
        self.assertIsNone(cpu["delta_us"])
        self.assertEqual(cpu["valid_cpu_time_us"], 149)
        self.assertEqual(cpu["rejected_intervals"], {"counter_decreased": 1})

    def test_legacy_rows_without_boot_nonce_are_isolated(self):
        first = sample("repeated-runtime", 1000000, 100, 5000, sequence=1)
        second = sample("repeated-runtime", 301000000, 200, 4800, sequence=2)
        first.pop("boot_id")
        second.pop("boot_id")
        with tempfile.TemporaryDirectory(prefix="coffee-resource-legacy-boot-") as temp:
            path = Path(temp) / "legacy.jsonl"
            path.write_text(json.dumps(first) + "\n" + json.dumps(second) + "\n",
                            encoding="utf-8")
            report = resource_history.analyze_resource_history([path])
        self.assertEqual(len(report["groups"]), 2)
        self.assertTrue(all(not group["boot_identity_available"]
                            for group in report["groups"]))
        self.assertTrue(all(not group["task_runtime_counter_delta"]["control"][
                                "comparable"] for group in report["groups"]))


if __name__ == "__main__":
    unittest.main()
