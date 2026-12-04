"""Replay a bounded real capture through the native subscription processor."""

import gzip
import json
import unittest
from pathlib import Path
from types import SimpleNamespace

from firmware.machine_data import MachineDataSubscription
from firmware.lcc_protocol import builtin_registry
from tools.test_brew_temperature import make_service
from tools.native_protocol import NATIVE_PROTOCOL
from tools.native_events import NATIVE_MACHINE_EVENTS


class CapturedBrewLifecycleTests(unittest.TestCase):
    def test_real_capture_momentary_press_controls_until_native_timer_stops(self):
        root = Path(__file__).resolve().parents[1]
        capture = root / "tools/fixtures/captures/brew-shot.jsonl.gz"
        start_s = 654.411309
        stop_s = 688.879702
        rows = []
        with gzip.open(capture, "rt") as stream:
            for line in stream:
                try:
                    row = json.loads(line)
                except ValueError:
                    continue
                if row.get("origin") != "mirrored":
                    continue
                elapsed_s = row.get("elapsed_us", -1) / 1000000.0
                if start_s - 0.5 <= elapsed_s <= stop_s + 0.3:
                    rows.append(row)
        rows.sort(key=lambda row: row["sequence"])
        self.assertTrue(rows, "the checked-in capture slice must contain the shot")

        first_us = rows[0]["elapsed_us"]
        service, clock, transport, control = make_service()
        transport.clock = None
        transport.monotonic_us = first_us - 1
        transport.timer_state = "ready"
        service.set_enabled(True)

        registry = builtin_registry(NATIVE_PROTOCOL)
        reader = SimpleNamespace(registry=registry,
                                 native=NATIVE_MACHINE_EVENTS)
        gicar = MachineDataSubscription(reader, 0,
            signals=["brew_button", "steam_button", "hot_water_button"],
            kinds=["frame", "signal", "rising", "falling"],
            view="original", directions=["gicar_to_lcc"])
        lcc = MachineDataSubscription(reader, 0,
            signals=["brew_path_pump", "brew_path_valve"],
            kinds=["signal"], view="output", directions=["lcc_to_gicar"])
        buffers = {"gicar": bytearray(), "lcc": bytearray()}
        previous_brew_press = False
        native_shot = False
        active = []
        release_edges = []
        release_states = []

        for row in rows:
            source = row["source"]
            if source not in buffers:
                continue
            frame_name = "gicar_reply" if source == "gicar" else "lcc_command"
            frame_length = registry.frame_descriptor(frame_name)["length"]
            stamp = row["elapsed_us"]
            clock.ms = stamp // 1000
            transport.monotonic_us = stamp
            buffers[source].extend(bytes.fromhex(row["hex"]))
            while len(buffers[source]) >= frame_length:
                candidate = bytes(buffers[source][:frame_length])
                if not registry.validate_frame(frame_name, candidate):
                    del buffers[source][0]
                    continue
                frame = candidate
                del buffers[source][:frame_length]
                if source == "gicar":
                    transport.sequence += 1
                    pressed = registry.decode_signal("brew_button", frame)
                    if pressed and not previous_brew_press:
                        native_shot = not native_shot
                    previous_brew_press = pressed
                    transport.timer_state = "shot" if native_shot else "last-shot"
                    transport.sample_age_ms = 0
                event = {"kind": "frame", "sequence": row["sequence"],
                    "rx_us": stamp, "direction": row["direction"],
                    "original": frame, "output": frame}
                subscription = gicar if source == "gicar" else lcc
                NATIVE_MACHINE_EVENTS.set_batch([event])
                expanded = subscription.poll(limit=1)["records"]
                released_while_shot = False
                for item in expanded:
                    if item.get("signal") == "brew_button" and \
                            item.get("kind") == "falling" and native_shot:
                        release_edges.append(stamp)
                        released_while_shot = True
                    service.ingest_event(source, item)
                status = service.step(transport.snapshot())
                if released_while_shot:
                    release_states.append((status["phase"], status["reason"],
                                           status["active"]))
                if status["active"]:
                    active.append((stamp, status["feedforward_demand"],
                                   status["estimated_flow_ml_s"]))

        self.assertEqual(len(control.claims), 1)
        self.assertTrue(release_edges,
                        "the real capture includes the momentary release after start")
        self.assertTrue(release_states)
        self.assertNotIn(("armed", "extraction_stopped", False), release_states,
                         "a momentary Gicar release cannot end the native logical shot")
        self.assertTrue(active,
                        "heater ownership must begin during the recorded logical shot")
        self.assertGreater(active[0][0], int(start_s * 1000000))
        self.assertLess(active[0][0] / 1000000.0 - start_s, 1.0,
                        "path confirmation should admit control promptly")
        self.assertEqual(active[0][1], 0.0,
                         "the retired Python energy-balance path stays inactive")
        self.assertEqual(active[0][2], 2.0,
                         "the reported flow remains the configured estimate")
        self.assertTrue(control.claims[0].released,
                        "native timer stop, not button release, ends control")
        self.assertFalse(service.status()["active"])


if __name__ == "__main__":
    unittest.main()
