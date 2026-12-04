"""Direct production ready-graph output and retained-layout witnesses."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from firmware import display_dimensions, display_ui


ROOT = Path(__file__).resolve().parents[1]
NATIVE_TEST = ROOT / "tools/native_transport/test_ready_graph.cpp"
ACCENT, AMBER, LINE, MUTED = 0x9f18, 0xfdee, 0x3229, 0xa5d6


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

    def native_commands(self, temperatures, heaters, target, width, height):
        def number(value):
            return "nan" if value is None else str(value)
        data = " ".join(map(str, (width, height))) + " " + number(target)
        data += " %d %d " % (len(temperatures), len(heaters))
        data += " ".join(number(value) for value in temperatures + heaters)
        result = subprocess.run([str(self.binary)], input=data, text=True,
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_native_ready_graph_emits_layout_values_and_breaks_missing_series(self):
        for width, height, left, right, top, bottom, target_y in (
                (240, 320, 40, 188, 168, 256, 199),
                (320, 240, 48, 272, 158, 211, 177)):
            with self.subTest(width=width):
                commands = self.native_commands(
                    [90, None, 92], [20, None, 80], 94, width, height)
                self.assertEqual(commands[:4], [
                    ["drawLine", left, top, right, top, LINE],
                    ["drawLine", left, bottom, right, bottom, LINE],
                    ["drawLine", left - 3, (top + bottom) // 2,
                     left, (top + bottom) // 2, LINE],
                    ["drawLine", right, (top + bottom) // 2,
                     right + 3, (top + bottom) // 2, LINE],
                ])
                self.assertIn(["drawLine", left, target_y, right, target_y, MUTED],
                              commands)
                labels = [command[1] for command in commands
                          if command[0] == "drawString"]
                self.assertTrue({"99C", "85C"}.issubset(labels))
                self.assertEqual(sum(command[0] == "fillCircle" and
                                     command[-1] == ACCENT for command in commands), 2)
                self.assertEqual(sum(command[0] == "fillCircle" and
                                     command[-1] == AMBER for command in commands), 2)
                self.assertIn(["drawString", "100%", 280 if width == 320 else 200,
                               155 if width == 320 else 165], commands)
                self.assertIn(["drawString", "0%", 280 if width == 320 else 200,
                               206 if width == 320 else 251], commands)
                self.assertIn(["drawString", "-60s", left,
                               220 if width == 320 else 279], commands)
                self.assertIn(["drawRightString", "now", right,
                               220 if width == 320 else 279], commands)
                self.assertFalse(any(command[0] == "drawString" and
                    command[1] == "50%" for command in commands))
                self.assertFalse(any(command[0] == "drawLine" and
                    command[1] == left and command[3] == right and
                    command[-1] in (ACCENT, AMBER) for command in commands),
                    "a missing sample must break both series rather than bridge the gap")

    def test_retained_ready_and_shot_layout_keep_native_graph_and_value_bindings(self):
        for rotation, width, height in ((0, 240, 320), (1, 320, 240)):
            with self.subTest(rotation=rotation):
                layout = display_ui.compose({"display_geometry": {
                    "rotation": rotation, "width": width, "height": height,
                    "generation": 1}})
                values = {command[1]: command for command in layout
                          if command[0] == "drawValue"}
                self.assertIn("temperature", values)
                self.assertIn("pressure", values)
                self.assertIn("average_flow", values)
                self.assertIn("display_elapsed", values)
                self.assertTrue(any(command[:2] == ["when", "ready_page"]
                                    for command in layout))
                self.assertTrue(any(command[:2] == ["when", "shot_page"]
                                    for command in layout))
                self.assertTrue(any(command[:2] == ["when", "steam"]
                                    for command in layout))
                self.assertIn(["drawReadyGraph"], layout)
                self.assertIn(["drawLiveGraph"], layout)
                self.assertIn(["drawTemperatureGraph"], layout)
                self.assertLessEqual(len(layout), 320)


if __name__ == "__main__":
    unittest.main()
