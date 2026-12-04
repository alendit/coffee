#!/usr/bin/env python3
"""Fetch the controller's bounded resource JSONL ring and compare it offline."""
import argparse
import base64
import json
from pathlib import Path
import sys
import time

try:
    from .workspace import DEFAULT_CONFIG, load_config
    from .workspace_client import WorkspaceClient
    from .workspace_connection import ControllerResponseError, WorkspaceConnectionError
except ImportError:
    from workspace import DEFAULT_CONFIG, load_config
    from workspace_client import WorkspaceClient
    from workspace_connection import ControllerResponseError, WorkspaceConnectionError


RESOURCE_NAMES = ("resource-history.jsonl", "resource-history-previous.jsonl")
MAX_PAGE_BYTES = 4096
MAX_RESOURCE_BYTES = 8 * 1024 * 1024
DAY_US = 24 * 60 * 60 * 1000000
RESOURCE_TASK_ROLES = ("control", "workspace", "display_ui", "storage")


class ResourceHistoryError(ValueError):
    pass


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def _resource_files(value):
    if not isinstance(value, dict) or not isinstance(value.get("files"), list):
        raise ResourceHistoryError("controller returned an invalid log catalog")
    result = {}
    for item in value["files"]:
        if not isinstance(item, dict):
            continue
        name = item.get("name")
        size = item.get("size_bytes")
        if name not in RESOURCE_NAMES:
            continue
        if isinstance(size, bool) or not isinstance(size, int) or size < 0 or \
                size > MAX_RESOURCE_BYTES:
            raise ResourceHistoryError("controller reported an invalid resource file size")
        result[name] = size
    return result


def _range_page(connection, filename, offset, length=MAX_PAGE_BYTES):
    if isinstance(length, bool) or not isinstance(length, int) or \
            not 1 <= length <= MAX_PAGE_BYTES:
        raise ResourceHistoryError("requested log-range size is outside bounds")
    requested_length = length
    # POST admission is read-only but has no idempotency key. A lost response
    # remains an error; never enqueue the same page a second time implicitly.
    receipt = connection.request("POST", "/v1/logs/range", {
        "filename": filename, "offset": offset, "length": length})
    job_id = receipt.get("job_id") if isinstance(receipt, dict) else None
    if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
        raise ResourceHistoryError("controller did not return a log-range job id")
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        try:
            job = connection.request("GET", "/v1/jobs/%d" % job_id)
        except ControllerResponseError as exc:
            if exc.code == "busy":
                time.sleep(0.05)
                continue
            raise
        if job.get("kind") != "log_range" or job.get("filename") != filename:
            raise ResourceHistoryError("log-range receipt identity does not match")
        state = job.get("state")
        if state in ("queued", "running"):
            time.sleep(0.05)
            continue
        if state != "completed":
            raise ResourceHistoryError("log-range job failed: %s" %
                                       (job.get("error") or state or "unknown"))
        encoded = job.get("data_base64")
        try:
            payload = base64.b64decode(encoded, validate=True)
        except Exception as exc:
            raise ResourceHistoryError("log-range response has invalid base64") from exc
        next_offset = job.get("next_offset")
        reported_length = job.get("length")
        if len(payload) > requested_length or \
                isinstance(reported_length, bool) or \
                not isinstance(reported_length, int) or \
                reported_length != len(payload) or \
                isinstance(next_offset, bool) or \
                not isinstance(next_offset, int) or \
                next_offset != offset + len(payload):
            raise ResourceHistoryError("log-range response exceeds or mismatches its requested prefix")
        return payload, next_offset, job.get("eof") is True
    raise ResourceHistoryError("log-range job did not complete before its deadline")


