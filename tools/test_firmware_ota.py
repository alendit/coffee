"""Focused CoreS3 OTA identity, payload, layout, and activation witnesses."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import struct
import tempfile
import unittest

from tools.rust_host import rust_link_args
from tools import ota_bundle, ota_layout, release_payload
from tools.check_storage_startup_stack import _parse_frames


ROOT = Path(__file__).resolve().parents[1]


class ReleasePayloadTests(unittest.TestCase):
    def setUp(self):
        self.files = {
            "controller/main.py": b"boot revision one\n",
            "controller/workspace.py": b"workspace source\n",
            "browser/index.html": b"<html>release one</html>\n",
        }

    def test_identity_is_canonical_and_changes_with_any_release_content(self):
        payload, release_id, _ = release_payload.build_payload(self.files)
        reversed_payload, reversed_id, _ = release_payload.build_payload(
            dict(reversed(list(self.files.items()))))
        self.assertEqual(payload, reversed_payload)
        self.assertEqual(release_id, reversed_id)
        self.assertEqual(release_payload.parse_payload(payload),
                         (release_id, dict(sorted(self.files.items()))))

        changed = dict(self.files)
        changed["browser/index.html"] = b"<html>release two</html>\n"
        _, changed_id, _ = release_payload.build_payload(changed)
        self.assertNotEqual(release_id, changed_id)

    def test_payload_limit_boundary_and_oversize_diagnostic(self):
        limit = release_payload.MAX_PAYLOAD_BYTES
        path = "browser/limit.bin"
        path_bytes = path.encode("utf-8")
        exact_content = b"x" * (limit - release_payload.ENTRY.size - len(path_bytes))
        payload, _, _ = release_payload.build_payload({path: exact_content})
        self.assertEqual(len(payload) - release_payload.HEADER.size, limit)
        self.assertEqual(release_payload.parse_payload(payload)[1][path], exact_content)

        too_large = {path: exact_content + b"x"}
        message = "release payload body is %d bytes; limit is %d bytes" % (
            limit + 1, limit)
        with self.assertRaisesRegex(release_payload.PayloadError, message):
            release_payload.build_payload(too_large)

        content = too_large[path]
        body = release_payload.ENTRY.pack(len(path_bytes), len(content),
            hashlib.sha256(content).digest()) + path_bytes + content
        oversized = release_payload.HEADER.pack(release_payload.MAGIC, 1,
            hashlib.sha256(body).digest()) + body
        with self.assertRaisesRegex(release_payload.PayloadError, message):
            release_payload.parse_payload(oversized)

    def test_payload_rejects_bad_outer_and_per_file_digests(self):
        payload, release_id, _ = release_payload.build_payload(self.files)
        tampered = bytearray(payload)
        tampered[-1] ^= 1
        with self.assertRaisesRegex(release_payload.PayloadError,
                                   "identity digest"):
            release_payload.parse_payload(bytes(tampered))

        header = release_payload.HEADER
        entry = release_payload.ENTRY
        magic, count, _ = header.unpack_from(payload, 0)
        body = bytearray(payload[header.size:])
        path_length, content_length, _ = entry.unpack_from(body, 0)
        content_offset = entry.size + path_length
        body[content_offset] ^= 1
        new_outer_digest = hashlib.sha256(body).digest()
        forged_outer = header.pack(magic, count, new_outer_digest) + bytes(body)
        with self.assertRaisesRegex(release_payload.PayloadError,
                                   "file digest"):
            release_payload.parse_payload(forged_outer)

    def test_payload_rejects_private_and_escaping_paths(self):
        for path in ("../secret.py", "controller/../secret.py",
                     "controller/coffee_secrets.py",
                     "controller/workspace_secrets.py",
                     "controller/hardware.json", "/browser/index.html",
                     "controller//main.py"):
            with self.subTest(path=path), self.assertRaises(
                    release_payload.PayloadError):
                release_payload.build_payload({path: b"private"})

    def test_native_payload_source_embeds_content_identity(self):
        payload, release_id, _ = release_payload.build_payload(self.files)
        source = release_payload.render_c_source(payload, release_id)
        self.assertIn('const char coffee_release_payload_id[] = "%s";' % release_id,
                      source)
        self.assertIn("coffee_release_payload_size", source)
        self.assertIn("COFFEE_RELEASE_ID:" + release_id, source)
        self.assertNotIn("private-password", source)


class OtaLayoutTests(unittest.TestCase):
    def test_real_journal_slot_reuse_and_interrupted_write(self):
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "journal-test"
            subprocess.run([
                compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                "-DCOFFEE_OTA_JOURNAL_TESTING",
                "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(ROOT / "tools/native_transport/test_ota_journal.c"),
                str(ROOT / "firmware/native_transport/ota_journal.c"),
                str(ROOT / "firmware/native_transport/ota_transaction.c"), *rust_link_args(),
                "-o", str(binary),
            ], check=True, capture_output=True, text=True)
            subprocess.run([str(binary), temporary], check=True,
                           capture_output=True, text=True)

    def test_partition_table_matches_both_slot_sizes_and_preserves_storage(self):
        path = ROOT / "firmware" / "partitions_coffee_ota.csv"
        layout = ota_layout.validate_partition_csv(path)
        self.assertEqual(layout["ota_0"], ("app", "ota_0", 0x10000, 0xE00000))
        self.assertEqual(layout["ota_1"], ("app", "ota_1", 0xE10000, 0x100000))
        self.assertEqual(layout["storage"], ("data", "spiffs", 0xF60000, 0x0A0000))
        self.assertEqual(layout["otadata"], ("data", "ota", 0xF5E000, 0x2000))

    def test_partition_drift_and_recovery_slot_overflow_are_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "partitions.csv"
            rows = (ROOT / "firmware" / "partitions_coffee_ota.csv").read_text()
            path.write_text(rows.replace("0xE10000,0x100000", "0xE00000,0x100000"))
            with self.assertRaisesRegex(ValueError, "accepted OTA layout"):
                ota_layout.validate_partition_csv(path)

            image = Path(temporary) / "recovery.bin"
            image.write_bytes(b"x" * (0x100000 + 1))
            with self.assertRaisesRegex(ValueError, "outside its"):
                ota_layout.validate_app_image(image, "ota_1")

    def test_ota_filesystems_accept_transaction_backup_names(self):
        workspace = os.environ.get("COFFEE_BUILD_WORKSPACE")
        if not workspace:
            self.skipTest("requires a completed main and recovery build")
        main = Path(os.environ["COFFEE_DIAG_BUILD_PATH"]) / "config/sdkconfig.h"
        recovery = Path(workspace) / "recovery-sdkconfig"
        longest_name = hashlib.sha256(b"transaction").hexdigest() + ".backup.tmp"
        for config in (main, recovery):
            with self.subTest(config=config):
                values = config.read_text()
                self.assertRegex(values, r"(?m)^(?:#define )?CONFIG_FATFS_LFN_(?:HEAP|STACK)(?: 1|=y)$")
                maximum = re.search(r"(?m)^(?:#define )?CONFIG_FATFS_MAX_LFN[ =](\d+)$", values)
                self.assertIsNotNone(maximum)
                self.assertGreaterEqual(int(maximum[1]), len(longest_name))

    def test_built_recovery_frames_fit_below_historical_image_buffer_size(self):
        workspace = os.environ.get("COFFEE_BUILD_WORKSPACE")
        if not workspace:
            self.skipTest("requires the built recovery ELF and pinned Xtensa tools")
        config = (Path(workspace) / "recovery-sdkconfig").read_text()
        stack_size = re.search(r"(?m)^CONFIG_ESP_MAIN_TASK_STACK_SIZE=(\d+)$", config)
        self.assertIsNotNone(stack_size)
        self.assertGreaterEqual(int(stack_size[1]), 8192, "recovery main task stack budget")
        output = Path(os.environ.get("COFFEE_BUILD_OUTPUT", Path(workspace) / "artifact"))
        elf = output / "recovery.elf"
        symbols = subprocess.check_output(
            ["xtensa-esp32s3-elf-nm", "-S", "-l", str(elf)], text=True)
        frames = _parse_frames(subprocess.check_output(
            ["xtensa-esp32s3-elf-readelf", "--debug-dump=frames", str(elf)], text=True))
        # The recovery incident put 2 KiB image buffers on app_main's stack.
        # Inspect every recovery-owned function, including inlined code in its caller.
        owners = [line.split() for line in symbols.splitlines()
                  if "/firmware/recovery/main/" in line
                  and (" T " in line or " t " in line)]
        self.assertTrue(owners, "recovery ELF has no recovery-owned function symbols")
        for address, _, _, name, *_ in owners:
            sizes = frames.get(int(address, 16))
            self.assertTrue(sizes, "missing stack frame for " + name)
            self.assertLess(max(sizes), 2048, name)

    def test_recovery_platform_register_and_yield_contracts(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        if compiler is None:
            self.skipTest("a C compiler is required for the recovery platform witness")
        platform = ROOT / "firmware/recovery/main/recovery_platform.c"
        harness = ROOT / "tools/native_transport/test_recovery_platform.c"
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "test_recovery_platform"
            built = subprocess.run(
                [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                 "-I", str(platform.parent), str(platform), str(harness),
                 "-o", str(binary)], text=True, capture_output=True,
                check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], text=True,
                                       capture_output=True, check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_recovery_console_power_and_shared_lcd_cs_precede_sd_mount(self):
        recovery = (ROOT / "firmware/recovery/main/recovery_main.c").read_text()
        defaults = (ROOT / "firmware/recovery/sdkconfig.defaults").read_text()
        app = recovery[recovery.index("void app_main(void)"):]
        # On CoreS3 the LCD and SD card share SPI. Recovery has to power the
        # card and release the LCD before the first mount, including on cold boot.
        self.assertRegex(defaults, r"(?m)^CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y$")
        self.assertLess(app.index("enable_core_s3_sd_power()"),
                        app.index("deassert_shared_lcd_cs()"))
        self.assertLess(app.index("deassert_shared_lcd_cs()"), app.index("mount_sd("))
        lcd_start = recovery.index("static bool deassert_shared_lcd_cs(void)")
        power_start = recovery.index("static i2c_master_dev_handle_t sd_power_device(")
        board_code = recovery[power_start:recovery.index("\n}", lcd_start) + 2]
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "lcd_cs.inc").write_text(board_code)
            executable = root / "lcd-cs"
            platform = ROOT / "firmware/recovery/main"
            subprocess.run(["cc", "-std=c99", "-I", str(root), "-I", str(platform),
                            str(platform / "recovery_platform.c"),
                            str(ROOT / "tools/fixtures/recovery_lcd_cs.c"), "-o", str(executable)],
                           check=True)
            subprocess.run([str(executable)], check=True)


class OtaBundleTests(unittest.TestCase):
    def test_bootstrap_offsets_stop_before_preserved_storage(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            components = {}
            for name in ota_bundle.COMPONENTS:
                path = root / (name + ".bin")
                path.write_bytes(name.encode())
                components[name] = path
            output = root / "bootstrap.bin"
            metadata = ota_bundle.assemble_bootstrap(
                components, output,
                ROOT / "firmware" / "partitions_coffee_ota.csv")
            self.assertEqual(output.stat().st_size, 0xF60000)
            self.assertEqual(metadata["main"]["offset"], "0x10000")
            self.assertEqual(metadata["recovery"]["offset"], "0xe10000")
            self.assertTrue(ota_bundle.verify_bootstrap(output, components))
            with output.open("rb") as image:
                image.seek(0xF5E000)
                self.assertEqual(image.read(0x2000), b"\xff" * 0x2000)

    def test_oversized_application_is_rejected_before_assembly(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            components = {}
            for name, (_, limit) in ota_bundle.COMPONENTS.items():
                path = root / (name + ".bin")
                with path.open("wb") as output:
                    output.truncate(limit + 1 if name == "recovery" else 1)
                components[name] = path
            with self.assertRaisesRegex(ValueError, "recovery binary"):
                ota_bundle.assemble_bootstrap(
                    components, root / "bootstrap.bin",
                    ROOT / "firmware" / "partitions_coffee_ota.csv")


if __name__ == "__main__":
    unittest.main()
