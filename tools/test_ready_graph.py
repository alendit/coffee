"""Direct production ready-graph output and retained-layout witnesses."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from firmware.display_ui import AMBER, BACKGROUND, MUTED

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
            str(NATIVE_TEST), "-o", str(cls.binary),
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

    def test_temperature_and_heat_have_separate_space_and_break_at_gaps(self):
        for width, height in ((240, 320), (320, 240)):
            with self.subTest(width=width):
                commands = self.native_commands(
                    [90, None, 92], [20, None, 80], 94, width, height)
                labels = {c[1] for c in commands if c[0] in ("drawString", "drawRightString")}
                self.assertTrue({"96 C", "92", "88", "100%", "0", "-60s", "-30s", "now"} <= labels)
                self.assertIn(["setTextColor", MUTED, BACKGROUND], commands)
                lines = [c for c in commands if c[0] == "drawLine"]
                edges = [c[2] for c in lines if c[3] - c[1] > width / 2]
                heat_top = next(c[3] + 6 for c in commands if c[0] == "drawRightString" and c[1] == "100%")
                top, bottom = min(edges), max(y for y in edges if y < heat_top)
                goal = [c for c in lines if 0 < c[3] - c[1] < width / 2]
                self.assertGreater(len(goal), 1)
                self.assertAlmostEqual(goal[0][2], top + (bottom - top) / 4, delta=1)
                points = [c for c in commands if c[0] == "fillCircle"]
                colors = {c[-1] for c in points}
                self.assertEqual(len(colors), 2)
                self.assertIn(AMBER, colors)
                for color in colors:
                    xy = {(c[1], c[2]) for c in points if c[-1] == color}
                    self.assertEqual(len(xy), 2)
                    self.assertTrue(all((y > bottom) == (color == AMBER) for x, y in xy))
                self.assertTrue(colors.isdisjoint(c[-1] for c in lines),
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
        for temps, heat, target, unit in (([100], [], 136, " C"), ([], [0], None, "%")):
            commands = self.native_commands(temps, heat, target, 240, 320)
            labels = [c[1] for c in commands if c[0] == "drawRightString"]
            self.assertTrue(labels[0].endswith(unit))
            self.assertEqual(len({c[-1] for c in commands if c[0] == "fillCircle"}), 1)
        self.assertEqual(self.native_commands([], [], None, 320, 240), [])

    def test_editor_can_submit_a_full_minute_of_changing_samples(self):
        commands = self.native_commands([91, 93] * 30, [100, 0] * 30, 92, 320, 240)
        self.assertLessEqual(len(commands) + 1, 320)  # initial fillScreen
        self.assertEqual(sum(c[0] == "drawLine" and c[-1] == AMBER and c[1] == c[3]
                             for c in commands), 59)


if __name__ == "__main__":
    unittest.main()