def fetch_resource_history(client, output_directory):
    catalog = client.connection.request("GET", "/v1/logs")
    files = _resource_files(catalog)
    if not files:
        raise ResourceHistoryError("controller has no resource-history files yet")
    output_directory = Path(output_directory)
    output_directory.mkdir(parents=True, exist_ok=True)
    downloaded = []
    for filename in RESOURCE_NAMES:
        if filename not in files:
            continue
        expected_size = files[filename]
        temporary = output_directory / (filename + ".partial")
        destination = output_directory / filename
        offset = 0
        with temporary.open("wb") as sink:
            while offset < expected_size:
                payload, next_offset, eof = _range_page(
                    client.connection, filename, offset,
                    min(MAX_PAGE_BYTES, expected_size - offset))
                if not payload or next_offset <= offset:
                    raise ResourceHistoryError("resource log range made no progress")
                sink.write(payload)
                offset = next_offset
                if eof and offset != expected_size:
                    raise ResourceHistoryError(
                        "resource file changed during export; partial file retained")
            sink.flush()
            import os
            os.fsync(sink.fileno())
        if offset != expected_size or temporary.stat().st_size != expected_size:
            raise ResourceHistoryError(
                "export size differs from catalog; partial file retained")
        temporary.replace(destination)
        downloaded.append({"path": str(destination), "size_bytes": expected_size})
    return {"status": "ok", "runtime_id": (client.hello or {}).get("runtime_id"),
            "files": downloaded}


def _load_rows(paths):
    rows = []
    invalid_lines = []
    invalid_count = 0
    serialized_bytes = 0
    for source_path in paths:
        path = Path(source_path)
        with path.open("rb") as source:
            for line_number, raw in enumerate(source, 1):
                if not raw.strip():
                    continue
                serialized_bytes += len(raw)
                try:
                    row = json.loads(raw.decode("utf-8"))
                except (UnicodeError, ValueError):
                    invalid_count += 1
                    if len(invalid_lines) < 100:
                        invalid_lines.append({"path": str(path), "line": line_number})
                    continue
                if not isinstance(row, dict) or row.get("schema") != \
                        "coffee-resource-v1":
                    invalid_count += 1
                    if len(invalid_lines) < 100:
                        invalid_lines.append({"path": str(path), "line": line_number,
                                              "reason": "unexpected_schema"})
                    continue
                if not isinstance(row.get("runtime_id"), str) or any(
                        not isinstance(row.get(name), dict)
                        for name in ("sample", "heap", "control", "tasks",
                                     "workload", "logging")):
                    invalid_count += 1
                    if len(invalid_lines) < 100:
                        invalid_lines.append({"path": str(path), "line": line_number,
                                              "reason": "invalid_row_shape"})
                    continue
                row["_source_path"] = str(path)
                row["_source_line"] = line_number
                row["_serialized_bytes"] = len(raw)
                rows.append(row)
    return rows, invalid_lines, invalid_count, serialized_bytes


def _minimum(rows, getter):
    values = [value for row in rows if (value := getter(row)) is not None]
    return min(values) if values else None


def _maximum(rows, getter):
    values = [value for row in rows if (value := getter(row)) is not None]
    return max(values) if values else None


def _wifi_rssi(row):
    workload = row.get("workload")
    wifi = workload.get("wifi") if isinstance(workload, dict) else None
    return wifi.get("rssi") if isinstance(wifi, dict) else None


