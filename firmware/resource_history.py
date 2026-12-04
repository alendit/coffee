"""Bounded scheduling and task joins for low-frequency resource samples."""
import gc
try:
    import ujson as _json
except ImportError:
    import json as _json


RESOURCE_SAMPLE_PERIOD_MS = 300000
RESOURCE_STORAGE_PROBE_MS = 1000
RESOURCE_RETRY_MS = 5000
RESOURCE_TRANSITION_MIN_MS = 30000
RESOURCE_ROW_MAX_BYTES = 2048
RESOURCE_TASK_ROLES = ("control", "workspace", "display_ui", "storage")


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def _ble_signature(status):
    if not isinstance(status, dict):
        return None
    state = status.get("state")
    if not isinstance(state, str) or state in ("initializing", "starting"):
        return None
    return state, bool(status.get("connected"))


def _ble_started(status):
    if not isinstance(status, dict):
        return False
    if status.get("start_requested") is True:
        return True
    return status.get("state") not in (None, "disabled", "unavailable")


class ResourceHistorySampler:
    """Admit boot, BLE-transition, and five-minute samples from an existing loop."""

    def __init__(self, ticks_diff=None):
        self._ticks_diff = ticks_diff or (lambda later, earlier: later - earlier)
        self._boot_recorded = False
        self._last_sample_ms = None
        self._last_attempt_ms = None
        self._last_attempt_reason = None
        self._last_storage_probe_ms = None
        self._last_transition_ms = None
        self._last_ble_signature = None
        self._ble_initialization_recorded = False
        self._samples_admitted = 0
        self._metadata = {}
        self._network_provider = None
        self._control_provider = None
        self._task_profile_provider = None
        self._task_info_provider = None
        self._heap_provider = None
        self._wall_time_provider = None
        self._monotonic_us_provider = None
        self._producer_last_us = None
        self._producer_max_us = None

    @property
    def samples_admitted(self):
        return self._samples_admitted

    def configure(self, metadata, network_provider=None, control_provider=None,
                  task_profile_provider=None, task_info_provider=None,
                  heap_provider=None, wall_time_provider=None,
                  monotonic_us_provider=None):
        self._metadata = dict(metadata) if isinstance(metadata, dict) else {}
        self._network_provider = network_provider
        self._control_provider = control_provider
        self._task_profile_provider = task_profile_provider
        self._task_info_provider = task_info_provider
        self._heap_provider = heap_provider
        self._wall_time_provider = wall_time_provider
        self._monotonic_us_provider = monotonic_us_provider

    @staticmethod
    def _provider(provider, fallback):
        if not callable(provider):
            return fallback
        try:
            value = provider()
        except Exception:
            return fallback
        return value

    def build_line(self, diagnostics, machine_snapshot, scale_status,
                   reason, machine_on=None):
        """Collect one detached record and serialize a bounded JSONL row."""
        diagnostics = diagnostics if isinstance(diagnostics, dict) else {}
        machine_snapshot = machine_snapshot if isinstance(machine_snapshot, dict) else {}
        scale_status = scale_status if isinstance(scale_status, dict) else {}
        monotonic = self._monotonic_us_provider
        collector_started_us = monotonic() if callable(monotonic) else None
        network = self._provider(self._network_provider, {})
        if not isinstance(network, dict):
            network = {}
        control = self._provider(self._control_provider, {})
        if not isinstance(control, dict):
            control = {}
        profile = self._provider(self._task_profile_provider, None)
        task_info = self._provider(self._task_info_provider, None)
        tasks = task_resource_snapshot(profile, task_info)
        psram = self._provider(self._heap_provider, {})
        if not isinstance(psram, dict):
            psram = {}
        try:
            gc_free = gc.mem_free()
            gc_allocated = gc.mem_alloc()
        except Exception:
            gc_free = None
            gc_allocated = None
        try:
            epoch = self._wall_time_provider() if callable(self._wall_time_provider) else None
            utc_valid = isinstance(epoch, (int, float)) and not isinstance(epoch, bool) \
                and epoch >= 1704067200
            utc_us = int(epoch * 1000000) if utc_valid else None
        except Exception:
            utc_valid = False
            utc_us = None
        sample_monotonic_us = diagnostics.get("display_sampled_at_us")
        if not _integer(sample_monotonic_us):
            sample_monotonic_us = None
        timer_state = machine_snapshot.get("timer_state")
        psram_available = psram.get("psram_heap_available") is True
        metadata = self._metadata
        row = {
            "schema": "coffee-resource-v1",
            "origin": "resource",
            "runtime_id": metadata.get("runtime_id"),
            "boot_id": metadata.get("boot_id"),
            "firmware_version": metadata.get("firmware_version"),
            "release_id": metadata.get("release_id"),
            "profile_revision": metadata.get("profile_revision"),
            "sample": {
                "reason": reason,
                "sequence": self._samples_admitted + 1,
                "uptime_us": sample_monotonic_us,
                "utc_us": utc_us,
                "utc_valid": utc_valid,
            },
            "heap": {
                "internal_free_bytes": diagnostics.get("internal_heap_free_bytes"),
                "internal_min_free_bytes": diagnostics.get("internal_heap_min_free_bytes"),
                "internal_largest_free_block": diagnostics.get(
                    "internal_heap_largest_free_block"),
                "psram_available": psram_available,
                "psram_free_bytes": psram.get("psram_heap_free_bytes")
                    if psram_available else None,
                "psram_min_free_bytes": psram.get("psram_heap_min_free_bytes")
                    if psram_available else None,
                "psram_largest_free_block": psram.get(
                    "psram_heap_largest_free_block") if psram_available else None,
                "micropython_gc_free_bytes": gc_free,
                "micropython_gc_allocated_bytes": gc_allocated,
            },
            "control": {
                "configured_stack_bytes": self._metadata.get("control_stack_bytes"),
                "last_step_us": control.get("last_step_us"),
                "max_step_us": control.get("max_step_us"),
                "overruns": control.get("overruns"),
                "cycle_gap_max_us": control.get("cycle_gap_max_us"),
            },
            "tasks": tasks,
            "workload": {
                "mode": timer_state if isinstance(timer_state, str) else None,
                "machine_on": machine_on,
                "ble": {"state": scale_status.get("state"),
                        "connected": scale_status.get("connected"),
                        "stage": scale_status.get("stage")},
                "wifi": {"connected": network.get("connected"),
                         "rssi": network.get("rssi")},
            },
            "logging": {
                "dropped": diagnostics.get("resource_history_dropped"),
                "errors": diagnostics.get("resource_history_errors"),
                "last_write_us": diagnostics.get("resource_history_last_write_us"),
                "max_write_us": diagnostics.get("resource_history_max_write_us"),
            },
            "producer": {
                "collector_only_us": None,
                "previous_admission_us": self._producer_last_us,
                "max_admission_us": self._producer_max_us,
            },
        }
        if callable(monotonic) and collector_started_us is not None:
            try:
                row["producer"]["collector_only_us"] = max(
                    0, monotonic() - collector_started_us)
            except Exception:
                row["producer"]["collector_only_us"] = None
        try:
            encoded = _json.dumps(row, separators=(",", ":"))
        except TypeError:
            encoded = _json.dumps(row)
        line = encoded + "\n"
        if len(line.encode("utf-8")) > RESOURCE_ROW_MAX_BYTES:
            raise ValueError("resource-history JSONL row exceeds %d bytes" %
                             RESOURCE_ROW_MAX_BYTES)
        return line

    def finish_producer(self, duration_us):
        if not _integer(duration_us):
            return
        self._producer_last_us = duration_us
        if self._producer_max_us is None or duration_us > self._producer_max_us:
            self._producer_max_us = duration_us

    def due(self, now_ms, storage_ready, ble_status):
        if not storage_ready:
            if self._last_storage_probe_ms is None or \
                    self._ticks_diff(now_ms, self._last_storage_probe_ms) >= \
                    RESOURCE_STORAGE_PROBE_MS:
                return "storage_probe"
            return None
        if not self._boot_recorded:
            if self._last_attempt_ms is not None and \
                    self._last_attempt_reason != "storage_probe" and \
                    self._ticks_diff(now_ms, self._last_attempt_ms) < \
                    RESOURCE_RETRY_MS:
                return None
            return "boot"
        if self._last_attempt_ms is not None and \
                self._ticks_diff(now_ms, self._last_attempt_ms) < RESOURCE_RETRY_MS:
            return None

        signature = _ble_signature(ble_status)
        if signature is not None:
            if self._last_ble_signature is None:
                if _ble_started(ble_status) and not self._ble_initialization_recorded:
                    return "ble_initialization"
            elif signature != self._last_ble_signature:
                if _ble_started(ble_status) and not self._ble_initialization_recorded:
                    return "ble_initialization"
                if self._last_transition_ms is None or \
                        self._ticks_diff(now_ms, self._last_transition_ms) >= \
                        RESOURCE_TRANSITION_MIN_MS:
                    return "ble_transition"

        if self._last_sample_ms is None or \
                self._ticks_diff(now_ms, self._last_sample_ms) >= \
                RESOURCE_SAMPLE_PERIOD_MS:
            return "periodic"
        return None

    def next_deadline_ms(self, now_ms, storage_ready, ble_status):
        """Next actual sample/retry deadline; BLE changes wake the UI owner."""
        if self.due(now_ms, storage_ready, ble_status) is not None:
            return 0
        if not storage_ready:
            return max(0, RESOURCE_STORAGE_PROBE_MS -
                       self._ticks_diff(now_ms, self._last_storage_probe_ms))
        retry = max(0, RESOURCE_RETRY_MS - self._ticks_diff(
            now_ms, self._last_attempt_ms)) if self._last_attempt_ms is not None else 0
        if not self._boot_recorded:
            return retry
        periodic = max(0, RESOURCE_SAMPLE_PERIOD_MS - self._ticks_diff(
            now_ms, self._last_sample_ms)) if self._last_sample_ms is not None else 0
        signature = _ble_signature(ble_status)
        if signature is not None and signature != self._last_ble_signature:
            transition = max(0, RESOURCE_TRANSITION_MIN_MS - self._ticks_diff(
                now_ms, self._last_transition_ms)) if self._last_transition_ms is not None else 0
            return max(retry, min(periodic, transition))
        return max(retry, periodic)

    def attempted(self, now_ms, reason):
        self._last_attempt_ms = now_ms
        self._last_attempt_reason = reason
        if reason == "storage_probe":
            self._last_storage_probe_ms = now_ms

    def admitted(self, now_ms, reason, ble_status):
        self._last_attempt_ms = now_ms
        self._last_attempt_reason = reason
        self._last_sample_ms = now_ms
        self._samples_admitted += 1
        if reason == "boot":
            self._boot_recorded = True
        signature = _ble_signature(ble_status)
        if signature is not None:
            if _ble_started(ble_status) and not self._ble_initialization_recorded:
                self._ble_initialization_recorded = True
            if signature != self._last_ble_signature:
                self._last_transition_ms = now_ms
            self._last_ble_signature = signature


