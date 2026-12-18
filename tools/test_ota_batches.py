"""Exercise SD upload admission and queue handoff without ESP-IDF."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]


class OtaBatchTests(unittest.TestCase):
    def test_sd_admission_and_queue_handoff(self):
        source = read_native_source("data_plane.cpp")
        submit = source[source.index("static uint32_t submit_update("):
                        source.index("static bool dual_slot_ota_status(")]
        submit += extract_function(
            source, 'extern "C" uint32_t coffee_data_plane_ota_confirm_boot(')
        template = (ROOT / "tools/native_transport/test_ota_batches.cpp").read_text()
        witness = template.replace("// COFFEE_FUNCTIONS", submit)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / "test.cpp").write_text(witness)
            built = subprocess.run([
                shutil.which("c++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(path / "test.cpp"), *rust_link_args(),
                "-o", str(path / "test")],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(path / "test")], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("PASS OTA admission and queue handoff",
                          result.stdout)
