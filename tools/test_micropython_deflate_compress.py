"""Check DeflateIO write support in the actual firmware build configuration."""

import json
import os
from pathlib import Path
import shlex
import unittest


class MicroPythonDeflateCompileTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("COFFEE_DIAG_BUILD_PATH"), "requires a completed firmware build")
    def test_deflate_module_is_built_with_write_support(self):
        build = Path(os.environ["COFFEE_DIAG_BUILD_PATH"])
        commands = json.loads((build / "compile_commands.json").read_text())
        module = [entry for entry in commands if Path(entry["file"]).name == "moddeflate.c"]
        self.assertTrue(module, "MicroPython deflate module missing from firmware build")
        for entry in module:
            self.assertIn("-DMICROPY_PY_DEFLATE_COMPRESS=1", shlex.split(entry["command"]))


if __name__ == "__main__":
    unittest.main()
