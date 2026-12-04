from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware" / "native_transport"


class TemperatureLearningNativeTests(unittest.TestCase):
    def test_recorded_trace_fit_recovers_delay_and_gain(self):
        compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(
                prefix="coffee-temperature-learning-") as temp:
            executable = Path(temp) / "test-temperature-learning"
            built = subprocess.run([
                compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE),
                str(NATIVE / "temperature_learning.c"),
                str(ROOT / "tools" / "native_transport" /
                    "test_temperature_learning.c"),
                "-lm", "-o", str(executable),
            ], cwd=ROOT, text=True, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0,
                             built.stdout + built.stderr)
            completed = subprocess.run([str(executable)], cwd=ROOT,
                                       text=True, capture_output=True,
                                       timeout=10)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)


if __name__ == "__main__":
    unittest.main()
