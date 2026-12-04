#!/usr/bin/env python3
"""Offline, observational analysis of captured LCC/Gicar byte streams.

The report validates framing and summarizes raw byte/bit behavior. It
does not infer a persistent machine mode from button pulses or assign actuator
meaning to an observed field.
"""
import argparse
from collections import Counter, OrderedDict
from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
import sys


FRAME_LENGTHS = {"lcc": 5, "gicar": 18}
FRAME_HEADERS = {"lcc": 0x80, "gicar": 0x81}
MAX_DETAIL_RUNS = 1000
MAX_REJECTION_EXAMPLES = 12
MAX_GAP_EXAMPLES = 64
MAX_WORD_VALUES = 256
UINT32_MASK = 0xFFFFFFFF


class CaptureFormatError(ValueError):
    """The input cannot be interpreted as one supported capture format."""


def valid_frame(source, frame):
    """Return (valid, reason) for the named framing/checksum."""
    if source not in FRAME_LENGTHS:
        return False, "unknown_source"
    if len(frame) != FRAME_LENGTHS[source]:
        return False, "wrong_length"
    if frame[0] != FRAME_HEADERS[source]:
        return False, "wrong_header"
    if any(value > 0x7F for value in frame[1:]):
        return False, "non_7bit_payload"
    if (sum(frame[:-1]) & 0x7F) != frame[-1]:
        return False, "checksum_mismatch"
    return True, None


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _number(value):
    return not isinstance(value, bool) and isinstance(value, (int, float)) and \
        math.isfinite(float(value))


def _word_text(value):
    if isinstance(value, (bytes, bytearray)):
        return " ".join("%02x" % byte for byte in value)
    return str(value)


def _time_span(first, last):
    if not _integer(first) or not _integer(last) or last < first:
        return None
    return last - first


@dataclass
class ByteObservation:
    value: int
    time_us: object
    sequence: object
    runtime_id: object
    offset: object
    observation_id: object


@dataclass
class FrameObservation:
    source: str
    raw: bytes
    time_us: object
    last_time_us: object
    timestamp_observations: int
    sequence_start: object
    sequence_end: object
    runtime_id: object
    byte_offset_start: object
    byte_offset_end: object


class RunTracker:
    """Bounded run aggregates; detailed runs are retained only on request."""

    def __init__(self, value_formatter=None, max_values=MAX_WORD_VALUES,
                 detail_limit=0):
        self.value_formatter = value_formatter or (lambda value: str(value))
        self.max_values = max_values
        self.detail_limit = detail_limit
        self.current_value = None
        self.current_frames = 0
        self.current_start_us = None
        self.current_last_us = None
        self.current_sequence_start = None
        self.current_sequence_end = None
        self.total_runs = 0
        self.total_frames = 0
        self.transitions = 0
        self.first_transition_us = None
        self.last_transition_us = None
        self.initial_value = None
        self.final_value = None
        self.values = OrderedDict()
        self.untracked_runs = 0
        self.untracked_frames = 0
        self.truncated_detail_runs = 0
        self.detail_runs = []

    def observe(self, value, frame):
        at = frame.time_us
        if self.current_frames == 0:
            self._start(value, frame)
            if self.initial_value is None:
                self.initial_value = value
            self.final_value = value
            return
        if value == self.current_value:
            self.current_frames += 1
            self.current_last_us = frame.last_time_us
            self.current_sequence_end = frame.sequence_end
            self.final_value = value
            return
        self._finish("transition")
        self.transitions += 1
        if self.first_transition_us is None:
            self.first_transition_us = at
        self.last_transition_us = at
        self._start(value, frame)
        self.final_value = value

    def _start(self, value, frame):
        self.current_value = value
        self.current_frames = 1
        self.current_start_us = frame.time_us
        self.current_last_us = frame.last_time_us
        self.current_sequence_start = frame.sequence_start
        self.current_sequence_end = frame.sequence_end

    def _finish(self, ended_by):
        if self.current_frames == 0:
            return
        key = self.value_formatter(self.current_value)
        metrics = self.values.get(key)
        if metrics is None and len(self.values) < self.max_values:
            metrics = {"runs": 0, "frames": 0, "max_run_frames": 0,
                       "max_observed_span_us": 0, "first_start_us": None,
                       "last_start_us": None, "gap_ended_runs": 0,
                       "capture_ended_runs": 0}
            self.values[key] = metrics
        self.total_runs += 1
        self.total_frames += self.current_frames
        if metrics is None:
            self.untracked_runs += 1
            self.untracked_frames += self.current_frames
        else:
            metrics["runs"] += 1
            metrics["frames"] += self.current_frames
            metrics["max_run_frames"] = max(metrics["max_run_frames"],
                                             self.current_frames)
            span = _time_span(self.current_start_us, self.current_last_us)
            if span is not None:
                metrics["max_observed_span_us"] = max(
                    metrics["max_observed_span_us"], span)
            if metrics["first_start_us"] is None:
                metrics["first_start_us"] = self.current_start_us
            metrics["last_start_us"] = self.current_start_us
            if ended_by == "gap":
                metrics["gap_ended_runs"] += 1
            elif ended_by == "end_of_capture":
                metrics["capture_ended_runs"] += 1

        if self.detail_limit:
            if len(self.detail_runs) < self.detail_limit:
                self.detail_runs.append({
                    "value": key,
                    "start_us": self.current_start_us,
                    "last_observed_us": self.current_last_us,
                    "observed_span_us": _time_span(self.current_start_us,
                                                    self.current_last_us),
                    "frames": self.current_frames,
                    "sequence_start": self.current_sequence_start,
                    "sequence_end": self.current_sequence_end,
                    "ended_by": ended_by,
                    "right_censored": ended_by != "transition",
                })
            else:
                self.truncated_detail_runs += 1
        self.current_value = None
        self.current_frames = 0
        self.current_start_us = None
        self.current_last_us = None
        self.current_sequence_start = None
        self.current_sequence_end = None

    def break_stream(self, reason="gap"):
        self._finish("end_of_capture" if reason == "end_of_capture" else "gap")

    def finish(self):
        self._finish("end_of_capture")

    def summary(self):
        result = {
            "run_count": self.total_runs,
            "frame_count": self.total_frames,
            "transitions": self.transitions,
            "first_transition_us": self.first_transition_us,
            "last_transition_us": self.last_transition_us,
            "initial_value": self.value_formatter(self.initial_value)
                if self.initial_value is not None else None,
            "final_value": self.value_formatter(self.final_value)
                if self.final_value is not None else None,
            "values": dict(self.values),
            "untracked_value_runs": self.untracked_runs,
            "untracked_value_frames": self.untracked_frames,
            "tracked_value_limit": self.max_values,
        }
        if self.detail_limit:
            result["detail_runs"] = self.detail_runs
            result["detail_runs_truncated"] = self.truncated_detail_runs
        return result


