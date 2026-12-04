"""Exercise analysis-copy integrity with the real Xtensa ELF and objcopy."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.check_firmware_stacks import check, verify_analysis_copy


ROOT = Path(__file__).resolve().parents[1]


class FirmwareStackTests(unittest.TestCase):
    def setUp(self):
        objcopy = shutil.which("xtensa-esp32s3-elf-objcopy")
        if objcopy is None:
            self.skipTest("requires the pinned Xtensa toolchain on PATH")
        self.objcopy = Path(objcopy)
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.original = self.root / "original.elf"
        self.analysis = self.root / "analysis.elf"
        # The checked-in plugin ELF provides real Xtensa code/allocated sections.
        # Add nonallocated metadata to exercise the analysis copy's certificate.
        frame = self.root / "frames"
        frame.write_bytes(b"unwind evidence")
        properties = self.root / "properties"
        properties.write_bytes(b"")
        self.copy("--add-section", ".debug_frame=" + str(frame),
                  "--add-section", ".xt.prop=" + str(properties),
                  ROOT / "tools/native_transport/fixtures/brew_algorithm_esp32s3.elf",
                  self.original)
        self.copy("--remove-section=.xt.prop", self.original, self.analysis)

    def copy(self, *args):
        subprocess.run([str(self.objcopy), *map(str, args)], check=True,
                       capture_output=True)

    def test_analysis_copy_preserves_real_xtensa_code_and_unwind_evidence(self):
        protected = verify_analysis_copy(self.original, self.analysis)
        self.assertIn(".text", protected)
        self.assertIn(".debug_frame", protected)

    def test_certificate_rejects_changed_code_and_unwind_evidence(self):
        for section in (".text", ".debug_frame"):
            with self.subTest(section=section):
                payload = self.root / "changed-section"
                self.copy("--dump-section", section + "=" + str(payload), self.analysis)
                raw = bytearray(payload.read_bytes())
                raw[0] ^= 1
                payload.write_bytes(raw)
                damaged = self.root / "damaged.elf"
                self.copy("--update-section", section + "=" + str(payload),
                          self.analysis, damaged)
                with self.assertRaisesRegex(ValueError, "changed allocated sections"):
                    verify_analysis_copy(self.original, damaged)

    def test_failed_real_stack_gate_removes_previous_pass_receipt(self):
        output = self.root / "checks"
        output.mkdir()
        receipt = output / "result.json"
        receipt.write_text('{"result": "PASS"}')
        # A plugin lacks the firmware telemetry owners. The actual gate must
        # reject it and cannot leave an earlier PASS for this output directory.
        with self.assertRaisesRegex(RuntimeError, "check_telemetry_stack failed"):
            check(self.original, self.objcopy.parent, output)
        self.assertFalse(receipt.exists())
        self.assertTrue((output / "check_telemetry_stack.log").read_text())


if __name__ == "__main__":
    unittest.main()