def analyze_resource_history(paths):
    rows, invalid_lines, invalid_count, serialized_bytes = _load_rows(paths)
    groups = {}
    boot_groups = {}
    producer_groups = {}
    for row in rows:
        workload = row.get("workload")
        ble = workload.get("ble") or {}
        wifi = workload.get("wifi") or {}
        if not isinstance(ble, dict): ble = {}
        if not isinstance(wifi, dict): wifi = {}
        workload_key = (
            workload.get("mode"), workload.get("machine_on"),
            ble.get("state"), ble.get("connected"), wifi.get("connected"))
        boot_id = row.get("boot_id")
        boot_available = isinstance(boot_id, str) and bool(boot_id)
        if not boot_available:
            # A legacy row cannot safely share counters with another session,
            # even if its old runtime_id happens to repeat.
            boot_id = "legacy:%s:%d" % (row.get("_source_path"),
                                         row.get("_source_line", 0))
        boot_key = (
            row.get("firmware_version"), row.get("release_id"),
            row.get("profile_revision"), row.get("runtime_id"),
            boot_id, boot_available)
        row["_boot_group_key"] = boot_key
        row["_workload_group_key"] = boot_key + workload_key
        boot_groups.setdefault(boot_key, []).append(row)
        producer_groups.setdefault(boot_key, []).append(row)
        key = boot_key + workload_key
        groups.setdefault(key, []).append(row)

    interval_stats = {}

    def reject(workload_keys, reason, roles=RESOURCE_TASK_ROLES):
        for workload_key in set(workload_keys):
            by_role = interval_stats.setdefault(workload_key, {})
            for role in roles:
                metric = by_role.setdefault(role, {
                    "interval_count": 0, "cpu_time_us": 0,
                    "interval_duration_us": 0, "core_count": None,
                    "rejected_intervals": {},
                })
                rejected = metric["rejected_intervals"]
                rejected[reason] = rejected.get(reason, 0) + 1

    def accept(workload_key, role, delta_us, interval_us, core_count):
        metric = interval_stats.setdefault(workload_key, {}).setdefault(role, {
            "interval_count": 0, "cpu_time_us": 0,
            "interval_duration_us": 0, "core_count": None,
            "rejected_intervals": {},
        })
        metric["interval_count"] += 1
        metric["cpu_time_us"] += delta_us
        metric["interval_duration_us"] += interval_us
        metric["core_count"] = core_count

    for boot_key, boot_rows in boot_groups.items():
        if not boot_key[5]:
            reject([row["_workload_group_key"] for row in boot_rows],
                   "boot_identity_missing")
            continue
        sequence_rows = []
        sequence_missing = False
        for row in boot_rows:
            sample = row.get("sample") or {}
            sequence = sample.get("sequence") if isinstance(sample, dict) else None
            if not _integer(sequence):
                sequence_missing = True
                break
            sequence_rows.append((sequence, row))
        if sequence_missing:
            reject([row["_workload_group_key"] for row in boot_rows],
                   "sample_sequence_missing")
            continue
        sequence_rows.sort(key=lambda item: item[0])
        for index in range(1, len(sequence_rows)):
            previous_sequence, previous = sequence_rows[index - 1]
            current_sequence, current = sequence_rows[index]
            previous_key = previous["_workload_group_key"]
            current_key = current["_workload_group_key"]
            edge_keys = (previous_key, current_key)
            if current_sequence <= previous_sequence:
                reject(edge_keys, "sample_sequence_reset")
                continue
            if current_sequence != previous_sequence + 1:
                reject(edge_keys, "sample_sequence_gap")
                continue
            if previous_key != current_key:
                reject(edge_keys, "workload_changed")
                continue
            previous_sample = previous.get("sample") or {}
            current_sample = current.get("sample") or {}
            previous_uptime = previous_sample.get("uptime_us")
            current_uptime = current_sample.get("uptime_us")
            if not _integer(previous_uptime) or not _integer(current_uptime):
                reject(edge_keys, "uptime_missing")
                continue
            if current_uptime <= previous_uptime:
                reject(edge_keys, "uptime_reset")
                continue
            previous_tasks = previous.get("tasks") or {}
            current_tasks = current.get("tasks") or {}
            if previous_tasks.get("available") is not True or \
                    current_tasks.get("available") is not True:
                reject(edge_keys, "task_profile_missing")
                continue
            if previous_tasks.get("counter_valid") is not True or \
                    current_tasks.get("counter_valid") is not True:
                reject(edge_keys, "counter_invalid")
                continue
            previous_generation = previous_tasks.get("task_list_generation")
            current_generation = current_tasks.get("task_list_generation")
            if not _integer(previous_generation) or \
                    not _integer(current_generation):
                reject(edge_keys, "task_generation_missing")
                continue
            if previous_generation != current_generation:
                reject(edge_keys, "task_generation_changed")
                continue
            counter_format = ("counter_bits", "counter_hz", "core_count",
                              "task_id_bits", "task_list_generation_bits")
            if any(previous_tasks.get(field) != current_tasks.get(field) or
                   not _integer(previous_tasks.get(field))
                   for field in counter_format):
                reject(edge_keys, "counter_format_changed")
                continue
            previous_time = previous_tasks.get("sampled_at_us")
            current_time = current_tasks.get("sampled_at_us")
            if not _integer(previous_time) or not _integer(current_time):
                reject(edge_keys, "counter_time_missing")
                continue
            if current_time <= previous_time:
                reject(edge_keys, "counter_time_reset")
                continue
            interval_us = current_time - previous_time
            counter_hz = current_tasks["counter_hz"]
            core_count = current_tasks["core_count"]
            previous_roles = previous_tasks.get("roles")
            current_roles = current_tasks.get("roles")
            for role in RESOURCE_TASK_ROLES:
                prior_role = previous_roles.get(role) \
                    if isinstance(previous_roles, dict) else None
                next_role = current_roles.get(role) \
                    if isinstance(current_roles, dict) else None
                if not isinstance(prior_role, dict) or \
                        not isinstance(next_role, dict) or \
                        not _integer(prior_role.get("task_id")) or \
                        not _integer(next_role.get("task_id")) or \
                        not _integer(prior_role.get("runtime_us")) or \
                        not _integer(next_role.get("runtime_us")):
                    reject(edge_keys, "task_role_missing", (role,))
                    continue
                if prior_role["task_id"] != next_role["task_id"]:
                    reject(edge_keys, "task_identity_changed", (role,))
                    continue
                if next_role["runtime_us"] < prior_role["runtime_us"]:
                    reject(edge_keys, "counter_decreased", (role,))
                    continue
                delta_counter = next_role["runtime_us"] - prior_role["runtime_us"]
                delta_us = delta_counter * 1000000 // counter_hz
                accept(current_key, role, delta_us, interval_us, core_count)

    summaries = []
    for key, group in sorted(groups.items(), key=lambda item: tuple(
            "" if value is None else str(value) for value in item[0])):
        group.sort(key=lambda row: (row.get("sample", {}).get("uptime_us")
                                    if isinstance(row.get("sample"), dict) else -1)
                   or -1)
        first_sample = group[0].get("sample", {})
        last_sample = group[-1].get("sample", {})
        first_us = first_sample.get("uptime_us")
        last_us = last_sample.get("uptime_us")
        span_us = last_us - first_us if isinstance(first_us, int) and \
            isinstance(last_us, int) and last_us >= first_us else None
        row_bytes = [row.get("_serialized_bytes") for row in group
                     if isinstance(row.get("_serialized_bytes"), int)]
        resource_bytes = sum(row_bytes)
        rate = (resource_bytes * DAY_US / span_us) if span_us and span_us > 0 else None
        tasks = [row.get("tasks") for row in group
                 if isinstance(row.get("tasks"), dict)]
        control_stacks = []
        for task in tasks:
            roles = task.get("roles")
            control = roles.get("control") if isinstance(roles, dict) else None
            if isinstance(control, dict):
                control_stacks.append(control.get("stack_high_water_bytes"))
        control_stacks = [value for value in control_stacks
                          if isinstance(value, int) and not isinstance(value, bool)]
        configured_stacks = [
            value for row in group
            if isinstance((value := (row.get("control") or {}).get(
                    "configured_stack_bytes")), int) and not isinstance(value, bool)]
        configured_stack = (configured_stacks[0]
                            if configured_stacks and
                            len(set(configured_stacks)) == 1 else None)
        task_deltas = {}
        for role in RESOURCE_TASK_ROLES:
            metric = interval_stats.get(key, {}).get(role, {
                "interval_count": 0, "cpu_time_us": 0,
                "interval_duration_us": 0, "core_count": None,
                "rejected_intervals": {},
            })
            count = metric["interval_count"]
            rejected = metric["rejected_intervals"]
            duration = metric["interval_duration_us"]
            cpu_time = metric["cpu_time_us"]
            complete = count > 0 and not rejected
            one_core_share = (cpu_time * 100.0 / duration
                              if count and duration > 0 else None)
            core_count = metric["core_count"]
            task_deltas[role] = {
                "delta_us": cpu_time if complete else None,
                "comparable": complete,
                "valid_interval_count": count,
                "valid_cpu_time_us": cpu_time if count else None,
                "valid_interval_duration_us": duration if count else None,
                "one_core_share_percent": one_core_share,
                "all_core_share_percent":
                    one_core_share / core_count
                    if one_core_share is not None and _integer(core_count) and
                    core_count > 0 else None,
                "rejected_intervals": rejected,
            }
        summaries.append({
            "firmware_version": key[0], "release_id": key[1],
            "profile_revision": key[2], "runtime_id": key[3],
            "boot_id": key[4] if key[5] else None,
            "boot_identity_available": key[5],
            "workload": {"mode": key[6], "machine_on": key[7],
                         "ble_state": key[8], "ble_connected": key[9],
                         "wifi_connected": key[10],
                         "wifi_rssi_min": _minimum(group, _wifi_rssi),
                         "wifi_rssi_max": _maximum(group, _wifi_rssi)},
            "samples": len(group), "serialized_bytes": resource_bytes,
            "average_row_bytes": round(resource_bytes / len(group), 1),
            "maximum_row_bytes": max(row_bytes) if row_bytes else None,
            "observed_span_us": span_us,
            "estimated_retention_days_at_observed_rate":
                round(MAX_RESOURCE_BYTES / rate, 2) if rate else None,
            "internal_heap_free_min_bytes": _minimum(
                group, lambda row: (row.get("heap") or {}).get(
                    "internal_free_bytes")),
            "internal_heap_largest_min_bytes": _minimum(
                group, lambda row: (row.get("heap") or {}).get(
                    "internal_largest_free_block")),
            "psram_heap_free_min_bytes": _minimum(
                group, lambda row: (row.get("heap") or {}).get("psram_free_bytes")),
            "psram_heap_largest_min_bytes": _minimum(
                group, lambda row: (row.get("heap") or {}).get(
                    "psram_largest_free_block")),
            "micropython_gc_free_min_bytes": _minimum(
                group, lambda row: (row.get("heap") or {}).get(
                    "micropython_gc_free_bytes")),
            "resource_writer_last_us_max": _maximum(
                group, lambda row: (row.get("logging") or {}).get("last_write_us")),
            "resource_writer_max_us_max": _maximum(
                group, lambda row: (row.get("logging") or {}).get("max_write_us")),
            "collector_only_us_max": _maximum(
                group, lambda row: (row.get("producer") or {}).get(
                    "collector_only_us")),
            "control_stack_configured_bytes": configured_stack,
            "control_stack_min_free_bytes":
                min(control_stacks) if control_stacks else None,
            "control_stack_peak_used_bytes":
                configured_stack - min(control_stacks)
                if configured_stack is not None and control_stacks and
                min(control_stacks) <= configured_stack else None,
            "task_runtime_counter_delta": task_deltas,
        })
    producer_summaries = []
    for key, group in producer_groups.items():
        boot_available = key[5]
        if not boot_available:
            group = group[:1]
        producer_summaries.append({
            "firmware_version": key[0], "release_id": key[1],
            "profile_revision": key[2], "runtime_id": key[3],
            "boot_id": key[4] if boot_available else None,
            "boot_identity_available": boot_available,
            "samples": len(group),
            "collector_only_us_max": _maximum(
                group, lambda row: (row.get("producer") or {}).get(
                    "collector_only_us")),
            "previous_admission_us_max": _maximum(
                group, lambda row: (row.get("producer") or {}).get(
                    "previous_admission_us")),
            "producer_admission_high_water_us_max": _maximum(
                group, lambda row: (row.get("producer") or {}).get(
                    "max_admission_us")),
        })
    return {
        "schema": "coffee-resource-report-v1",
        "source_files": [str(Path(path)) for path in paths],
        "valid_samples": len(rows), "invalid_line_count": invalid_count,
        "invalid_line_examples": invalid_lines,
        "serialized_bytes": serialized_bytes,
        "resource_budget_bytes": MAX_RESOURCE_BYTES,
        "groups": summaries,
        "producer_by_build_boot": producer_summaries,
    }


def _command_fetch(args):
    config = load_config(args.config)
    with WorkspaceClient(config, timeout=args.timeout) as client:
        return fetch_resource_history(client, args.output)


def _main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    fetch = commands.add_parser("fetch", help="download both retained resource files")
    fetch.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    fetch.add_argument("--output", type=Path, required=True)
    fetch.add_argument("--timeout", type=float, default=8)
    analyze = commands.add_parser("analyze", help="compare exported JSONL offline")
    analyze.add_argument("inputs", type=Path, nargs="+")
    args = parser.parse_args(argv)
    try:
        result = _command_fetch(args) if args.command == "fetch" else \
            analyze_resource_history(args.inputs)
    except (ResourceHistoryError, WorkspaceConnectionError, OSError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(_main())
