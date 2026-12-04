"""Compile and run the production native resource-history file owner."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


class ResourceHistoryNativeTests(unittest.TestCase):
    def test_production_file_owner_rotation_and_recovery(self):
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "a C++ compiler is required")
        with tempfile.TemporaryDirectory(prefix="coffee-resource-history-") as temp:
            binary = Path(temp) / "test-resource-history"
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE),
                str(NATIVE / "resource_history.cpp"),
                str(ROOT / "tools/native_transport/test_resource_history.cpp"),
                "-o", str(binary)], capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False, timeout=20)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)
            self.assertIn("PASS resource history rotation and tail recovery",
                          completed.stdout)


if __name__ == "__main__":
    unittest.main()
