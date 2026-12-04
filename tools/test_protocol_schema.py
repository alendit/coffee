"""Verify generated protocol views against captured traffic and native consumers."""

import gzip
import json
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace

from firmware.lcc_protocol import builtin_registry
from firmware import lcc_protocol
from firmware.machine_data import MachineDataError, MachineDataService, MachineDataSubscription
from tools.native_protocol import NATIVE_PROTOCOL
from tools.native_events import NATIVE_MACHINE_EVENTS

lcc_protocol.DEFAULT_REGISTRY.native = NATIVE_PROTOCOL


ROOT = Path(__file__).resolve().parents[1]
GENERATOR = ROOT / "tools/generate_protocol_schema.py"
SCHEMA = ROOT / "firmware/protocol_schema.json"
NATIVE = ROOT / "firmware/native_transport"
CAPTURE = ROOT / "tools/fixtures/captures/brew-shot.jsonl.gz"


class BuiltinProtocolSchemaTests(unittest.TestCase):
    def _run_generator(self, *arguments):
        return subprocess.run(
            [sys.executable, str(GENERATOR)] + list(arguments),
            cwd=ROOT, text=True, capture_output=True, timeout=30)

    def test_checked_in_views_match_the_canonical_schema(self):
        result = self._run_generator("--check")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_generator_check_rejects_a_stale_view(self):
        for stale_name in ("lcc_builtin_protocol.py", "builtin_protocol.h"):
            with tempfile.TemporaryDirectory(
                    prefix="coffee-protocol-schema-") as work:
                work = Path(work)
                python_view = work / "lcc_builtin_protocol.py"
                native_view = work / "builtin_protocol.h"
                for output, source in (
                        (python_view, ROOT / "firmware/lcc_builtin_protocol.py"),
                        (native_view, NATIVE / "builtin_protocol.h")):
                    content = "stale generated view\n" if \
                        output.name == stale_name else \
                        source.read_text(encoding="utf-8")
                    output.write_text(content, encoding="utf-8")
                result = self._run_generator(
                    "--check", "--schema", str(SCHEMA),
                    "--python-output", str(python_view),
                    "--native-output", str(native_view))

            self.assertEqual(result.returncode, 1,
                             result.stdout + result.stderr)
            self.assertIn("stale generated protocol view", result.stderr)
            self.assertIn(stale_name, result.stderr)

    def test_registry_is_read_only_and_rejects_custom_protocols(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        descriptor = registry.signal_descriptor("brew_button")
        registry.signals["brew_button"]["mask"] = 0x40
        self.assertEqual(registry.signal_descriptor("brew_button")["mask"], 0x08)
        self.assertEqual(descriptor["mask"], 0x08)
        self.assertFalse(hasattr(registry, "register_frame"))
        self.assertFalse(hasattr(registry, "register_signal"))
        self.assertFalse(hasattr(lcc_protocol, "register_frame"))
        self.assertFalse(hasattr(lcc_protocol, "register_signal"))
        with self.assertRaisesRegex(ValueError, "not a built-in"):
            registry.frame_descriptor({"name": "custom_frame"})
        with self.assertRaisesRegex(ValueError, "unknown built-in signal"):
            registry.signal_descriptor("custom_flag")

    def test_signal_and_frame_codec_calls_require_native_binding(self):
        registry = builtin_registry()
        frame = b"\x81" + bytes(17)
        with self.assertRaisesRegex(RuntimeError, "native built-in protocol"):
            registry.validate_frame("gicar_reply", frame)

    def test_captured_frames_match_native_batch_decoder(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        rows = self._captured_frames(registry)
        self.assertEqual(len(rows), 640)
        self.assertEqual(sum(name == "gicar_reply" for name, _frame in rows), 320)
        self.assertEqual(sum(name == "lcc_command" for name, _frame in rows), 320)
        self.assertTrue(any(name == "gicar_reply" for name, _frame in rows))
        self.assertTrue(any(name == "lcc_command" for name, _frame in rows))

        compiler = self._find_c_compiler()
        with tempfile.TemporaryDirectory(prefix="coffee-builtin-protocol-") as work:
            binary = Path(work) / "test_builtin_protocol"
            built = subprocess.run([
                compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE),
                str(ROOT / "tools/native_transport/test_builtin_protocol.c"),
                "-o", str(binary)], cwd=ROOT, text=True, capture_output=True,
                timeout=60)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)

            self_test = subprocess.run([str(binary), "--self-test"], cwd=ROOT,
                                       text=True, capture_output=True,
                                       timeout=30)
            self.assertEqual(self_test.returncode, 0,
                             self_test.stdout + self_test.stderr)
            self.assertIn("PASS generated native built-in codec self-test",
                          self_test.stdout)

            cases = list(rows)
            lcc = bytearray(next(frame for name, frame in rows
                                if name == "lcc_command"))
            lcc[1] = 0x80
            registry.repair_checksum("lcc_command", lcc)
            cases.append(("lcc_command", bytes(lcc)))
            bad_checksum = bytearray(next(frame for name, frame in rows
                                          if name == "gicar_reply"))
            bad_checksum[-1] ^= 1
            cases.append(("gicar_reply", bytes(bad_checksum)))
            cases.append(("gicar_reply", bytes(bad_checksum[:-1])))
            bad_header = bytearray(next(frame for name, frame in rows
                                        if name == "lcc_command"))
            bad_header[0] = 0x81
            cases.append(("lcc_command", bytes(bad_header)))

            input_lines = ["%s %d %s" % (name, len(frame), frame.hex())
                           for name, frame in cases]
            completed = subprocess.run(
                [str(binary)], input="\n".join(input_lines) + "\n", cwd=ROOT,
                text=True, capture_output=True, timeout=30)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            native_lines = completed.stdout.splitlines()
            self.assertEqual(len(native_lines), len(cases))

        for (name, frame), native_line in zip(cases, native_lines):
            python_valid = registry.validate_frame(name, frame)
            tokens = native_line.split()
            self.assertEqual(tokens[0] == "1", python_valid,
                             (name, frame.hex(), native_line))
            if not python_valid:
                self.assertEqual(tokens, ["0"])
                continue
            direction = registry.frame_descriptor(name)["direction"]
            expected = registry.decode_signals(direction, frame)
            decoded = dict(token.split("=", 1) for token in tokens[1:])
            actual = {key: None if value == "none" else int(value)
                      for key, value in decoded.items()}
            expected = {key: None if value is None else int(value)
                        for key, value in expected.items()}
            self.assertEqual(actual, expected)

    def test_native_signal_codec_round_trip_and_rejects_invalid_inputs(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        frame = registry.make_frame("lcc_command", bytes((0, 0x17, 0)))
        self.assertEqual(frame, bytes.fromhex("8000170017"))
        self.assertTrue(registry.validate_frame("lcc_command", frame))
        self.assertEqual(registry.decode_signal("brew_path_pump", frame), True)
        self.assertEqual(registry.encode_signal("brew_path_pump", False),
                         (2, 0x10, 0))
        with self.assertRaises(ValueError):
            registry.encode_signal("brew_path_pump", 1)
        with self.assertRaises(ValueError):
            registry.encode_signal("light_group", 8)

        patched = bytearray(frame)
        offset, mask, encoded = registry.encode_signal("brew_path_pump", False)
        patched[offset] = (patched[offset] & (0xff ^ mask)) | encoded
        registry.repair_checksum("lcc_command", patched)
        self.assertEqual(bytes(patched), bytes.fromhex("8000070007"))
        self.assertTrue(registry.validate_frame("lcc_command", patched))
        self.assertTrue(registry.decode_signals(
            "lcc_to_gicar", bytes(patched))["top_brew_led"])

        bad_header = b"\x81" + frame[1:]
        bad_checksum = frame[:-1] + bytes((frame[-1] ^ 1,))
        self.assertFalse(registry.validate_frame("lcc_command", bad_header))
        self.assertFalse(registry.validate_frame("lcc_command", frame[:-1]))
        self.assertFalse(registry.validate_frame("lcc_command", bad_checksum))
        with self.assertRaisesRegex(ValueError, "does not match"):
            registry.decode_signal("brew_path_pump", bad_checksum)

    def test_subscription_uses_native_decoder_for_original_and_output_views(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        original = registry.make_frame("lcc_command", bytes((0, 0x17, 0)))
        output = registry.make_frame("lcc_command", bytes((0, 0x07, 0)))
        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 1, "frame_id": 1,
            "direction": "lcc_to_gicar", "rx_us": 100,
            "original": original, "output": output}])
        subscription = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            signals=["brew_path_pump", "brew_path_pump", "brew_path_valve"],
            kinds=["signal", "signal"], view="both",
            directions=["lcc_to_gicar", "lcc_to_gicar"])
        expanded = subscription.poll()["records"]
        values = {(item["view"], item["signal"]): item["value"]
                  for item in expanded}
        self.assertTrue(values[("original", "brew_path_pump")])
        self.assertFalse(values[("output", "brew_path_pump")])
        self.assertFalse(values[("original", "brew_path_valve")])
        self.assertTrue(all(item["rx_us"] == 100 for item in expanded))
        self.assertTrue(all(item["original"] == original and
                            item["output"] == output for item in expanded))

        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 2, "frame_id": 2,
            "direction": "lcc_to_gicar", "rx_us": 200,
            "original": original, "output": output}])
        frames_only = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            kinds=["frame"], view="original",
            directions=["lcc_to_gicar"])
        frame_records = frames_only.poll()["records"]
        self.assertEqual(len(frame_records), 1)
        self.assertEqual(frame_records[0]["frame"], original)
        self.assertNotIn("sensor_adc", frame_records[0])

    def test_native_subscription_keeps_independent_edge_baselines_and_gaps(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        original_frames = [registry.make_frame(
            "lcc_command", bytes((0, value, 0)))
            for value in (0, 0x10, 0, 0x10, 0, 0x10)]
        output_frames = [registry.make_frame(
            "lcc_command", bytes((0, value, 0)))
            for value in (0, 0, 0, 0x10, 0, 0x10)]
        events = [{"kind": "frame", "sequence": index + 1,
                   "frame_id": index + 1, "direction": "lcc_to_gicar",
                   "rx_us": 1000 * (index + 1), "original": frame,
                   "output": output_frames[index]}
                  for index, frame in enumerate(original_frames[:3])]
        events.append({"kind": "gap", "sequence": 4, "lost": 2,
                       "direction": "unknown", "rx_us": 4000})
        events.extend({"kind": "frame", "sequence": index + 5,
                       "frame_id": index + 5, "direction": "lcc_to_gicar",
                       "rx_us": 1000 * (index + 5), "original": frame,
                       "output": output_frames[index + 3]}
                      for index, frame in enumerate(original_frames[3:]))
        # Keep source sequence values ordered after inserting the explicit gap.
        for sequence, event in enumerate(events, 1):
            event["sequence"] = sequence
        NATIVE_MACHINE_EVENTS.set_batch(events)
        first = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            signals=["brew_path_pump"],
            kinds=["rising", "falling"], view="both",
            directions=["lcc_to_gicar"])
        second = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            signals=["brew_path_pump"],
            kinds=["rising", "falling"], view="both",
            directions=["lcc_to_gicar"])
        left = first.poll()["records"]
        right = second.poll()["records"]
        expected = [("original", "rising", 2),
                    ("original", "falling", 3), ("original", "rising", 7),
                    ("output", "rising", 7)]
        for records in (left, right):
            edges = [(record["view"], record["kind"], record["sequence"])
                     for record in records
                     if record["kind"] in ("rising", "falling")]
            self.assertEqual(edges, expected)
            self.assertTrue(any(record["kind"] == "gap" for record in records))

    def test_native_subscription_filters_direction_and_preserves_invalid_frame(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        valid = registry.make_frame("lcc_command", bytes((0, 0x10, 0)))
        bad_checksum = bytearray(valid)
        bad_checksum[-1] ^= 1
        bad_header = bytearray(valid)
        bad_header[0] = 0x81
        short_frame = valid[:-1]
        other = registry.make_frame("gicar_reply", bytes(16))
        NATIVE_MACHINE_EVENTS.set_batch([
            {"kind": "frame", "sequence": 1, "frame_id": 1,
             "direction": "gicar_to_lcc", "rx_us": 100,
             "original": other, "output": other},
            {"kind": "frame", "sequence": 2, "frame_id": 2,
             "direction": "lcc_to_gicar", "rx_us": 200,
             "original": bytes(bad_checksum), "output": bytes(bad_checksum)},
            {"kind": "frame", "sequence": 3, "frame_id": 3,
             "direction": "lcc_to_gicar", "rx_us": 300,
             "original": bytes(bad_header), "output": bytes(bad_header)},
            {"kind": "frame", "sequence": 4, "frame_id": 4,
             "direction": "lcc_to_gicar", "rx_us": 400,
             "original": short_frame, "output": short_frame},
        ])
        subscription = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            signals=["brew_path_pump"], kinds=["frame", "signal"],
            directions=["lcc_to_gicar"])
        records = subscription.poll()["records"]
        self.assertEqual([record["kind"] for record in records],
                         ["frame", "frame", "frame"])
        self.assertEqual([record["sequence"] for record in records], [2, 3, 4])
        self.assertEqual([record["frame"] for record in records],
                         [bytes(bad_checksum), bytes(bad_header), short_frame])

    def test_native_frame_only_gicar_subscription_skips_sensor_decode(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        payload = bytearray(16)
        payload[7:10] = bytes((1, 116, 127))
        frame = registry.make_frame("gicar_reply", payload)
        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 1, "frame_id": 1,
            "direction": "gicar_to_lcc", "rx_us": 100,
            "original": frame, "output": frame}])
        subscription = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            kinds=["frame"], directions=["gicar_to_lcc"])
        records = subscription.poll()["records"]
        self.assertEqual(len(records), 1)
        self.assertNotIn("sensor_adc", records[0])

    def test_native_subscription_numeric_change_updates_baseline_when_filtered(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        frames = [registry.make_frame("lcc_command", bytes((0, value, 0)))
                  for value in (1, 2, 3)]
        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": index + 1, "frame_id": index + 1,
            "direction": "lcc_to_gicar", "rx_us": index + 1,
            "original": frame, "output": frame}
            for index, frame in enumerate(frames)])
        subscription = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            signals=["light_group"], kinds=["change"],
            directions=["lcc_to_gicar"])
        records = subscription.poll()["records"]
        self.assertEqual([(record["previous"], record["value"])
                          for record in records], [(1, 2), (2, 3)])

    def test_native_subscription_overflow_gap_resets_edge_baseline(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        low = registry.make_frame("lcc_command", bytes((0, 0, 0)))
        high = registry.make_frame("lcc_command", bytes((0, 0x10, 0)))
        service = SimpleNamespace(registry=registry,
                                  native=NATIVE_MACHINE_EVENTS)
        subscription = MachineDataSubscription(
            service, 0, signals=["brew_path_pump"], kinds=["rising"],
            directions=["lcc_to_gicar"])

        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 1, "frame_id": 1,
            "direction": "lcc_to_gicar", "rx_us": 100,
            "original": low, "output": low}])
        self.assertEqual(subscription.poll()["records"], [])

        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 3, "frame_id": 3,
            "direction": "lcc_to_gicar", "rx_us": 300,
            "original": high, "output": high}], lost=2)
        overflow = subscription.poll()
        self.assertEqual(overflow["lost"], 2)
        self.assertEqual(overflow["records"], [{
            "kind": "gap", "lost": 2, "after_sequence": 1}])
        self.assertEqual(overflow["cursor"], 3)

        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 4, "frame_id": 4,
            "direction": "lcc_to_gicar", "rx_us": 400,
            "original": low, "output": low}])
        self.assertEqual(subscription.poll()["records"], [])
        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 5, "frame_id": 5,
            "direction": "lcc_to_gicar", "rx_us": 500,
            "original": high, "output": high}])
        self.assertEqual([(record["kind"], record["sequence"])
                          for record in subscription.poll()["records"]],
                         [("rising", 5)])

    def test_native_gicar_frame_carries_valid_or_rejected_sensor_adc(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        valid_payload = bytearray(16)
        valid_payload[0] = 0x08
        valid_payload[7:10] = bytes((1, 116, 127))
        valid = registry.make_frame("gicar_reply", valid_payload)
        invalid_payload = bytearray(valid_payload)
        invalid_payload[7:10] = bytes((0, 0, 1))
        invalid = registry.make_frame("gicar_reply", invalid_payload)
        service = SimpleNamespace(registry=registry,
                                  native=NATIVE_MACHINE_EVENTS)
        subscription = MachineDataSubscription(
            service, 0, directions=["gicar_to_lcc"])
        NATIVE_MACHINE_EVENTS.set_batch([
            {"kind": "frame", "sequence": 1, "frame_id": 1,
             "direction": "gicar_to_lcc", "rx_us": 100,
             "original": valid, "output": valid},
            {"kind": "frame", "sequence": 2, "frame_id": 2,
             "direction": "gicar_to_lcc", "rx_us": 200,
             "original": invalid, "output": invalid},
        ])
        frames = [record for record in subscription.poll()["records"]
                  if record["kind"] == "frame"]
        self.assertEqual([(frame["sensor_adc"], frame["rx_us"])
                          for frame in frames], [(500, 100), (None, 200)])

    def test_native_signal_order_matches_public_sorted_name_order(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        frame = registry.make_frame("lcc_command", bytes((0, 0x7f, 0)))
        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 1, "frame_id": 1,
            "direction": "lcc_to_gicar", "rx_us": 100,
            "original": frame, "output": frame}])
        subscription = MachineDataSubscription(
            SimpleNamespace(registry=registry, native=NATIVE_MACHINE_EVENTS), 0,
            kinds=["signal"], directions=["lcc_to_gicar"])
        names = [record["signal"]
                 for record in subscription.poll()["records"]]
        expected = sorted(name for name in registry.signal_names()
                          if registry.signal_descriptor(name)["direction"] ==
                          "lcc_to_gicar")
        self.assertEqual(names, expected)

    def test_subscription_poll_close_race_keeps_callbacks_gated(self):
        registry = builtin_registry(NATIVE_PROTOCOL)
        frame = registry.make_frame("lcc_command", bytes((0, 0x10, 0)))
        NATIVE_MACHINE_EVENTS.set_batch([{
            "kind": "frame", "sequence": 1, "frame_id": 1,
            "direction": "lcc_to_gicar", "rx_us": 100,
            "original": frame, "output": frame}])
        entered = threading.Event()
        resume = threading.Event()

        class BlockingNative:
            def machine_events_filtered(self, *args):
                entered.set()
                if not resume.wait(2):
                    raise RuntimeError("test native read was not resumed")
                return NATIVE_MACHINE_EVENTS.machine_events_filtered(*args)

        service = MachineDataService(BlockingNative(), registry)
        received = []
        subscription = service.subscribe(
            after_sequence=0, callback=received.append,
            signals=["brew_path_pump"], kinds=["signal"],
            directions=["lcc_to_gicar"])
        dispatch_results = []
        worker = threading.Thread(
            target=lambda: dispatch_results.append(service.dispatch(1)))
        worker.start()
        self.assertTrue(entered.wait(2), "dispatch must reach the native read")
        with self.assertRaises(MachineDataError) as busy:
            subscription.poll(1)
        self.assertEqual(busy.exception.code, "subscription_busy")

        subscription.close()
        resume.set()
        worker.join(2)
        self.assertFalse(worker.is_alive(), "dispatch must finish after native read")
        self.assertEqual(received, [], "a closed reader must not dispatch its batch")
        self.assertEqual(dispatch_results[0]["delivered"], 0)
        self.assertEqual(service._subscriptions, [])

    @staticmethod
    def _find_c_compiler():
        import shutil

        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        if compiler is None:
            raise unittest.SkipTest("a C compiler is required for native decoder tests")
        return compiler

    @staticmethod
    def _captured_frames(registry):
        direction_by_source = {"gicar": "gicar_reply", "lcc": "lcc_command"}
        start_us = 654000000
        stop_us = 689200000
        rows = []
        with gzip.open(CAPTURE, "rt") as stream:
            for line in stream:
                try:
                    row = json.loads(line)
                except ValueError:
                    continue
                source = row.get("source")
                frame_name = direction_by_source.get(source)
                if row.get("origin") != "mirrored" or frame_name is None:
                    continue
                if not start_us <= row.get("elapsed_us", -1) <= stop_us:
                    continue
                frame = bytes.fromhex(row["hex"])
                if registry.validate_frame(frame_name, frame):
                    rows.append((frame_name, frame))
        return rows


if __name__ == "__main__":
    unittest.main()
