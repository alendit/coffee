"""Exercise SD upload admission and queue handoff without ESP-IDF."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]


class OtaBatchTests(unittest.TestCase):
    def test_sd_admission_and_queue_handoff(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            built = subprocess.run([
                shutil.which("c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(ROOT / "tools/native_transport/test_ota_batches.cpp"),
                *rust_link_args(feature="queue-host"),
                "-o", str(path / "test")],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(path / "test")], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("PASS OTA admission and queue handoff",
                          result.stdout)
