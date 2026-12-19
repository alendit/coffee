"""Execute the production active-capture sync/read path against a FATFS-like fixture."""
from pathlib import Path
import shutil
import sys
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import read_native_source


ROOT = Path(__file__).resolve().parents[1]
CORE_DIR = ROOT / "firmware/native_transport"


def extract_function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for position in range(opening, len(source)):
        if source[position] == "{":
            depth += 1
        elif source[position] == "}":
            depth -= 1
            if depth == 0:
                return source[start:position + 1]
    raise AssertionError(f"unterminated production function: {signature}")


class ActiveLogReadTests(unittest.TestCase):
    def test_sync_refresh_and_incremental_active_ranges(self):
        source = read_native_source("data_plane.cpp")
        functions = extract_function(source, 'extern "C" bool coffee_data_plane_job(')
        template = (ROOT / "tools/native_transport/test_active_log_read.cpp").read_text(
            encoding="utf-8")
        witness = template.replace("// COFFEE_FUNCTIONS", functions)
        compiler = shutil.which("c++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "a C++ compiler is required for native witnesses")
        with tempfile.TemporaryDirectory(prefix="coffee-active-log-witness-") as directory:
            path = Path(directory)
            (path / "test.cpp").write_text(witness, encoding="utf-8")
            binary = path / "test-active-log-read"
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(CORE_DIR), str(path / "test.cpp"), ("-Wl,-dead_strip" if sys.platform=="darwin" else "-Wl,--gc-sections"),
                *rust_link_args(feature="logs-host"), "-o", str(binary)],
                capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("PASS active log read barrier", completed.stdout)


if __name__ == "__main__":
    unittest.main()