class BoundedCounts:
    """Keep a fixed number of exact value counts for unbounded input streams."""

    def __init__(self, limit=MAX_WORD_VALUES, pinned=()):
        self.limit = limit
        self.counts = OrderedDict((key, 0) for key in pinned)
        self.total = 0
        self.untracked_frames = 0

    def add(self, value):
        self.total += 1
        if value in self.counts:
            self.counts[value] += 1
        elif len(self.counts) < self.limit:
            self.counts[value] = 1
        else:
            self.untracked_frames += 1

    def summary(self, formatter=_word_text):
        return {
            "frame_count": self.total,
            "value_counts": {formatter(key): count for key, count in self.counts.items()
                             if count},
            "distinct_values_lower_bound": len(self.counts) +
                (1 if self.untracked_frames else 0),
            "untracked_frames": self.untracked_frames,
            "tracked_value_limit": self.limit,
        }


class StreamSummary:
    def __init__(self, source, detail_selector, detail_limit, window_us):
        self.source = source
        self.frame_length = FRAME_LENGTHS[source]
        self.window_us = window_us
        self.frames_in_window = 0
        self.byte_values = [Counter() for _ in range(self.frame_length)]
        self.bit_runs = {}
        for byte_index in range(1, self.frame_length - 1):
            for bit in range(8):
                selected = detail_selector == (source, "bit", byte_index, bit)
                self.bit_runs[(byte_index, bit)] = RunTracker(
                    max_values=2, detail_limit=detail_limit if selected else 0)
        self.segment_breaks = 0
        if source == "lcc":
            self.raw_word_counts = BoundedCounts(
                pinned=(bytes((0x00, 0x17, 0x00),), bytes((0x00, 0x1F, 0x00),)))
            self.masked_word_counts = BoundedCounts(
                pinned=(bytes((0x00, 0x17, 0x00),),))
            self.raw_word_runs = RunTracker(
                _word_text, detail_limit=detail_limit
                if detail_selector == ("lcc", "raw_word") else 0)
            self.masked_word_runs = RunTracker(
                _word_text, detail_limit=detail_limit
                if detail_selector == ("lcc", "masked_word") else 0)
            self.baseword_runs = RunTracker(
                detail_limit=detail_limit
                if detail_selector == ("lcc", "baseword") else 0)
        else:
            self.flag_10_runs = RunTracker(
                max_values=2, detail_limit=detail_limit
                if detail_selector == ("gicar", "flag_10") else 0)

    def _in_window(self, frame):
        if self.window_us is None:
            return True
        if frame.time_us is None:
            return False
        start, end = self.window_us
        return (start is None or frame.time_us >= start) and \
            (end is None or frame.time_us <= end)

    def observe(self, frame):
        if not self._in_window(frame):
            return
        self.frames_in_window += 1
        raw = frame.raw
        for index, value in enumerate(raw):
            self.byte_values[index][value] += 1
        for (byte_index, bit), tracker in self.bit_runs.items():
            tracker.observe((raw[byte_index] >> bit) & 1, frame)
        if self.source == "lcc":
            raw_word = raw[1:4]
            masked_word = bytes((raw[1], raw[2] & 0xF7, raw[3]))
            self.raw_word_counts.add(raw_word)
            self.masked_word_counts.add(masked_word)
            self.raw_word_runs.observe(raw_word, frame)
            self.masked_word_runs.observe(masked_word, frame)
            self.baseword_runs.observe(
                masked_word == bytes((0x00, 0x17, 0x00)), frame)
        else:
            self.flag_10_runs.observe(bool(raw[1] & 0x10), frame)

    def break_stream(self, reason="gap"):
        self.segment_breaks += 1
        for tracker in self.bit_runs.values():
            tracker.break_stream(reason)
        if self.source == "lcc":
            self.raw_word_runs.break_stream(reason)
            self.masked_word_runs.break_stream(reason)
            self.baseword_runs.break_stream(reason)
        else:
            self.flag_10_runs.break_stream(reason)

    def finish(self):
        for tracker in self.bit_runs.values():
            tracker.finish()
        if self.source == "lcc":
            self.raw_word_runs.finish()
            self.masked_word_runs.finish()
            self.baseword_runs.finish()
        else:
            self.flag_10_runs.finish()

    def summary(self):
        bit_summaries = []
        for (byte_index, bit), tracker in self.bit_runs.items():
            summary = tracker.summary()
            values = summary["values"]
            set_value = values.get("1", {})
            clear_value = values.get("0", {})
            bit_result = {
                "byte_index": byte_index,
                "bit": bit,
                "set_frames": set_value.get("frames", 0),
                "clear_frames": clear_value.get("frames", 0),
                "transitions": summary["transitions"],
                "set_runs": set_value.get("runs", 0),
                "clear_runs": clear_value.get("runs", 0),
                "max_set_run_frames": set_value.get("max_run_frames", 0),
                "max_clear_run_frames": clear_value.get("max_run_frames", 0),
                "max_set_observed_span_us": set_value.get("max_observed_span_us", 0),
                "max_clear_observed_span_us": clear_value.get("max_observed_span_us", 0),
                "first_transition_us": summary["first_transition_us"],
                "last_transition_us": summary["last_transition_us"],
            }
            if "detail_runs" in summary:
                bit_result["detail_runs"] = summary["detail_runs"]
                bit_result["detail_runs_truncated"] = summary["detail_runs_truncated"]
            bit_summaries.append(bit_result)
        result = {
            "source": self.source,
            "frame_length": self.frame_length,
            "summary_frame_count": self.frames_in_window,
            "bit_scope": "payload bytes only; header and checksum excluded",
            "byte_value_sets": [
                {"byte_index": index,
                 "value_counts": {"%02x" % value: count
                                  for value, count in sorted(counter.items())}}
                for index, counter in enumerate(self.byte_values)
            ],
            "payload_bit_summaries": bit_summaries,
            "stream_segment_breaks": self.segment_breaks,
        }
        if self.source == "lcc":
            raw_counts = self.raw_word_counts.summary()
            masked_counts = self.masked_word_counts.summary()
            raw_runs = self.raw_word_runs.summary()
            masked_runs = self.masked_word_runs.summary()
            raw_key_17 = "00 17 00"
            raw_key_1f = "00 1f 00"
            result["control_words"] = {
                "payload_byte_indexes": [1, 2, 3],
                "raw_distinct_word_counts": raw_counts,
                "raw_run_summary": raw_runs,
                "heater_masked_byte_2": "B & 0xf7",
                "heater_masked_distinct_word_counts": masked_counts,
                "heater_masked_run_summary": masked_runs,
                "baseword_00_17_00": {
                    "raw_00_17_00_frames": raw_counts["value_counts"].get(raw_key_17, 0),
                    "raw_00_1f_00_frames": raw_counts["value_counts"].get(raw_key_1f, 0),
                    "raw_00_17_00_runs": raw_runs["values"].get(raw_key_17, {}),
                    "raw_00_1f_00_runs": raw_runs["values"].get(raw_key_1f, {}),
                    "heater_masked_00_17_00_frames":
                        masked_counts["value_counts"].get(raw_key_17, 0),
                    "heater_masked_00_17_00_runs":
                        masked_runs["values"].get(raw_key_17, {}),
                    "heater_masked_occupancy_runs": self.baseword_runs.summary(),
                },
            }
        else:
            flag = self.flag_10_runs.summary()
            set_stats = flag["values"].get("True", {})
            result["gicar_flag_0x10_observation"] = {
                "byte_index": 1,
                "bit": 4,
                "set_frames": set_stats.get("frames", 0),
                "active_runs": set_stats.get("runs", 0),
                "transitions": flag["transitions"],
                "first_transition_us": flag["first_transition_us"],
                "last_transition_us": flag["last_transition_us"],
                "run_summary": flag,
            }
        return result


