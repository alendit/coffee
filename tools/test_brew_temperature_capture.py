"""Check real captured brew signals through the subscription layer."""

import gzip
import json
import unittest
from pathlib import Path
from types import SimpleNamespace

from firmware.machine_data import MachineDataSubscription
from firmware.lcc_protocol import builtin_registry
from tools.native_protocol import NATIVE_PROTOCOL
from tools.native_events import NATIVE_MACHINE_EVENTS


class CapturedBrewSignalsTests(unittest.TestCase):
    def test_capture_records_momentary_press_before_path_confirmation(self):
        root = Path(__file__).resolve().parents[1]
        capture = root / "tools/fixtures/captures/brew-shot.jsonl.gz"
        rows = []
        with gzip.open(capture, "rt") as stream:
            for line in stream:
                try:
                    row = json.loads(line)
                except ValueError:
                    continue
                elapsed_us = row.get("elapsed_us", -1)
                if row.get("origin") == "mirrored" and \
                        653900000 <= elapsed_us <= 655000000:
                    rows.append(row)
        rows.sort(key=lambda row: row["sequence"])
        self.assertTrue(rows, "the capture must include the recorded brew start")

        registry = builtin_registry(NATIVE_PROTOCOL)
        reader = SimpleNamespace(registry=registry,
                                 native=NATIVE_MACHINE_EVENTS)
        gicar = MachineDataSubscription(reader, 0,
            signals=["brew_button"], kinds=["rising", "falling"],
            view="original", directions=["gicar_to_lcc"])
        lcc = MachineDataSubscription(reader, 0,
            signals=["brew_path_pump", "brew_path_valve"],
            kinds=["signal"], view="output", directions=["lcc_to_gicar"])
        subscriptions = {"gicar": gicar, "lcc": lcc}
        records = {"gicar": [], "lcc": []}

        for row in rows:
            source = row["source"]
            subscription = subscriptions.get(source)
            if subscription is None:
                continue
            frame_name = "gicar_reply" if source == "gicar" else "lcc_command"
            frame = bytes.fromhex(row["hex"])
            self.assertEqual(len(frame), registry.frame_descriptor(frame_name)["length"])
            self.assertTrue(registry.validate_frame(frame_name, frame))
            event = {"kind": "frame", "sequence": row["sequence"],
                     "rx_us": row["elapsed_us"], "direction": row["direction"],
                     "original": frame, "output": frame}
            NATIVE_MACHINE_EVENTS.set_batch([event])
            records[source].extend(subscription.poll(limit=1)["records"])

        button_press = next((record for record in records["gicar"]
            if record.get("signal") == "brew_button" and
            record.get("kind") == "rising"), None)
        self.assertIsNotNone(button_press)
        button_release = next((record for record in records["gicar"]
            if record.get("signal") == "brew_button" and
            record.get("kind") == "falling" and
            record.get("rx_us", 0) > button_press["rx_us"]), None)
        self.assertIsNotNone(button_release,
            "the captured brew press is momentary and produces a release edge")

        pump_start = next((record for record in records["lcc"]
            if record.get("signal") == "brew_path_pump" and
            record.get("value") is True and
            record.get("rx_us", 0) > button_release["rx_us"]), None)
        valve_start = next((record for record in records["lcc"]
            if record.get("signal") == "brew_path_valve" and
            record.get("value") is True and
            record.get("rx_us", 0) > button_release["rx_us"]), None)
        self.assertIsNotNone(pump_start,
            "the captured output path starts after the button release")
        self.assertIsNotNone(valve_start,
            "the captured output path starts after the button release")
        self.assertEqual(pump_start["rx_us"], valve_start["rx_us"])


if __name__ == "__main__":
    unittest.main()
