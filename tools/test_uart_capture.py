"""Production capture admission stays independent of live telemetry."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"


class UartCaptureTests(unittest.TestCase):
    def test_native_admission_persistence_and_telemetry(self):
        source = read_native_source((NATIVE / "coffee_uart.c"))
        sections = []
        for first, last in (
            ("// Only raw diagnostic log admission is optional.",
             "\nbool coffee_uart_storage_pop("),
            ("static bool ensure_storage_record_ring(void) {",
             "\nstatic MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_uart_uart_capture_settings_obj,"),
        ):
            start = source.index(first)
            sections.append(source[start:source.index(last, start)])
        with tempfile.TemporaryDirectory(prefix="coffee-uart-capture-") as tmp:
            path = Path(tmp)
            (path / "uart_capture_bridge.inc").write_text("\n".join(sections))
            binary = path / "capture"
            build = subprocess.run([
                shutil.which("cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(NATIVE), "-I", str(path),
                str(ROOT / "tools/native_transport/test_uart_capture.c"),
                str(NATIVE / "transport_core.c"), "-o", str(binary),
            ], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=5)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("telemetry in both modes", run.stdout)


if __name__ == "__main__":
    unittest.main()
