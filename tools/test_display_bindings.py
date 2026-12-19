"""Host witness for production native display value and color bindings."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

if __package__:
    from .rust_host import rust_link_args
else:
    from rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]
NATIVE_TEST = ROOT / "tools/test_display_bindings.cpp"


class DisplayBindingsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        if compiler is None:
            raise AssertionError("a C++11 host compiler is required")
        cls.directory = tempfile.TemporaryDirectory(prefix="coffee-display-bindings-")
        cls.binary = Path(cls.directory.name) / "display-bindings"
        result = subprocess.run([
            compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "firmware/native_transport"),
            str(NATIVE_TEST), *rust_link_args(), "-o", str(cls.binary),
        ], capture_output=True, text=True)
        if result.returncode != 0:
            raise AssertionError(result.stderr)

    @classmethod
    def tearDownClass(cls):
        if hasattr(cls, "directory"):
            cls.directory.cleanup()

    def test_native_binding_resolution_tracks_values_and_missing_state(self):
        result = subprocess.run([str(self.binary)], capture_output=True,
                                text=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "native display binding witness: ok")


if __name__ == "__main__":
    unittest.main()
