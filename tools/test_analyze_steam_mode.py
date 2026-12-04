"""Focused offline witnesses for captured-byte framing and steam observations."""
import json
from pathlib import Path
import tempfile
import unittest

from tools.analyze_steam_mode import (analyze_capture, analyze_captures,
                                      compare_capture_summaries, valid_frame)


ROOT = Path(__file__).resolve().parents[1]


def lcc_frame(a=0, b=0, c=0, bad_checksum=False):
    frame = bytearray((0x80, a, b, c, 0))
    frame[-1] = sum(frame[:-1]) & 0x7f
    if bad_checksum:
        frame[-1] ^= 1
    return bytes(frame)


def gicar_frame(flags=0):
    frame = bytearray(18)
    frame[0] = 0x81
    frame[1] = flags
    frame[8:11] = bytes((2, 0x55, 0x7f))
    frame[-1] = sum(frame[:-1]) & 0x7f
    return bytes(frame)


def legacy(chunks, gaps=None, label="test"):
    return {"label": label, "chunks": chunks, "gaps": [] if gaps is None else gaps}


def native_row(sequence, source, payload, elapsed_us, origin="mirrored",
               runtime_id="runtime-a", direction=None):
    if direction is None:
        direction = "lcc_to_gicar" if source == "lcc" else "gicar_to_lcc"
    return {"sequence": sequence, "source": source, "hex": payload.hex(),
            "length": len(payload), "elapsed_us": elapsed_us,
            "direction": direction, "origin": origin, "runtime_id": runtime_id}


