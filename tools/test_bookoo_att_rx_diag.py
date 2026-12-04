"""Compile and run the production Bookoo ATT RX diagnostic counter helper."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class BookooAttRxDiagnosticTests(unittest.TestCase):
    def test_production_counter_path_classifies_and_saturates(self):
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("cc is required for the production ATT diagnostic check")

        with tempfile.TemporaryDirectory(prefix="coffee-att-rx-counter-") as tmp:
            executable = Path(tmp) / "att-rx-counter-test"
            command = [
                compiler,
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "firmware/native_transport"),
                str(ROOT / "firmware/native_transport/bookoo_scale_att_diag.c"),
                str(ROOT / "tools/test_bookoo_att_rx_diag.c"),
                "-o",
                str(executable),
            ]
            built = subprocess.run(command, text=True, capture_output=True,
                                  check=False)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(executable)], text=True, capture_output=True,
                                 check=False)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
