import json
from pathlib import Path
import unittest

from bookoo_bench import command, decode_weight


def frame(weight=12345, flow=-123, unit=1):
    data = bytearray.fromhex("030b010203012b0000002d0000640032010100ff")
    data[5] = unit
    data[6] = 0x2D if weight < 0 else 0x2B
    data[7:10] = abs(weight).to_bytes(3, "big")
    data[10] = 0x2D if flow < 0 else 0x2B
    data[11:13] = abs(flow).to_bytes(2, "big")
    data[-1] = 0
    for byte in data[:-1]:
        data[-1] ^= byte
    return bytes(data)


class PacketTests(unittest.TestCase):
    def test_separate_signs_magnitudes_and_timer(self):
        decoded = decode_weight(frame())
        self.assertEqual(decoded["weight_cg"], 12345)
        self.assertEqual(decoded["flow_cg_s"], -123)
        self.assertEqual(decoded["scale_timer_ms"], 0x010203)
        self.assertEqual(decoded["battery_percent"], 100)
        self.assertEqual(decoded["standby_tenths_min"], 50)

    def test_negative_cup_removal_and_unit_does_not_rescale_grams(self):
        for unit in (1, 2):
            decoded = decode_weight(frame(-15340, 234, unit))
            self.assertEqual(decoded["weight_cg"], -15340)
            self.assertEqual(decoded["flow_cg_s"], 234)
            self.assertEqual(decoded["display_unit_code"], unit)

    def test_reject_corruption_and_incomplete_or_other_frames(self):
        packet = frame()
        corrupt = bytearray(packet)
        corrupt[9] ^= 1
        for invalid in (bytes(corrupt), packet[:-1], packet + packet,
                        bytes((3, 15)) + packet[2:], b""):
            with self.assertRaises(ValueError):
                decode_weight(invalid)

    def test_reject_unknown_sign_even_with_valid_checksum(self):
        packet = bytearray(frame())
        packet[-1] ^= packet[6]
        packet[6] = 0
        with self.assertRaisesRegex(ValueError, "sign"):
            decode_weight(packet)

    def test_plain_tare_does_not_start_timer(self):
        self.assertEqual(command(1).hex(), "030a01000008")

    def test_replay_captured_idle_weight_and_flow_signs(self):
        fixture = Path(__file__).with_name("fixtures") / "captures/bookoo-weight-frames.json"
        for index, row in enumerate(json.loads(fixture.read_text())):
            with self.subTest(packet=index):
                self.assertEqual(decode_weight(bytes.fromhex(row["hex"])), row["expected"])


if __name__ == "__main__":
    unittest.main()
