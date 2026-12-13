import json
import shlex
import tempfile
import unittest
from pathlib import Path

from tools.build_release_bundle import build_optimization_evidence


class BuildOptimizationProfileTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.project = Path(__file__).resolve().parents[1]
        self.build = self.root / "build"
        self.build.mkdir()
        (self.build / "sdkconfig").write_text("CONFIG_COMPILER_OPTIMIZATION_PERF=y\n")
        response = self.build / "flags.rsp"
        response.write_text("-O2 -O3\n")
        self.command = {
            "directory": str(self.build), "file": "../coffee_uart/coffee_uart.c",
            "command": shlex.join(["cc", "@" + str(response), "-Os", "-c", "../coffee_uart/coffee_uart.c"]),
        }

    def tearDown(self):
        self.temp.cleanup()

    def evidence(self):
        (self.build / "compile_commands.json").write_text(json.dumps([self.command]))
        return build_optimization_evidence(self.project, self.root, self.build, "revision-123")

    def test_records_the_effective_native_flags_including_response_files(self):
        result = self.evidence()["compile_command_evidence"]["coffee_native_cmodules"]
        self.assertEqual(result["optimization_flag_sequences"], [["-O2", "-O3", "-Os"]])
        self.assertEqual(result["effective_final_optimization_flag"], "-Os")

    def test_rejects_missing_native_module(self):
        self.command["file"] = "components/unrelated.c"
        with self.assertRaisesRegex(ValueError, "no Coffee native"):
            self.evidence()

    def test_rejects_a_native_flag_overridden_later(self):
        self.command["command"] += " -O2"
        with self.assertRaisesRegex(ValueError, "native compile optimization"):
            self.evidence()
