"""Host adapter for the production Rust machine-event subscription processor."""

import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from firmware.lcc_builtin_protocol import BUILTIN_SIGNAL_ROWS
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
TEST_NATIVE = ROOT / "tools/native_transport"
_DIRECTIONS = {"lcc_to_gicar": 0, "gicar_to_lcc": 1}
_ACTIONS = {"pass": 0, "patch": 1, "replace": 2, "drop": 3}
_KINDS = {0: "source", 1: "gap", 2: "frame", 3: "signal",
          4: "change", 5: "rising", 6: "falling"}
_VIEWS = {0: "original", 1: "output"}


class _Event(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_uint8), ("source_present", ctypes.c_bool),
        ("sequence", ctypes.c_uint32), ("frame_id", ctypes.c_uint32),
        ("source_kind", ctypes.c_uint8), ("direction", ctypes.c_uint8),
        ("action", ctypes.c_uint8), ("capture_flags", ctypes.c_uint8),
        ("timing_flags", ctypes.c_uint8), ("view", ctypes.c_uint8),
        ("signal_id", ctypes.c_uint8), ("frame_length", ctypes.c_uint8),
        ("original_length", ctypes.c_uint8), ("output_length", ctypes.c_uint8),
        ("owner_count", ctypes.c_uint8), ("tx_fifo_enqueued", ctypes.c_uint16),
        ("source_lost", ctypes.c_uint32), ("lost", ctypes.c_uint32),
        ("after_sequence", ctypes.c_uint32), ("rx_us", ctypes.c_uint64),
        ("tx_fifo_enqueued_us", ctypes.c_uint64),
        ("frame_ready_us", ctypes.c_uint64),
        ("rule_processed_us", ctypes.c_uint64),
        ("tx_lock_wait_us", ctypes.c_uint64),
        ("value", ctypes.c_int32), ("previous", ctypes.c_int32),
        ("sensor_adc", ctypes.c_int32), ("has_previous", ctypes.c_bool),
        ("value_is_boolean", ctypes.c_bool), ("has_sensor_adc", ctypes.c_bool),
        ("original", ctypes.c_uint8 * 64), ("output", ctypes.c_uint8 * 64),
        ("frame", ctypes.c_uint8 * 64), ("owner_ids", ctypes.c_uint32 * 8),
    ]


def _array(data):
    return (ctypes.c_uint8 * len(data)).from_buffer_copy(data)


def _build_library():
    compiler = shutil.which("cc") or shutil.which("clang") or \
        shutil.which("gcc")
    if compiler is None:
        raise RuntimeError("a C compiler is required for native event tests")
    work = tempfile.TemporaryDirectory(prefix="coffee-native-events-")
    suffix = ".dylib" if sys.platform == "darwin" else ".so"
    output = Path(work.name) / ("machine_events" + suffix)
    command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
               "-fPIC", "-I", str(NATIVE)]
    command.extend(["-dynamiclib"] if sys.platform == "darwin" else ["-shared"])
    command.extend([str(TEST_NATIVE / "machine_event_test_adapter.c"), *rust_link_args(),
                    "-o", str(output)])
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                            timeout=60)
    if result.returncode != 0:
        work.cleanup()
        raise RuntimeError(result.stdout + result.stderr)
    return work, ctypes.CDLL(os.fspath(output))


