import tempfile
from pathlib import Path
from types import SimpleNamespace
import unittest

from firmware import boot_diagnostics


class BootDiagnosticsTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        root = Path(self.temporary.name)
        self.original = (boot_diagnostics.LOG_PATH,
                         boot_diagnostics.PREVIOUS_LOG_PATH,
                         boot_diagnostics.MAX_BYTES,
                         boot_diagnostics._ticks_ms)
        boot_diagnostics.LOG_PATH = str(root / "boot.log")
        boot_diagnostics.PREVIOUS_LOG_PATH = str(root / "boot.previous.log")
        boot_diagnostics.MAX_BYTES = 80
        boot_diagnostics._ticks_ms = lambda: 42

    def tearDown(self):
        (boot_diagnostics.LOG_PATH,
         boot_diagnostics.PREVIOUS_LOG_PATH,
         boot_diagnostics.MAX_BYTES,
         boot_diagnostics._ticks_ms) = self.original
        self.temporary.cleanup()

    def test_append_is_single_line_and_bounded(self):
        boot_diagnostics.append("wifi\nwait", status=-1, message="x" * 200)
        line = Path(boot_diagnostics.LOG_PATH).read_text()
        self.assertEqual(line.count("\n"), 1)
        self.assertIn("ticks_ms=42 stage=wifi wait", line)
        self.assertIn("status=-1", line)
        self.assertLessEqual(len(line.split("message=", 1)[1].split(" ", 1)[0]), 160)

    def test_rotation_preserves_previous_log(self):
        old = b"old diagnostic\n" * 8
        Path(boot_diagnostics.LOG_PATH).write_bytes(old)
        boot_diagnostics.append("next-boot")
        self.assertEqual(Path(boot_diagnostics.PREVIOUS_LOG_PATH).read_bytes(), old)
        self.assertIn(b"stage=next-boot", Path(boot_diagnostics.LOG_PATH).read_bytes())

    def test_tail_is_bounded_and_missing_is_empty(self):
        Path(boot_diagnostics.LOG_PATH).write_bytes(b"0123456789")
        self.assertEqual(boot_diagnostics.tail(limit=4), b"6789")
        self.assertEqual(boot_diagnostics.tail("missing", limit=4), b"")

    def test_reset_and_wifi_status_names_are_symbolic(self):
        machine = SimpleNamespace(PWRON_RESET=1, HARD_RESET=2)
        network = SimpleNamespace(STAT_CONNECTING=1, STAT_GOT_IP=3)
        self.assertEqual(boot_diagnostics.reset_cause_name(2, machine), "HARD_RESET")
        self.assertEqual(boot_diagnostics.wifi_status_name(1, network), "STAT_CONNECTING")
        self.assertEqual(boot_diagnostics.wifi_status_name(-99, network), "unknown")


if __name__ == "__main__":
    unittest.main()
