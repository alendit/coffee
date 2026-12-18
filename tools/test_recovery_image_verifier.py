"""Production-linked recovery image verification witnesses."""

import hashlib
import json
import struct
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args


ROOT = Path(__file__).resolve().parents[1]


class RecoveryImageVerifierTests(unittest.TestCase):
    def test_one_pass_integrity_and_failure_boundaries(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        pkg_config = shutil.which("pkg-config")
        if compiler is None or pkg_config is None:
            self.skipTest("C compiler and pkg-config are required")
        openssl = subprocess.run(
            [pkg_config, "--cflags", "--libs", "openssl"],
            capture_output=True, text=True, check=False)
        if openssl.returncode != 0:
            self.skipTest("OpenSSL development files are required by the host SHA shim")

        verifier = ROOT / "firmware/recovery/main/recovery_image_verifier.c"
        harness = ROOT / "tools/native_transport/test_recovery_image_verifier.c"
        shims = ROOT / "tools/native_transport/ota_image_verifier_test_shims"
        hooks = shims / "verify_test_hooks.h"
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "recovery-image-verifier-test"
            image = Path(temporary) / "fixture.bin"
            command = [
                compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror",
                "-DCOFFEE_OTA_VERIFY_FREAD=test_counted_fread",
                "-include", str(hooks),
                "-I", str(shims),
                "-I", str(ROOT / "firmware/recovery/main"),
                "-I", str(ROOT / "firmware/native_transport"),
                str(harness), str(verifier), *shlex.split(openssl.stdout),
                *rust_link_args(feature="image-host"),
                "-o", str(binary),
            ]
            built = subprocess.run(command, capture_output=True, text=True,
                                   check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary), str(image)],
                                       capture_output=True, text=True,
                                       check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)

            self.check_sd_recovery(compiler, shims, shlex.split(openssl.stdout),
                                   Path(temporary))

            # Exercise the actual multi-segment ESP image and its embedded
            # identity when the host suite runs against a stamped bundle.
            if output := os.getenv("COFFEE_BUILD_OUTPUT"):
                bundle = Path(output)
                manifest = json.loads((bundle / "manifest.json").read_text())
                main = manifest["ota"]["firmware"]
                completed = subprocess.run(
                    [str(binary), "--verify", str(bundle / main["path"]),
                     str(main["bytes"]), main["sha256"], manifest["release_id"]],
                    capture_output=True, text=True, check=False)
                self.assertEqual(completed.returncode, 0, completed.stderr)


    def check_sd_recovery(self, compiler, shims, openssl, folder):
        native = ROOT / "firmware/native_transport"
        main = ROOT / "firmware/recovery/main"
        harness = ROOT / "tools/native_transport/test_sd_recovery.c"
        binary = folder / "test-sd-recovery"
        subprocess.run([
            compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
            "-Wall", "-Wextra", "-Werror", "-I", str(shims), "-I", str(main),
            "-I", str(native), str(harness), str(native / "ota_journal.c"),
            "-DCOFFEE_BOOT_FIXTURE", "-DCOFFEE_JOURNAL_MAP", str(ROOT / "tools/fixtures/recovery_lcd_cs.c"),
            *openssl, *rust_link_args(feature="boot-host"), "-o", str(binary),
        ], check=True)

        # The release marker straddles a 64 KiB yield boundary. The last
        # write is partial. Candidate and rollback have different extents.
        args = [str(binary)]
        for kind, digit, extra in (("candidate", "c", 1), ("backup", "b", 513)):
            payload = bytearray(65529) + b"COFFEE_RELEASE_ID:" + (digit * 64).encode() + bytes(extra)
            header = bytes([0xE9, 1]) + bytes(21) + bytes([1])
            image = header + struct.pack("<II", 0x3f400020, len(payload)) + payload
            xor = 0xef
            for value in payload:
                xor ^= value
            image += bytes(15 - len(image) % 16) + bytes([xor])
            image += hashlib.sha256(image).digest()
            (folder / ("a" * 64 + "." + kind)).write_bytes(image)
            args.extend((str(len(image)), hashlib.sha256(image).hexdigest()))
        result = subprocess.run(args, cwd=folder, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
