"""Host C witness for the production native display model."""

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
NATIVE_TEST = ROOT / "tools/test_display_model.c"


class DisplayModelTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        if compiler is None:
            raise AssertionError("a C11 host compiler is required")
        cls.directory = tempfile.TemporaryDirectory(prefix="coffee-display-model-")
        cls.binary = Path(cls.directory.name) / "display-model"
        compile_result = subprocess.run([
            compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "firmware/native_transport"),
            str(NATIVE_TEST), *rust_link_args(), "-lm", "-o", str(cls.binary),
        ], capture_output=True, text=True)
        if compile_result.returncode != 0:
            raise AssertionError(compile_result.stderr)

    @classmethod
    def tearDownClass(cls):
        if hasattr(cls, "directory"):
            cls.directory.cleanup()

    def test_native_owner_transitions_and_trace_without_python_compositor(self):
        result = subprocess.run([str(self.binary)], capture_output=True,
                                text=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "native display model witness: ok")


if __name__ == "__main__":
    unittest.main()