class StreamQuality:
    def __init__(self, source):
        self.source = source
        self.input_bytes = 0
        self.valid_frames = 0
        self.frame_attempts = 0
        self.checksum_rejects = 0
        self.payload_rejects = 0
        self.noise_bytes = 0
        self.rejected_bytes = 0
        self.partial_tails = 0
        self.partial_tail_bytes = 0
        self.malformed_hex_bytes = 0
        self.malformed_hex_nibbles = 0
        self.invalid_timestamps = 0
        self.offset_gaps = 0
        self.stream_discontinuities = 0
        self.overlap_chunks = 0
        self.duplicate_bytes_skipped = 0
        self.first_frame = None
        self.last_frame = None
        self.gap_examples = []
        self.rejection_examples = []

    @staticmethod
    def _frame_range(frame):
        return {
            "observed_at_us": frame.time_us,
            "last_byte_observed_at_us": frame.last_time_us,
            "timestamp_observations": frame.timestamp_observations,
            "byte_offset_start": frame.byte_offset_start,
            "byte_offset_end_exclusive": frame.byte_offset_end,
            "sequence_start": frame.sequence_start,
            "sequence_end": frame.sequence_end,
            "runtime_id": frame.runtime_id,
        }

    def valid_frame(self, frame):
        self.valid_frames += 1
        endpoint = self._frame_range(frame)
        if self.first_frame is None:
            self.first_frame = endpoint
        self.last_frame = endpoint

    def gap(self, item):
        self.stream_discontinuities += 1
        if "expected_offset" in item or "actual_offset" in item:
            self.offset_gaps += 1
        if len(self.gap_examples) < MAX_GAP_EXAMPLES:
            self.gap_examples.append(item)

    def reject_example(self, item):
        if len(self.rejection_examples) < MAX_REJECTION_EXAMPLES:
            self.rejection_examples.append(item)

    def summary(self):
        return {
            "source": self.source,
            "input_bytes": self.input_bytes,
            "valid_frames": self.valid_frames,
            "frame_range": {"first": self.first_frame, "last": self.last_frame},
            "frame_attempts": self.frame_attempts,
            "checksum_rejects": self.checksum_rejects,
            "payload_rejects": self.payload_rejects,
            "noise_bytes": self.noise_bytes,
            "rejected_bytes": self.rejected_bytes,
            "partial_tails": self.partial_tails,
            "partial_tail_bytes": self.partial_tail_bytes,
            "malformed_hex_bytes": self.malformed_hex_bytes,
            "malformed_hex_nibbles": self.malformed_hex_nibbles,
            "invalid_timestamps": self.invalid_timestamps,
            "offset_gaps": self.offset_gaps,
            "stream_discontinuities": self.stream_discontinuities,
            "overlap_chunks": self.overlap_chunks,
            "duplicate_bytes_skipped": self.duplicate_bytes_skipped,
            "gap_examples": self.gap_examples,
            "rejection_examples": self.rejection_examples,
        }