def task_resource_snapshot(profile_snapshot, task_info):
    """Join raw CPU roles to ESP32's task-stack HWM using the task handle."""
    unavailable = {role: {"task_id": None, "runtime_us": None,
                          "stack_high_water_bytes": None}
                   for role in RESOURCE_TASK_ROLES}
    if not isinstance(profile_snapshot, dict) or \
            profile_snapshot.get("ok") is not True:
        error = profile_snapshot.get("error") if isinstance(profile_snapshot, dict) \
            else "profile_snapshot_invalid"
        return {"available": False, "error": error,
                "counter_valid": False, "roles": unavailable}

    task_rows = task_info[1] if isinstance(task_info, (tuple, list)) and \
        len(task_info) > 1 else ()
    stack_by_handle = {}
    if isinstance(task_rows, (tuple, list)):
        for row in task_rows:
            if isinstance(row, (tuple, list)) and len(row) >= 6 and \
                    _integer(row[0]) and _integer(row[5]):
                stack_by_handle[row[0]] = row[5]

    roles = dict(unavailable)
    for row in profile_snapshot.get("tasks", ()):
        if not isinstance(row, dict):
            continue
        role = row.get("role")
        if role is None and row.get("name") == "coffee_storage":
            role = "storage"
        if role not in RESOURCE_TASK_ROLES:
            continue
        handle = row.get("handle")
        roles[role] = {
            "task_id": row.get("id") if _integer(row.get("id")) else None,
            "runtime_us": row.get("runtime_us")
                if _integer(row.get("runtime_us")) else None,
            "stack_high_water_bytes": stack_by_handle.get(handle)
                if _integer(handle) else None,
        }

    return {
        "available": True,
        "error": None,
        "counter_valid": profile_snapshot.get("counter_valid") is True,
        "sampled_at_us": profile_snapshot.get("sampled_at_us")
            if _integer(profile_snapshot.get("sampled_at_us")) else None,
        "task_list_generation": profile_snapshot.get("task_list_generation")
            if _integer(profile_snapshot.get("task_list_generation")) else None,
        "task_list_generation_bits": profile_snapshot.get(
            "task_list_generation_bits")
            if _integer(profile_snapshot.get("task_list_generation_bits")) else None,
        "task_id_bits": profile_snapshot.get("task_id_bits")
            if _integer(profile_snapshot.get("task_id_bits")) else None,
        "counter_bits": profile_snapshot.get("counter_bits")
            if _integer(profile_snapshot.get("counter_bits")) else None,
        "counter_hz": profile_snapshot.get("counter_hz")
            if _integer(profile_snapshot.get("counter_hz")) else None,
        "core_count": profile_snapshot.get("core_count")
            if _integer(profile_snapshot.get("core_count")) else None,
        "roles": roles,
    }