class SteamIndicatorAnalysisTests(unittest.TestCase):
    def test_legacy_validation_resynchronization_cross_chunk_frames_and_ranges(self):
        first = lcc_frame(0, 0x17, 0)
        second = lcc_frame(0, 0x1f, 0)
        bad = lcc_frame(0, 0x07, 0, bad_checksum=True)
        third = lcc_frame(0, 0x07, 0)
        gicar = gicar_frame()
        report = analyze_capture(legacy([
            [10, "lcc", 100, (first + second[:2]).hex()],
            [11, "lcc", 107, (second[2:] + bad + third).hex()],
            [10, "gicar", 900, gicar.hex()],
        ]))
        streams = report["quality"]["streams"]
        self.assertEqual(streams["lcc"]["valid_frames"], 3)
        self.assertEqual(streams["gicar"]["valid_frames"], 1)
        self.assertEqual(streams["lcc"]["checksum_rejects"], 1)
        self.assertEqual(streams["lcc"]["frame_range"]["first"]["byte_offset_start"], 100)
        self.assertEqual(streams["lcc"]["frame_range"]["last"]["byte_offset_start"], 115)
        self.assertEqual(streams["lcc"]["frame_range"]["first"]["observed_at_us"], 10000)
        self.assertEqual(streams["lcc"]["frame_range"]["last"]["observed_at_us"], 11000)
        self.assertEqual(streams["lcc"]["offset_gaps"], 0)
        self.assertTrue(valid_frame("lcc", first)[0])
        self.assertFalse(valid_frame("lcc", gicar)[0])

    def test_legacy_byte_offset_gap_drops_partial_tail_instead_of_joining(self):
        frame = lcc_frame(0, 0x17, 0)
        report = analyze_capture(legacy([
            [0, "lcc", 400, frame[:2].hex()],
            [100, "lcc", 403, frame[2:].hex()],
        ]))
        quality = report["quality"]["streams"]["lcc"]
        self.assertEqual(quality["valid_frames"], 0)
        self.assertEqual(quality["offset_gaps"], 1)
        self.assertEqual(quality["gap_examples"][0]["expected_offset"], 402)
        self.assertEqual(quality["gap_examples"][0]["actual_offset"], 403)
        self.assertEqual(quality["gap_examples"][0]["missing_bytes"], 1)
        self.assertEqual(quality["partial_tail_bytes"], 2)

    def test_legacy_duplicate_overlap_is_skipped_without_losing_next_offset(self):
        first = lcc_frame(0, 0x17, 0)
        second = lcc_frame(0, 0x07, 0)
        report = analyze_capture(legacy([
            [0, "lcc", 0, first.hex()],
            [1, "lcc", 4, (first[-1:] + second).hex()],
        ]))
        quality = report["quality"]["streams"]["lcc"]
        self.assertEqual(quality["valid_frames"], 2)
        self.assertEqual(quality["overlap_chunks"], 1)
        self.assertEqual(quality["duplicate_bytes_skipped"], 1)
        self.assertEqual(quality["offset_gaps"], 1)
        self.assertEqual(quality["gap_examples"][0]["reason"],
                         "byte_offset_overlap")

    def test_malformed_odd_hex_tail_is_counted_as_nibble_not_byte(self):
        frame = lcc_frame(0, 0x17, 0)
        report = analyze_capture(legacy([
            [0, "lcc", 0, "f"],
            [1, "lcc", 0, frame.hex()],
        ]))
        quality = report["quality"]["streams"]["lcc"]
        self.assertEqual(quality["malformed_hex_nibbles"], 1)
        self.assertEqual(quality["malformed_hex_bytes"], 0)
        self.assertEqual(quality["input_bytes"], len(frame))
        self.assertEqual(quality["valid_frames"], 1)

    def test_unlocated_explicit_legacy_gap_never_bridges_chunks(self):
        frame = lcc_frame(0, 0x17, 0)
        report = analyze_capture(legacy([
            [0, "lcc", 0, frame[:2].hex()],
            [1, "lcc", 2, frame[2:].hex()],
        ], gaps=[{"source": "lcc", "reason": "unknown-position"}]))
        self.assertEqual(report["quality"]["streams"]["lcc"]["valid_frames"], 0)
        self.assertEqual(report["quality"]["declared_gap_unlocated"], 1)

    def test_native_generated_rows_advance_global_sequence_but_are_not_rx(self):
        frame_lcc = lcc_frame(0, 0x17, 0)
        frame_gicar = gicar_frame(0x10)
        records = [
            native_row(100, "lcc", frame_lcc[:2], 1000),
            native_row(101, "gicar", frame_gicar, 1050, origin="generated"),
            native_row(102, "lcc", frame_lcc[2:], 1100),
            native_row(103, "gicar", frame_gicar, 1200),
        ]
        with tempfile.TemporaryDirectory(prefix="coffee-native-analysis-") as temp:
            path = Path(temp) / "capture.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in records),
                            encoding="utf-8")
            report = analyze_capture(path)
        quality = report["quality"]
        self.assertEqual(quality["streams"]["lcc"]["valid_frames"], 1)
        self.assertEqual(quality["streams"]["gicar"]["valid_frames"], 1)
        self.assertEqual(report["observations"]["generated_records"], 1)
        self.assertEqual(report["observations"]["generated_bytes_by_source"]["gicar"], 18)
        self.assertEqual(quality["global_discontinuities"], [])
        self.assertEqual(quality["streams"]["lcc"]["frame_range"]["first"]["sequence_start"], 100)
        self.assertEqual(quality["streams"]["lcc"]["frame_range"]["last"]["sequence_end"], 102)
        self.assertEqual(quality["streams"]["lcc"]["frame_range"]["first"]["timestamp_observations"], 2)

    def test_native_direction_mismatch_breaks_stream_and_rejects_frame(self):
        frame = lcc_frame(0, 0x17, 0)
        records = [
            native_row(20, "lcc", frame[:2], 100),
            native_row(21, "lcc", frame[2:], 200,
                       direction="gicar_to_lcc"),
            native_row(22, "lcc", frame, 300),
        ]
        with tempfile.TemporaryDirectory(prefix="coffee-native-direction-") as temp:
            path = Path(temp) / "direction.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in records),
                            encoding="utf-8")
            report = analyze_capture(path)
        quality = report["quality"]
        self.assertEqual(quality["invalid_records"], 1)
        self.assertEqual(quality["streams"]["lcc"]["valid_frames"], 1)
        self.assertEqual(quality["streams"]["lcc"]["partial_tail_bytes"], 2)
        self.assertEqual(quality["global_discontinuities"][0]["reason"],
                         "native_direction_source_mismatch")

    def test_native_missing_global_sequence_and_runtime_change_reset_partial_frames(self):
        frame = lcc_frame(0, 0x17, 0)
        missing = [
            native_row(5, "lcc", frame[:2], 100, runtime_id="runtime-a"),
            native_row(7, "lcc", frame[2:], 200, runtime_id="runtime-a"),
        ]
        changed_runtime = [
            native_row(1, "lcc", frame[:2], 100, runtime_id="runtime-a"),
            native_row(2, "lcc", frame[2:], 200, runtime_id="runtime-b"),
        ]
        with tempfile.TemporaryDirectory(prefix="coffee-native-gaps-") as temp:
            missing_path = Path(temp) / "missing.jsonl"
            runtime_path = Path(temp) / "runtime.jsonl"
            missing_path.write_text("".join(json.dumps(row) + "\n" for row in missing),
                                    encoding="utf-8")
            runtime_path.write_text("".join(json.dumps(row) + "\n" for row in changed_runtime),
                                    encoding="utf-8")
            gap_report = analyze_capture(missing_path)
            runtime_report = analyze_capture(runtime_path)
        self.assertEqual(gap_report["quality"]["streams"]["lcc"]["valid_frames"], 0)
        self.assertEqual(gap_report["quality"]["global_discontinuities"][0]["missing_records"], 1)
        self.assertEqual(gap_report["quality"]["streams"]["lcc"]["partial_tail_bytes"], 2)
        self.assertEqual(runtime_report["quality"]["streams"]["lcc"]["valid_frames"], 0)
        self.assertEqual(runtime_report["quality"]["global_discontinuities"][0]["reason"],
                         "runtime_boundary")

    def test_native_sequence_wrap_is_contiguous(self):
        frame = lcc_frame(0, 0x17, 0)
        rows = [
            native_row(0xffffffff, "lcc", frame[:2], 100),
            native_row(0, "lcc", frame[2:], 200),
        ]
        with tempfile.TemporaryDirectory(prefix="coffee-native-wrap-") as temp:
            path = Path(temp) / "wrap.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in rows),
                            encoding="utf-8")
            report = analyze_capture(path)
        self.assertEqual(report["quality"]["streams"]["lcc"]["valid_frames"], 1)
        self.assertEqual(report["quality"]["global_discontinuities"], [])

    def test_runtime_id_sample_truncation_reports_only_real_overflow(self):
        def report_for(count):
            rows = [native_row(index, "lcc", b"", index,
                               origin="generated", runtime_id="runtime-%d" % index)
                    for index in range(count)]
            with tempfile.TemporaryDirectory(prefix="coffee-runtime-samples-") as temp:
                path = Path(temp) / "capture.jsonl"
                path.write_text("".join(json.dumps(row) + "\n" for row in rows),
                                encoding="utf-8")
                return analyze_capture(path)

        self.assertFalse(report_for(16)["observations"][
            "runtime_id_samples_truncated"])
        report = report_for(17)
        self.assertTrue(report["observations"]["runtime_id_samples_truncated"])
        self.assertEqual(len(report["observations"]["runtime_ids_sample"]), 16)

    def test_control_words_flags_per_bit_summary_and_bounded_detail(self):
        lcc_words = [0x17, 0x1f, 0x17, 0x07]
        flags = [0, 0x10, 0x10, 0]
        chunks = []
        lcc_offset = gicar_offset = 0
        for index, (word, flag) in enumerate(zip(lcc_words, flags)):
            lcc = lcc_frame(0, word, 0)
            gicar = gicar_frame(flag)
            chunks.append([index * 10, "lcc", lcc_offset, lcc.hex()])
            chunks.append([index * 10, "gicar", gicar_offset, gicar.hex()])
            lcc_offset += len(lcc)
            gicar_offset += len(gicar)
        report = analyze_capture(
            legacy(chunks), detail="lcc.bit:2:3", max_detail_runs=2,
            window_ms=(0, 30))
        fields = report["fields"]
        control = fields["lcc"]["control_words"]
        self.assertEqual(fields["lcc"]["summary_frame_count"], 4)
        self.assertEqual(control["raw_distinct_word_counts"]["value_counts"]["00 17 00"], 2)
        self.assertEqual(control["raw_distinct_word_counts"]["value_counts"]["00 1f 00"], 1)
        self.assertEqual(control["heater_masked_distinct_word_counts"]["value_counts"]["00 17 00"], 3)
        baseword = control["baseword_00_17_00"]
        self.assertEqual(baseword["raw_00_17_00_runs"]["frames"], 2)
        self.assertEqual(baseword["raw_00_1f_00_runs"]["frames"], 1)
        self.assertEqual(baseword["heater_masked_00_17_00_runs"]["frames"], 3)
        self.assertEqual(control["baseword_00_17_00"][
            "heater_masked_occupancy_runs"]["values"]["True"]["runs"], 1)
        gicar = fields["gicar"]["gicar_flag_0x10_observation"]
        self.assertEqual(gicar["active_runs"], 1)
        self.assertEqual(gicar["transitions"], 2)
        selected_bit = next(row for row in fields["lcc"]["payload_bit_summaries"]
                            if row["byte_index"] == 2 and row["bit"] == 3)
        self.assertEqual(selected_bit["set_frames"], 1)
        self.assertEqual(selected_bit["clear_frames"], 3)
        self.assertEqual(len(selected_bit["detail_runs"]), 2)
        self.assertGreater(selected_bit["detail_runs_truncated"], 0)
        self.assertNotIn(0, [row["byte_index"] for row in
                             fields["lcc"]["payload_bit_summaries"]])
        self.assertNotIn("steam_mode", report)
        compared = compare_capture_summaries([report, report])
        self.assertEqual(compared["capture_count"], 2)

    def test_named_capture_frame_counts_match_labeled_fixture_baselines(self):
        fixtures = ROOT / "tools/fixtures/captures"
        interval = fixtures / "steam-interval.json"
        steam = fixtures / "steam-cycle.json"
        interval_report, steam_report = analyze_captures((interval, steam))
        self.assertEqual({source: interval_report["quality"]["streams"][source]["valid_frames"]
                          for source in ("lcc", "gicar")}, {"lcc": 327, "gicar": 327})
        self.assertEqual({source: steam_report["quality"]["streams"][source]["valid_frames"]
                          for source in ("lcc", "gicar")}, {"lcc": 459, "gicar": 481})
        self.assertEqual(steam_report["quality"]["streams"]["lcc"]["offset_gaps"], 0)
        self.assertEqual(steam_report["quality"]["streams"]["gicar"]["offset_gaps"], 0)

    def test_same_basename_paths_remain_distinct_in_comparison(self):
        with tempfile.TemporaryDirectory(prefix="coffee-same-basename-") as temp:
            first = Path(temp) / "interval" / "capture.json"
            second = Path(temp) / "steam" / "capture.json"
            first.parent.mkdir()
            second.parent.mkdir()
            payload = json.dumps(legacy([]))
            first.write_text(payload, encoding="utf-8")
            second.write_text(payload, encoding="utf-8")

            reports = analyze_captures((first, second))
            comparison = compare_capture_summaries(reports)

        expected_paths = [str(first), str(second)]
        self.assertEqual([report["capture"] for report in reports], expected_paths)
        self.assertEqual([row["capture"] for row in comparison["captures"]],
                         expected_paths)


if __name__ == "__main__":
    unittest.main()