class NativeMachineEvents:
    """Fixture ring and subscription API backed by the production Rust owner."""

    def __init__(self):
        self._work, self._library = _build_library()
        byte_pointer = ctypes.POINTER(ctypes.c_uint8)
        library = self._library
        library.coffee_test_machine_event_size.argtypes = []
        library.coffee_test_machine_event_size.restype = ctypes.c_size_t
        if library.coffee_test_machine_event_size() != ctypes.sizeof(_Event):
            raise RuntimeError("native event test adapter ABI does not match")
        library.coffee_test_machine_batch_reset.argtypes = [
            ctypes.c_uint32, ctypes.c_uint32]
        library.coffee_test_machine_batch_reset.restype = None
        library.coffee_test_machine_batch_push_frame.argtypes = [
            ctypes.c_uint32, ctypes.c_uint8, ctypes.c_uint32, ctypes.c_uint8,
            ctypes.c_uint64, byte_pointer, ctypes.c_size_t, byte_pointer,
            ctypes.c_size_t]
        library.coffee_test_machine_batch_push_frame.restype = ctypes.c_int
        library.coffee_test_machine_batch_push_gap.argtypes = [
            ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint8, ctypes.c_uint64]
        library.coffee_test_machine_batch_push_gap.restype = ctypes.c_int
        library.coffee_test_machine_baseline_size.argtypes = []
        library.coffee_test_machine_baseline_size.restype = ctypes.c_size_t
        library.coffee_test_machine_events_filtered.argtypes = [
            ctypes.c_uint32, ctypes.c_uint8, ctypes.c_uint8, ctypes.c_uint32,
            ctypes.c_uint8, ctypes.c_uint8, byte_pointer, ctypes.c_size_t,
            byte_pointer, ctypes.c_size_t, ctypes.POINTER(_Event),
            ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
            ctypes.POINTER(ctypes.c_uint32)]
        library.coffee_test_machine_events_filtered.restype = ctypes.c_int

    def set_batch(self, records=(), lost=0, newest_sequence=None):
        newest = newest_sequence or 0
        for record in records:
            newest = max(newest, record.get("sequence", 0))
        self._library.coffee_test_machine_batch_reset(newest, lost)
        for record in records:
            sequence = record.get("sequence", 0)
            if record.get("kind") == "gap":
                direction = _DIRECTIONS.get(record.get("direction"), 0)
                ok = self._library.coffee_test_machine_batch_push_gap(
                    sequence, record.get("lost", 0), direction,
                    record.get("rx_us", 0))
            else:
                direction_name = record.get("direction")
                if direction_name not in _DIRECTIONS:
                    raise ValueError("test event direction is not built in")
                original = bytes(record.get("original", b""))
                output = bytes(record.get("output", b""))
                if not original or not output:
                    raise ValueError("test frame needs original and output bytes")
                ok = self._library.coffee_test_machine_batch_push_frame(
                    sequence, _DIRECTIONS[direction_name],
                    record.get("frame_id", sequence),
                    _ACTIONS.get(record.get("action", "pass"), 0),
                    record.get("rx_us", 0), _array(original), len(original),
                    _array(output), len(output))
            if not ok:
                raise ValueError("native test event batch is full or invalid")

    @staticmethod
    def _source_dict(event):
        direction = {0: "lcc_to_gicar", 1: "gicar_to_lcc"}.get(
            event.direction, "unknown")
        rx_us = event.rx_us if event.timing_flags & 1 else None
        tx_enqueued = bool(event.timing_flags & 16)
        return {
            "sequence": event.sequence,
            "kind": "gap" if event.source_kind == 1 else "frame",
            "frame_id": event.frame_id,
            "direction": direction,
            "action": {0: "pass", 1: "patch", 2: "replace", 3: "drop"}.get(
                event.action, "pass"),
            "capture_flags": event.capture_flags,
            "lost": event.source_lost,
            "rx_us": rx_us,
            "tx_fifo_enqueued_us": event.tx_fifo_enqueued_us
                if tx_enqueued else None,
            "frame_ready_us": event.frame_ready_us
                if event.timing_flags & 2 else None,
            "rule_processed_us": event.rule_processed_us
                if event.timing_flags & 4 else None,
            "tx_lock_wait_us": event.tx_lock_wait_us
                if event.timing_flags & 8 else None,
            "tx_fifo_enqueued": event.tx_fifo_enqueued if tx_enqueued else None,
            "timing_valid": event.timing_flags,
            "original": bytes(event.original[:event.original_length]),
            "output": bytes(event.output[:event.output_length]),
            "owner_ids": list(event.owner_ids[:event.owner_count]),
        }

    def _event_dict(self, event):
        if event.kind == 1:
            return {"kind": "gap", "lost": event.lost,
                    "after_sequence": event.after_sequence}
        if event.kind == 0:
            return self._source_dict(event)
        view = _VIEWS[event.view]
        frame = bytes(event.frame[:event.frame_length])
        if event.kind == 2:
            item = self._source_dict(event)
            item.update({"view": view, "frame": frame})
            if event.has_sensor_adc:
                item["sensor_adc"] = event.sensor_adc \
                    if event.sensor_adc >= 0 else None
            return item
        source = self._source_dict(event)
        value = bool(event.value) if event.value_is_boolean else int(event.value)
        item = {"sequence": event.sequence, "frame_id": event.frame_id,
                "direction": source["direction"],
                "rx_us": source["rx_us"], "kind": _KINDS[event.kind],
                "signal": BUILTIN_SIGNAL_ROWS[event.signal_id][0],
                "value": value, "view": view, "frame": frame,
                "original": source["original"], "output": source["output"]}
        if event.has_previous:
            item["previous"] = bool(event.previous) \
                if event.value_is_boolean else int(event.previous)
        return item

    def machine_events_filtered(self, after_sequence, limit, direction_mask,
                                signal_mask, kind_mask, view, baseline_state=None):
        if baseline_state is None:
            baseline = None
            baseline_length = 0
        else:
            baseline = _array(bytes(baseline_state))
            baseline_length = len(baseline_state)
        baseline_size = self._library.coffee_test_machine_baseline_size()
        baseline_out = (ctypes.c_uint8 * baseline_size)()
        event_capacity = 16 * 2 * (1 + len(BUILTIN_SIGNAL_ROWS) * 3) + 1
        events = (_Event * event_capacity)()
        event_count = ctypes.c_size_t()
        cursor = ctypes.c_uint32()
        lost = ctypes.c_uint32()
        newest = ctypes.c_uint32()
        ok = self._library.coffee_test_machine_events_filtered(
            after_sequence, limit, direction_mask, signal_mask, kind_mask, view,
            baseline, baseline_length, baseline_out, baseline_size, events,
            event_capacity, ctypes.byref(event_count), ctypes.byref(cursor),
            ctypes.byref(lost), ctypes.byref(newest))
        if not ok:
            raise RuntimeError("production native subscription processor failed")
        records = [self._event_dict(events[index])
                   for index in range(event_count.value)]
        return {"newest_sequence": newest.value, "lost": lost.value,
                "cursor": cursor.value,
                "baseline": bytes(baseline_out), "records": records}


NATIVE_MACHINE_EVENTS = NativeMachineEvents()