class FrameAssembler:
    def __init__(self, source, quality, on_frame, on_break):
        self.source = source
        self.length = FRAME_LENGTHS[source]
        self.header = FRAME_HEADERS[source]
        self.quality = quality
        self.on_frame = on_frame
        self.on_break = on_break
        self.buffer = []
        self.in_noise = False

    def feed(self, sample):
        self.quality.input_bytes += 1
        value = sample.value
        if not self.buffer:
            if value == self.header:
                self.buffer = [sample]
                self.quality.frame_attempts += 1
                self.in_noise = False
            else:
                self.quality.noise_bytes += 1
                self.quality.rejected_bytes += 1
                if not self.in_noise:
                    self.on_break(self.source, "unframed_byte")
                    self.in_noise = True
                return
        else:
            if value > 0x7F:
                self._reject("unexpected_header_or_non_7bit", self.buffer)
                self.on_break(self.source, "invalid_frame")
                self.buffer = []
                self.in_noise = False
                if value == self.header:
                    self.buffer = [sample]
                    self.quality.frame_attempts += 1
                else:
                    self.quality.rejected_bytes += 1
                return
            self.buffer.append(sample)
        if len(self.buffer) == self.length:
            frame = bytes(item.value for item in self.buffer)
            valid, reason = valid_frame(self.source, frame)
            if valid:
                observation = self._frame(frame)
                self.quality.valid_frame(observation)
                self.on_frame(observation)
            else:
                self._reject(reason or "invalid_frame", self.buffer)
                self.on_break(self.source, reason or "invalid_frame")
            self.buffer = []
            self.in_noise = False

    def _frame(self, raw):
        samples = self.buffer
        times = [item.time_us for item in samples if _integer(item.time_us)]
        time_values = {item.time_us for item in samples if _integer(item.time_us)}
        offsets = [item.offset for item in samples if _integer(item.offset)]
        sequences = [item.sequence for item in samples if _integer(item.sequence)]
        runtimes = [item.runtime_id for item in samples if item.runtime_id is not None]
        return FrameObservation(
            source=self.source,
            raw=raw,
            time_us=times[0] if times else None,
            last_time_us=times[-1] if times else None,
            timestamp_observations=len(time_values),
            sequence_start=sequences[0] if sequences else None,
            sequence_end=sequences[-1] if sequences else None,
            runtime_id=runtimes[0] if runtimes else None,
            byte_offset_start=offsets[0] if offsets else None,
            byte_offset_end=offsets[-1] + 1 if offsets else None,
        )

    def _reject(self, reason, samples):
        self.quality.rejected_bytes += len(samples)
        if reason == "checksum_mismatch":
            self.quality.checksum_rejects += 1
        else:
            self.quality.payload_rejects += 1
        if samples:
            self.quality.reject_example({
                "reason": reason,
                "byte_offset_start": samples[0].offset,
                "sequence_start": samples[0].sequence,
                "observed_at_us": samples[0].time_us,
                "hex": bytes(item.value for item in samples).hex(),
            })

    def break_stream(self, reason):
        if self.buffer:
            self.quality.partial_tails += 1
            self.quality.partial_tail_bytes += len(self.buffer)
            self.quality.reject_example({
                "reason": "partial_tail_%s" % reason,
                "byte_offset_start": self.buffer[0].offset,
                "sequence_start": self.buffer[0].sequence,
                "observed_at_us": self.buffer[0].time_us,
                "hex": bytes(item.value for item in self.buffer).hex(),
            })
            self.buffer = []
        self.in_noise = False
        self.on_break(self.source, reason)


