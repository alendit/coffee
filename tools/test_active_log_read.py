"""Execute the production active-capture sync/read path against a FATFS-like fixture."""
from pathlib import Path
import shutil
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
        signatures = (
            "bool is_resource_log_name(",
            "bool is_capture_log_name(",
            "bool safe_log_name(",
            "bool is_capture_log_file(",
            "bool catalog_contains(",
            "bool is_log_file(",
            "bool copy_log_name(",
            "bool make_log_path(",
            "void refresh_catalog()",
            "bool remove_oldest_log_file()",
            "bool sync_file(",
            "bool flush_log(",
            "bool open_new_log()",
            "bool open_current_log()",
            "void set_job(",
            "uint32_t new_job(",
            'extern "C" bool coffee_data_plane_job(',
            "bool complete_job_payload(",
            "void complete_log_request(",
            'extern "C" size_t coffee_data_plane_log_files(',
        )
        functions = "\n\n".join(extract_function(source, item)
                                   for item in signatures)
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
                "-I", str(CORE_DIR), str(path / "test.cpp"), *rust_link_args(), "-o", str(binary)],
                capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False, timeout=10)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("PASS active log read barrier", completed.stdout)


if __name__ == "__main__":
    unittest.main()
