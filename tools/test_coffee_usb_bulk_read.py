"""Host witness for the production native USB stdio-ring drain loop."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]


class CoffeeUsbBulkReadTests(unittest.TestCase):
    def test_production_bulk_reader_preserves_bytes_and_bounds_waiting(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        if compiler is None:
            self.skipTest("a C compiler is required for the native USB witness")
        source = ROOT / "firmware/native_transport/coffee_usb_bulk_read.c"
        harness = ROOT / "tools/native_transport/test_coffee_usb_bulk_read.c"
        header = ROOT / "firmware/native_transport"
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "coffee-usb-bulk-read-test"
            built = subprocess.run(
                [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(header), str(source), str(harness), *rust_link_args(),
                 "-o", str(binary)],
                capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)


if __name__ == "__main__":
    unittest.main()