class CaptureAnalyzer:
    def __init__(self, label, detail_selector=None, window_ms=None,
                 detail_limit=0):
        self.label = label
        self.detail_selector = detail_selector
        self.window_ms = window_ms
        self.window_us = None if window_ms is None else tuple(
            None if value is None else int(value * 1000) for value in window_ms)
        self.detail_limit = detail_limit
        self.quality = {source: StreamQuality(source) for source in FRAME_LENGTHS}
        self.streams = {source: StreamSummary(source, detail_selector,
                                              detail_limit, self.window_us)
                        for source in FRAME_LENGTHS}
        self.assemblers = {
            source: FrameAssembler(source, self.quality[source],
                                   self._frame, self._break_stream)
            for source in FRAME_LENGTHS
        }
        self.format = None
        self.metadata = {}
        self.chunk_count = 0
        self.record_count = 0
        self.generated_records = 0
        self.generated_bytes = Counter()
        self.mirrored_records = 0
        self.invalid_records = 0
        self.global_gaps = []
        self.runtime_ids = OrderedDict()
        self.runtime_ids_truncated = False
        self.explicit_gaps = []
        self.explicit_gap_unlocated = 0
        self._last_sequence = None
        self._runtime_id = None
        self._next_offset = {source: None for source in FRAME_LENGTHS}
        self._legacy_unlocated_sources = set()

    def _frame(self, frame):
        self.streams[frame.source].observe(frame)

    def _break_stream(self, source, reason):
        self.streams[source].break_stream(reason)

    def break_all(self, reason, details=None):
        for assembler in self.assemblers.values():
            assembler.break_stream(reason)
        if len(self.global_gaps) < MAX_GAP_EXAMPLES:
            item = {"reason": reason}
            if details:
                item.update(details)
            self.global_gaps.append(item)

    def finish(self):
        for source, assembler in self.assemblers.items():
            assembler.break_stream("end_of_capture")
            self.streams[source].finish()

    def _remember_runtime(self, runtime_id):
        if runtime_id is None or runtime_id in self.runtime_ids:
            return
        if len(self.runtime_ids) < 16:
            self.runtime_ids[runtime_id] = None
        else:
            self.runtime_ids_truncated = True

    def _legacy_gap_hint(self, gap):
        if not isinstance(gap, dict):
            self.explicit_gap_unlocated += 1
            self._legacy_unlocated_sources.update(FRAME_LENGTHS)
            self.explicit_gaps.append({"unlocated": True, "type": type(gap).__name__})
            return None
        source = gap.get("source")
        if source not in FRAME_LENGTHS:
            source = None
        offset = None
        for key in ("resume_offset", "next_offset", "after_offset", "actual_offset",
                    "start_offset", "byte_offset", "offset"):
            if _integer(gap.get(key)):
                offset = gap[key]
                break
        time_ms = None
        for key in ("relative_ms", "time_ms", "elapsed_ms", "at_ms"):
            if _number(gap.get(key)):
                time_ms = float(gap[key])
                break
        if source is None or (offset is None and time_ms is None):
            self.explicit_gap_unlocated += 1
            self._legacy_unlocated_sources.update(
                FRAME_LENGTHS if source is None else (source,))
            self.explicit_gaps.append({"unlocated": True,
                                      "source": source,
                                      "known_keys": sorted(gap.keys())[:16]})
            return None
        selected = {key: gap[key] for key in
                    ("reason", "source", "expected_offset", "actual_offset",
                     "start_offset", "end_offset", "offset", "time_ms",
                     "relative_ms") if key in gap}
        self.explicit_gaps.append({"unlocated": False, **selected})
        return {"source": source, "offset": offset, "time_ms": time_ms,
                "fired": False}

    @staticmethod
    def _decode_hex_bytes(hex_data):
        if not isinstance(hex_data, str):
            return [], 0, 0
        result = []
        malformed = 0
        for index in range(0, len(hex_data) - 1, 2):
            pair = hex_data[index:index + 2]
            if re.fullmatch(r"[0-9a-fA-F]{2}", pair):
                result.append(int(pair, 16))
            else:
                result.append(None)
                malformed += 1
        trailing_nibbles = len(hex_data) & 1
        return result, malformed, trailing_nibbles

    def _feed_chunk_bytes(self, source, values, time_us, observation_id,
                          offset, sequence=None, runtime_id=None):
        quality = self.quality[source]
        assembler = self.assemblers[source]
        for index, value in enumerate(values):
            byte_offset = None if offset is None else offset + index
            if value is None:
                quality.input_bytes += 1
                quality.malformed_hex_bytes += 1
                quality.rejected_bytes += 1
                assembler.break_stream("malformed_hex")
                continue
            assembler.feed(ByteObservation(
                value=value,
                time_us=time_us,
                sequence=sequence,
                runtime_id=runtime_id,
                offset=byte_offset,
                observation_id=observation_id,
            ))

    def break_source(self, source, reason, details=None):
        self.assemblers[source].break_stream(reason)
        if details:
            self.quality[source].gap({"reason": reason, **details})

    def add_legacy(self, data):
        if not isinstance(data, dict) or not isinstance(data.get("chunks"), list):
            raise CaptureFormatError("legacy input must have a chunks list")
        self.format = "legacy_ram_json"
        self.metadata = {key: data[key] for key in ("label", "start", "stop", "mark")
                         if key in data}
        gaps = data.get("gaps", [])
        if not isinstance(gaps, list):
            raise CaptureFormatError("legacy gaps must be a list")
        gap_hints = [hint for gap in gaps
                     if (hint := self._legacy_gap_hint(gap)) is not None]
        force_chunk_break = bool(self._legacy_unlocated_sources)
        for chunk_index, row in enumerate(data["chunks"]):
            self.chunk_count += 1
            if not isinstance(row, list) or len(row) != 4:
                self.invalid_records += 1
                self.break_all("malformed_legacy_chunk", {"chunk_index": chunk_index})
                continue
            time_ms, source, offset, hex_data = row
            if source not in FRAME_LENGTHS or not _integer(offset) or offset < 0:
                self.invalid_records += 1
                self.break_all("malformed_legacy_chunk", {"chunk_index": chunk_index})
                continue
            if not _number(time_ms):
                time_us = None
                self.quality[source].invalid_timestamps += 1
            else:
                time_us = int(float(time_ms) * 1000)
            values, _, trailing_nibbles = self._decode_hex_bytes(hex_data)
            if not isinstance(hex_data, str):
                self.invalid_records += 1
                self.break_all("invalid_legacy_hex", {"chunk_index": chunk_index,
                                                       "source": source})
                continue
            if not isinstance(hex_data, str):
                self.invalid_records += 1
                self.break_all("invalid_legacy_hex", {"chunk_index": chunk_index,
                                                       "source": source})
                continue

            # Byte offsets are per received source and make tail overlap or loss
            # observable. Unknown discontinuities reset that source's parser.
            expected = self._next_offset[source]
            feed_offset = offset
            if expected is not None and offset != expected:
                if offset > expected:
                    gap = {"source": source, "reason": "byte_offset_discontinuity",
                           "expected_offset": expected,
                           "actual_offset": offset,
                           "missing_bytes": offset - expected}
                else:
                    gap = {"source": source, "reason": "byte_offset_overlap",
                           "expected_offset": expected,
                           "actual_offset": offset,
                           "overlap_bytes": expected - offset}
                    self.quality[source].overlap_chunks += 1
                self.quality[source].gap(gap)
                self.break_source(source, "legacy_byte_offset_discontinuity")
                if offset < expected:
                    overlap = min(expected - offset, len(values))
                    self.quality[source].duplicate_bytes_skipped += overlap
                    values = values[overlap:]
                    feed_offset += overlap

            for hint in gap_hints:
                if hint["fired"]:
                    continue
                if hint["source"] != source:
                    continue
                reached = (hint["offset"] is not None and offset >= hint["offset"]) or \
                    (hint["time_ms"] is not None and _number(time_ms) and
                     float(time_ms) >= hint["time_ms"])
                if reached:
                    gap_details = {"source": source, "offset": offset,
                                   "time_ms": time_ms}
                    self.quality[source].gap(gap_details)
                    self.break_source(source, "declared_legacy_gap")
                    hint["fired"] = True

            self._feed_chunk_bytes(source, values, time_us, chunk_index, feed_offset)
            if trailing_nibbles:
                self.quality[source].malformed_hex_nibbles += trailing_nibbles
                self.break_source(source, "odd_legacy_hex_tail",
                                  {"chunk_index": chunk_index})
            chunk_end = offset + (len(hex_data) // 2)
            previous_end = self._next_offset[source]
            self._next_offset[source] = chunk_end if previous_end is None else \
                max(previous_end, chunk_end)
            if force_chunk_break and source in self._legacy_unlocated_sources:
                # An unlocated explicit gap is deliberately conservative: no
                # parser or transition run is joined across a chunk boundary.
                self.break_source(source, "unlocated_declared_gap",
                                  {"chunk_index": chunk_index})
        for hint in gap_hints:
            if not hint["fired"]:
                source = hint["source"]
                self.quality[source].gap({
                    "source": source, "offset": hint["offset"],
                    "time_ms": hint["time_ms"], "reason": "unmatched_declared_gap"})
                self.break_source(source, "unmatched_declared_gap")

    def add_native_jsonl(self, path):
        self.format = "native_jsonl"
        previous_sequence = None
        previous_runtime = None
        try:
            source_file = open(path, "r", encoding="utf-8")
        except OSError:
            raise
        with source_file:
            for line_number, line in enumerate(source_file, 1):
                if not line.strip():
                    continue
                self.record_count += 1
                try:
                    record = json.loads(line)
                except (ValueError, TypeError):
                    self.invalid_records += 1
                    self.break_all("malformed_native_json", {"line": line_number})
                    previous_sequence = None
                    previous_runtime = None
                    continue
                if not isinstance(record, dict):
                    self.invalid_records += 1
                    self.break_all("non_object_native_record", {"line": line_number})
                    previous_sequence = None
                    previous_runtime = None
                    continue
                sequence = record.get("sequence")
                runtime_id = record.get("runtime_id")
                if not _integer(sequence) or not 0 <= sequence <= UINT32_MASK:
                    self.invalid_records += 1
                    self.break_all("invalid_native_sequence", {"line": line_number})
                    previous_sequence = None
                    previous_runtime = None
                    continue
                if not isinstance(runtime_id, str) or not runtime_id:
                    self.invalid_records += 1
                    self.break_all("missing_native_runtime_identity", {
                        "line": line_number, "sequence": sequence})
                    previous_sequence = sequence
                    previous_runtime = None
                    continue
                self._remember_runtime(runtime_id)
                if previous_runtime is not None and runtime_id != previous_runtime:
                    self.break_all("runtime_boundary", {
                        "line": line_number, "previous_runtime_id": previous_runtime,
                        "runtime_id": runtime_id})
                    previous_sequence = None
                if previous_sequence is not None:
                    delta = (sequence - previous_sequence) & UINT32_MASK
                    if delta != 1:
                        details = {"line": line_number,
                                   "expected_sequence": (previous_sequence + 1) & UINT32_MASK,
                                   "actual_sequence": sequence}
                        if 1 < delta < 0x80000000:
                            details["missing_records"] = delta - 1
                            reason = "native_global_sequence_gap"
                        else:
                            details["missing_records"] = None
                            reason = "native_sequence_duplicate_or_out_of_order"
                        self.break_all(reason, details)
                previous_sequence = sequence
                previous_runtime = runtime_id

                origin = record.get("origin")
                source = record.get("source")
                direction = record.get("direction")
                expected_direction = {
                    "lcc": "lcc_to_gicar",
                    "gicar": "gicar_to_lcc",
                }.get(source)
                if expected_direction is None:
                    self.invalid_records += 1
                    self.break_all("unknown_native_source", {
                        "line": line_number, "sequence": sequence,
                        "source": source})
                    continue
                if direction != expected_direction:
                    self.invalid_records += 1
                    self.break_all("native_direction_source_mismatch", {
                        "line": line_number, "sequence": sequence,
                        "source": source, "direction": direction,
                        "expected_direction": expected_direction})
                    continue
                if origin == "generated":
                    self.generated_records += 1
                    raw_hex = record.get("hex", "")
                    self.generated_bytes[source] += len(raw_hex) // 2 \
                        if isinstance(raw_hex, str) else 0
                    continue
                if origin != "mirrored":
                    self.invalid_records += 1
                    self.break_all("unknown_native_origin", {
                        "line": line_number, "sequence": sequence,
                        "origin": origin})
                    continue
                hex_data = record.get("hex")
                values, malformed, trailing = self._decode_hex_bytes(hex_data)
                if not isinstance(hex_data, str) or malformed or trailing:
                    self.invalid_records += 1
                    self._feed_chunk_bytes(source, values, record.get("elapsed_us"),
                                           sequence, None, sequence, runtime_id)
                    self.break_source(source, "malformed_native_hex", {
                        "line": line_number, "sequence": sequence})
                    continue
                declared_length = record.get("length")
                if _integer(declared_length) and declared_length != len(values):
                    self.invalid_records += 1
                    self.break_source(source, "native_length_mismatch", {
                        "line": line_number, "sequence": sequence,
                        "declared_length": declared_length,
                        "hex_length": len(values)})
                    continue
                self.mirrored_records += 1
                elapsed_us = record.get("elapsed_us")
                if not _integer(elapsed_us) or elapsed_us < 0:
                    self.quality[source].invalid_timestamps += 1
                    elapsed_us = None
                self._feed_chunk_bytes(source, values, elapsed_us,
                                       sequence, None, sequence, runtime_id)

    def report(self):
        self.finish()
        streams = {source: self.quality[source].summary()
                   for source in FRAME_LENGTHS}
        return {
            "schema": "coffee-steam-indicator-analysis-v2",
            "capture": self.label,
            "format": self.format,
            "observations": {
                "chunks": self.chunk_count if self.format == "legacy_ram_json" else None,
                "native_records": self.record_count if self.format == "native_jsonl" else None,
                "mirrored_records": self.mirrored_records if self.format == "native_jsonl" else None,
                "generated_records": self.generated_records if self.format == "native_jsonl" else None,
                "generated_bytes_by_source": dict(self.generated_bytes),
                "runtime_ids_sample": list(self.runtime_ids.keys()),
                "runtime_id_samples_truncated": self.runtime_ids_truncated,
                "timing_basis": "first-byte chunk/record observation time; no wire-time interpolation",
            },
            "capture_metadata": self.metadata,
            "analysis_window_ms": None if self.window_ms is None else list(self.window_ms),
            "quality": {
                "invalid_records": self.invalid_records,
                "global_discontinuities": self.global_gaps,
                "global_discontinuities_truncated": len(self.global_gaps) >= MAX_GAP_EXAMPLES,
                "declared_gap_records": len(self.explicit_gaps),
                "declared_gap_unlocated": self.explicit_gap_unlocated,
                "declared_gap_examples": self.explicit_gaps[:MAX_GAP_EXAMPLES],
                "streams": streams,
            },
            "fields": {source: self.streams[source].summary()
                       for source in FRAME_LENGTHS},
            "interpretation": "observations_only; no persistent mode is inferred",
        }


def parse_detail_selector(value):
    if value is None:
        return None
    if value == "lcc.word":
        return ("lcc", "raw_word")
    if value == "lcc.masked":
        return ("lcc", "masked_word")
    if value == "lcc.baseword":
        return ("lcc", "baseword")
    if value == "gicar.flag_0x10":
        return ("gicar", "flag_10")
    match = re.fullmatch(r"(lcc|gicar)\.bit:(\d+):(\d+)", value)
    if not match:
        raise ValueError("detail must be lcc.word, lcc.masked, lcc.baseword, "
                         "gicar.flag_0x10, or SOURCE.bit:BYTE_INDEX:BIT")
    source, byte_text, bit_text = match.groups()
    byte_index, bit = int(byte_text), int(bit_text)
    if not 0 < byte_index < FRAME_LENGTHS[source] - 1 or not 0 <= bit <= 7:
        raise ValueError("detail byte index must select payload; bit must be 0..7")
    return (source, "bit", byte_index, bit)


def parse_window(start_ms=None, end_ms=None):
    if start_ms is None and end_ms is None:
        return None
    if start_ms is not None and not _number(start_ms):
        raise ValueError("window start must be finite")
    if end_ms is not None and not _number(end_ms):
        raise ValueError("window end must be finite")
    if start_ms is not None and end_ms is not None and start_ms > end_ms:
        raise ValueError("window start must not follow window end")
    return (None if start_ms is None else float(start_ms),
            None if end_ms is None else float(end_ms))


def analyze_capture(source, capture_format="auto", detail=None,
                    window_ms=None, max_detail_runs=MAX_DETAIL_RUNS):
    """Analyze one legacy capture object/path or native JSONL path.

    `window_ms` filters field aggregates while the complete input is still
    validated. Call repeatedly with different windows to compare observations.
    """
    if not _integer(max_detail_runs) or not 1 <= max_detail_runs <= 10000:
        raise ValueError("max_detail_runs must be from 1 to 10000")
    selector = parse_detail_selector(detail)
    if window_ms is not None:
        if not isinstance(window_ms, (tuple, list)) or len(window_ms) != 2:
            raise ValueError("window_ms must be a (start_ms, end_ms) pair")
        window_ms = parse_window(window_ms[0], window_ms[1])
    if isinstance(source, dict):
        capture_data = source
        label = str(source.get("label") or "legacy-capture")
        capture_path = None
        selected_format = "legacy"
    else:
        capture_path = Path(source)
        label = str(capture_path)
        if capture_format == "auto":
            selected_format = "native_jsonl" if capture_path.suffix.lower() in \
                (".jsonl", ".ndjson") else "legacy"
        elif capture_format in ("native", "native_jsonl"):
            selected_format = "native_jsonl"
        elif capture_format in ("legacy", "legacy_ram_json"):
            selected_format = "legacy"
        else:
            raise ValueError("capture_format must be auto, legacy, or native_jsonl")
        capture_data = None
    analyzer = CaptureAnalyzer(label, selector, window_ms, max_detail_runs)
    if selected_format == "legacy":
        if capture_data is None:
            try:
                capture_data = json.loads(capture_path.read_text(encoding="utf-8"))
            except (OSError, UnicodeError, ValueError) as exc:
                raise CaptureFormatError("cannot read legacy JSON capture: %s" % exc) from exc
        analyzer.add_legacy(capture_data)
    else:
        if capture_path is None:
            raise CaptureFormatError("native JSONL input must be a path")
        analyzer.add_native_jsonl(capture_path)
    return analyzer.report()


def analyze_captures(sources, **options):
    """Return summaries for several captures; callers can compare fields/windows."""
    return [analyze_capture(source, **options) for source in sources]


def compare_capture_summaries(reports):
    """Produce a compact, mode-agnostic side-by-side observation table."""
    result = {"capture_count": len(reports), "captures": []}
    for report in reports:
        streams = report.get("quality", {}).get("streams", {})
        fields = report.get("fields", {})
        lcc_words = fields.get("lcc", {}).get("control_words", {})
        gicar_flag = fields.get("gicar", {}).get("gicar_flag_0x10_observation", {})
        result["captures"].append({
            "capture": report.get("capture"),
            "format": report.get("format"),
            "analysis_window_ms": report.get("analysis_window_ms"),
            "valid_frames": {source: streams.get(source, {}).get("valid_frames", 0)
                             for source in FRAME_LENGTHS},
            "offset_gaps": {source: streams.get(source, {}).get("offset_gaps", 0)
                             for source in FRAME_LENGTHS},
            "lcc_raw_words": lcc_words.get("raw_distinct_word_counts", {})
                .get("value_counts", {}),
            "lcc_heater_masked_words": lcc_words.get(
                "heater_masked_distinct_word_counts", {}).get("value_counts", {}),
            "lcc_00_17_00": lcc_words.get(
                "baseword_00_17_00", {}),
            "gicar_flag_0x10_observation": gicar_flag,
        })
    return result


def _build_argument_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", nargs="+", type=Path,
                        help="legacy capture.json or native JSONL file(s)")
    parser.add_argument("--format", dest="capture_format", default="auto",
                        choices=("auto", "legacy", "native_jsonl"),
                        help="override suffix-based format detection")
    parser.add_argument("--detail", help="retain bounded runs for one field: "
                        "lcc.word, lcc.masked, lcc.baseword, gicar.flag_0x10, "
                        "or SOURCE.bit:BYTE_INDEX:BIT")
    parser.add_argument("--window-start-ms", type=float,
                        help="include frame observations at or after this ms value")
    parser.add_argument("--window-end-ms", type=float,
                        help="include frame observations at or before this ms value")
    parser.add_argument("--max-detail-runs", type=int, default=MAX_DETAIL_RUNS,
                        help="maximum retained detail runs (default: 1000)")
    return parser


def main(argv=None):
    parser = _build_argument_parser()
    args = parser.parse_args(argv)
    try:
        window = parse_window(args.window_start_ms, args.window_end_ms)
        reports = analyze_captures(
            args.captures, capture_format=args.capture_format, detail=args.detail,
            window_ms=window, max_detail_runs=args.max_detail_runs)
        value = reports[0] if len(reports) == 1 else {
            "schema": "coffee-steam-indicator-comparison-v2",
            "captures": reports,
            "comparison": compare_capture_summaries(reports),
            "interpretation": "observations_only; no persistent mode is inferred",
        }
        print(json.dumps(value, indent=2, sort_keys=True))
        return 0
    except (CaptureFormatError, OSError, UnicodeError, ValueError) as exc:
        print("analysis failed: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
