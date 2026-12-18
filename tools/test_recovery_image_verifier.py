"""Production-linked recovery image verification witnesses."""

import json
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


if __name__ == "__main__":
    unittest.main()
