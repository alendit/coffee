"""Focused CoreS3 OTA identity, payload, layout, and activation witnesses."""

import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import struct
import tempfile
import unittest

from tools import ota_bundle, ota_layout, release_payload
from tools.data_plane_test_source import data_plane_source_for_test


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
                str(ROOT / "firmware/native_transport/ota_transaction.c"),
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

    def test_sd_ota_long_filename_configs_cover_generated_image_names(self):
        native = data_plane_source_for_test(__file__, 'test_sd_ota_long_filename_configs_cover_generated_image_names')
        recovery = (ROOT / "firmware/recovery/main/recovery_main.c").read_text()
        transaction_header = (ROOT / "firmware/native_transport/ota_transaction.h").read_text()
        main_patch = (ROOT / "firmware/native_transport/sdkconfig-coffee-ota.patch").read_text()
        recovery_defaults = (ROOT / "firmware/recovery/sdkconfig.defaults").read_text()

        id_match = re.search(r"^#define COFFEE_OTA_ID_HEX_LENGTH (\d+)$",
                             transaction_header, re.MULTILINE)
        self.assertIsNotNone(id_match)
        transaction_id_chars = int(id_match.group(1))
        self.assertIn('command.transaction_id, "part"', native)
        self.assertIn('transaction_id, "candidate"', native)
        self.assertIn('transaction_id, "backup"', native)
        self.assertIn('coffee_text_append(&output_text, backup_path);', native)
        self.assertIn('coffee_text_append(&output_text, ".tmp");', native)
        self.assertIn("backup_temp", native)
        self.assertIn('"candidate" : "backup"', recovery)
        self.assertIn('coffee_text_append(&output_text, OTA_DIRECTORY "/");',
                      recovery)
        self.assertIn('coffee_text_append(&output_text, record->transaction_id);',
                      recovery)
        self.assertIn('coffee_text_append(&output_text, suffix);', recovery)

        # backup_temp adds .tmp to the transaction-id + .backup basename.
        suffixes = ("part", "candidate", "backup", "backup.tmp")
        longest_basename = max(transaction_id_chars + 1 + len(suffix)
                               for suffix in suffixes)
        self.assertEqual(longest_basename, 75)

        main_max = re.search(r"^\+CONFIG_FATFS_MAX_LFN=(\d+)$",
                             main_patch, re.MULTILINE)
        recovery_max = re.search(r"^CONFIG_FATFS_MAX_LFN=(\d+)$",
                                 recovery_defaults, re.MULTILINE)
        self.assertIsNotNone(main_max)
        self.assertIsNotNone(recovery_max)
        self.assertRegex(main_patch, r"(?m)^\+CONFIG_FATFS_LFN_HEAP=y$")
        self.assertRegex(recovery_defaults, r"(?m)^CONFIG_FATFS_LFN_HEAP=y$")
        for setting in (
                "CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y",
                "CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER=y",
                "CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U64=y"):
            self.assertIn("+" + setting, main_patch)
        self.assertGreaterEqual(int(main_max.group(1)), longest_basename)
        self.assertGreaterEqual(int(recovery_max.group(1)), longest_basename)

    def test_recovery_stack_budget_uses_serial_scratch_and_phase_watermarks(self):
        recovery = (ROOT / "firmware/recovery/main/recovery_main.c").read_text()
        verifier = (ROOT / "firmware/recovery/main/recovery_image_verifier.c").read_text()
        component = (ROOT / "firmware/recovery/main/CMakeLists.txt").read_text()
        defaults = (ROOT / "firmware/recovery/sdkconfig.defaults").read_text()

        self.assertRegex(defaults, r"(?m)^CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192$")
        self.assertIn("#define RECOVERY_STACK_RESERVE_BYTES 2048", recovery)
        self.assertIn("static uint8_t s_image_scratch[IMAGE_CHUNK_BYTES];", recovery)
        self.assertIn("uxTaskGetStackHighWaterMark(NULL)", recovery)
        self.assertIn('"phase=%s stack_min_free_bytes=%u"', recovery)
        self.assertIn('"recovery error phase=%s stack_min_free_bytes=%u:', recovery)
        self.assertIn('"recovery_image_verifier.c"', component)
        self.assertIn("coffee_recovery_verify_image_file(", recovery)
        self.assertIn("COFFEE_RECOVERY_YIELD_INTERVAL_BYTES", verifier)

        functions = (
            ("static bool copy_file_to_main(", "\nstatic bool partition_sha256(", True),
            ("static bool partition_sha256(", "\ntypedef struct {", False),
        )
        for start, end, phase_wrapped in functions:
            body_start = recovery.index(start)
            body = recovery[body_start:recovery.index(end, body_start)]
            self.assertIn("s_image_scratch", body)
            self.assertNotIn("uint8_t buffer[IMAGE_CHUNK_BYTES]", body)
            if phase_wrapped:
                loop_start = body.index("while (remaining != 0)")
                loop_end = body.index("fclose(file)", loop_start)
                self.assertNotIn("log_recovery_phase(", body[loop_start:loop_end])
            else:
                self.assertNotIn("log_recovery_phase(", body)

        for phase in ("recovery-start", "sd-mount", "sd-mounted",
                      "journal-load", "journal-loaded", "transaction-step",
                      "transaction-step-result"):
            self.assertIn('log_recovery_phase("%s")' % phase, recovery)
        self.assertIn('"verify-candidate-file"', recovery)
        self.assertIn('"copy-candidate-main"', recovery)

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
        component = (ROOT / "firmware/recovery/main/CMakeLists.txt").read_text()
        app = recovery[recovery.index("void app_main(void)"):]
        lcd_start = recovery.index("static bool deassert_shared_lcd_cs(void)")
        lcd_end = recovery.index("static bool init_recovery_usb_console(void)", lcd_start)
        lcd_helper = recovery[lcd_start:lcd_end]

        self.assertRegex(defaults, r"(?m)^CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y$")
        self.assertRegex(defaults, r"(?m)^# CONFIG_ESP_CONSOLE_UART_DEFAULT is not set$")
        self.assertRegex(defaults, r"(?m)^# CONFIG_ESP_CONSOLE_USB_CDC is not set$")
        self.assertIn('"recovery_platform.c"', component)
        self.assertIn("esp_driver_i2c", component)
        self.assertIn("esp_driver_usb_serial_jtag", component)
        self.assertIn("bus_config.i2c_port = I2C_NUM_1", recovery)
        self.assertIn("bus_config.sda_io_num = GPIO_NUM_12", recovery)
        self.assertIn("bus_config.scl_io_num = GPIO_NUM_11", recovery)
        self.assertIn("usb_serial_jtag_driver_install", recovery)
        self.assertIn("usb_serial_jtag_vfs_use_driver", recovery)
        self.assertIn("pdMS_TO_TICKS(500)", recovery)
        self.assertIn("usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(200))", recovery)
        self.assertLess(app.index("init_recovery_usb_console()"),
                        app.index('log_recovery_phase("recovery-start")'))
        self.assertLess(app.index("enable_core_s3_sd_power()"),
                        app.index("deassert_shared_lcd_cs()"))
        self.assertLess(app.index("deassert_shared_lcd_cs()"),
                        app.index("mount_sd(&card)"))
        self.assertIn("GPIO_NUM_3", lcd_helper)
        self.assertIn("gpio_set_level(GPIO_NUM_3, 1)", lcd_helper)
        self.assertIn("gpio_config(&config)", lcd_helper)
        self.assertIn("config.mode = GPIO_MODE_INPUT_OUTPUT", lcd_helper)
        self.assertLess(lcd_helper.index("config.mode = GPIO_MODE_INPUT_OUTPUT"),
                        lcd_helper.index("gpio_get_level(GPIO_NUM_3)"))
        self.assertIn("gpio_get_level(GPIO_NUM_3) == 1", lcd_helper)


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
