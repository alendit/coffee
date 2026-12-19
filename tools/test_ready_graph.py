"""Direct production ready-graph output and retained-layout witnesses."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.rust_host import rust_link_args

from firmware.display_ui import AMBER, MUTED

ROOT = Path(__file__).resolve().parents[1]
NATIVE_TEST = ROOT / "tools/native_transport/test_ready_graph.cpp"


class ReadyGraphTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        if compiler is None:
            raise AssertionError("a C++11 host compiler is required")
        cls.directory = tempfile.TemporaryDirectory(prefix="coffee-ready-graph-")
        cls.binary = Path(cls.directory.name) / "ready-graph"
        result = subprocess.run([
            compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "firmware/native_transport"),
            str(NATIVE_TEST), *rust_link_args(), "-o", str(cls.binary),
        ], capture_output=True, text=True)
        if result.returncode != 0:
            raise AssertionError(result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def native_commands(self, temperatures, heaters, target, width, height, times=()):
        def number(value):
            return "nan" if value is None else str(value)
        data = " ".join(map(str, (width, height))) + " " + number(target)
        data += " %d %d " % (len(temperatures), len(heaters))
        data += " ".join(number(value) for value in temperatures + heaters)
        if times:
            data += " " + " ".join(map(str, times))
        result = subprocess.run([str(self.binary)], input=data, text=True,
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_temperature_and_heat_share_full_height_and_break_at_gaps(self):
        for width, height in ((240, 320), (320, 240)):
            with self.subTest(width=width):
                commands = self.native_commands(
                    [90, None, 92, None, 94], [0, None, 50, None, 100], 94, width, height)
                lines = [c for c in commands if c[0] == "drawLine"]
                grid = [c for c in lines if c[3] - c[1] > width / 2]
                left, right = grid[0][1], grid[0][3]
                top, bottom = min(c[2] for c in grid), max(c[2] for c in grid)
                middle = (top + bottom) // 2
                labels = {}
                for op, *args in commands:
                    if op == "setTextColor":
                        color = args[0]
                    elif op in ("drawString", "drawRightString"):
                        labels[args[0]] = (args[1], args[2], color)
                ticks = ["-60s", "-45s", "-30s", "-15s", "now"] if width > height else \
                    ["-60s", "-40s", "-20s", "now"]
                self.assertTrue(all(labels[t][2] == MUTED for t in ticks))
                blue = labels["96 C"][2]
                self.assertNotEqual(blue, AMBER)
                for temp, heat in (("96 C", "100%"), ("92", "50%"), ("88", "0%")):
                    self.assertLess(labels[temp][0], left)
                    self.assertGreater(labels[heat][0], right)
                    self.assertEqual(labels[temp][1], labels[heat][1])
                    self.assertEqual((labels[temp][2], labels[heat][2]), (blue, AMBER))
                goal = [c for c in lines if 0 < c[3] - c[1] < width / 2]
                self.assertGreater(len(goal), 1)
                self.assertAlmostEqual(goal[0][2], top + (bottom - top) / 4, delta=1)
                points = [c for c in commands if c[0] == "fillCircle"]
                request = {c[1]: c[2] for c in points if c[-1] == AMBER}
                reading = {c[1]: c[2] for c in points if c[-1] == blue}
                self.assertEqual(request.keys(), reading.keys())
                self.assertEqual([request[x] for x in sorted(request)], [bottom, middle, top])
                self.assertAlmostEqual(reading[min(reading)], (bottom + middle) / 2, delta=1)
                self.assertEqual(reading[right], goal[0][2])
                self.assertTrue({AMBER, blue}.isdisjoint(c[-1] for c in lines),
                                "a missing sample must break both traces")

    def test_short_history_uses_the_right_edge_and_real_elapsed_time(self):
        commands = self.native_commands(
            [80, 83, 87, 91], [80, 90, 100, 0], 92, 320, 240,
            [1000000, 51000000, 52000000, 62000000])
        left, right = next((c[1], c[3]) for c in commands
                           if c[0] == "drawLine" and c[3] - c[1] > 160)
        colors = {c[-1] for c in commands if c[0] == "fillCircle"}
        self.assertEqual(len(colors), 2)
        for color in colors:
            # One point is outside the minute. Only the two one second
            # neighbours connect. The last sample follows a ten second gap.
            lines = [c for c in commands if c[0] == "drawLine" and c[-1] == color]
            self.assertTrue(lines)
            for line in lines:
                self.assertAlmostEqual(line[3], right - (right - left) / 6, delta=1)
            if color == AMBER:
                self.assertTrue(all(c[1] == c[3] or c[2] == c[4] for c in lines))
            self.assertTrue(any(c[0] == "fillCircle" and c[1] == right and c[3] == 3 and c[-1] == color
                                for c in commands))

    def test_single_channel_preferences_keep_only_the_relevant_scale(self):
        for width, height in ((240, 320), (320, 240)):
            for temps, heat, target in (([100], [], 136), ([], [0], None)):
                commands = self.native_commands(temps, heat, target, width, height)
                labels = [c[1] for c in commands if c[0] in ("drawString", "drawRightString")]
                self.assertEqual(any(t.endswith(" C") for t in labels), bool(temps))
                self.assertEqual("100%" in labels, bool(heat))
                self.assertIn("now", labels)
                self.assertEqual(len({c[-1] for c in commands if c[0] == "fillCircle"}), 1)
        self.assertEqual(self.native_commands([], [], None, 320, 240), [])

    def test_missing_channel_keeps_the_other_trace_and_time_axis_visible(self):
        for temps, heat in (([None, None], [50, 50]), ([89, 90], [None, None])):
            commands = self.native_commands(temps, heat, 92, 320, 240)
            labels = [c[1] for c in commands if c[0] == "drawString"]
            self.assertNotIn("Unavailable", labels)
            self.assertIn("-45s", labels)
            self.assertIn("now", labels)
            dots = [c for c in commands if c[0] == "fillCircle" and c[3] == 3]
            self.assertEqual(len(dots), 1)
            self.assertEqual(dots[0][-1] == AMBER, heat[-1] is not None)

    def test_editor_can_submit_a_full_minute_of_changing_samples(self):
        commands = self.native_commands([91, 93] * 30, [100, 0] * 30, 92, 320, 240)
        self.assertLessEqual(len(commands) + 1, 320)  # initial fillScreen
        self.assertEqual(sum(c[0] == "drawLine" and c[-1] == AMBER and c[1] == c[3]
                             for c in commands), 59)


if __name__ == "__main__":
    unittest.main()
