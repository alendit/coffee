"""Production capture admission stays independent of live telemetry."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import extract_function, read_native_source

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


class UartCaptureTests(unittest.TestCase):
    def test_native_admission_persistence_and_telemetry(self):
        source = read_native_source((NATIVE / "coffee_uart.c"))
        sections = [
            extract_function(source, signature) for signature in (
                "void coffee_history_lock(",
                "void *coffee_history_allocate(",
                "void coffee_history_free(",
                "int32_t coffee_capture_read_pref(",
                "int32_t coffee_capture_write_pref(",
                "static mp_obj_t coffee_uart_uart_capture_settings(",
            )
        ]
        with tempfile.TemporaryDirectory(prefix="coffee-uart-capture-") as tmp:
            path = Path(tmp)
            (path / "uart_capture_bridge.inc").write_text("\n".join(sections))
            binary = path / "capture"
            build = subprocess.run([
                shutil.which("cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-I", str(path),
                str(ROOT / "tools/native_transport/test_uart_capture.c"),
                *rust_link_args(feature="history-host"), "-o", str(binary),
            ], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            for scenario in ("missing", "enabled", "disabled", "corrupt", "out-of-memory"):
                with self.subTest(scenario=scenario):
                    run = subprocess.run([str(binary), scenario], capture_output=True, text=True, timeout=5)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
