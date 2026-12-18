"""Production-linked portable witnesses for the two-slot USB OTA core."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.rust_host import rust_link_args
from tools.native_source import extract_function, read_native_source


ROOT = Path(__file__).resolve().parents[1]


class UsbOtaPocTests(unittest.TestCase):
    def test_state_and_recovery_core(self):
        compiler = shutil.which("cc")
        if compiler is None:
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "usb-ota-poc-test"
            compile_result = subprocess.run([
                compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror", "-pedantic",
                "-I", str(ROOT / "firmware/native_transport"),
                str(ROOT / "tools/native_transport/test_usb_ota_poc.c"),
                *rust_link_args(), "-o", str(binary),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(compile_result.returncode, 0,
                             compile_result.stderr)
            result = subprocess.run([str(binary)], check=False,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("state/recovery witnesses passed", result.stdout)

    def test_production_recovery_copy_profile_counts_and_failures(self):
        compiler = shutil.which("c++")
        if compiler is None:
            self.skipTest("C++ compiler unavailable")
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "recovery-profile"
            built = subprocess.run([
                compiler, "-std=c++17", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror", "-I",
                str(ROOT / "firmware/native_transport"),
                "-I", str(ROOT / "firmware/recovery/main"),
                str(ROOT / "tools/native_transport/test_usb_ota_poc_recovery_profile.cpp"),
                *rust_link_args(feature="recovery-host"), "-o", str(binary),
            ], capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_production_storage_writer_preserves_usb_and_http_sync_boundaries(self):
        compiler = shutil.which("cc")
        cxx = shutil.which("c++")
        if compiler is None or cxx is None:
            self.skipTest("C/C++ compiler unavailable")
        native = read_native_source("data_plane.cpp")
        def body(start, end):
            first = native.index(start)
            return native[first:native.index(end, first)]

        fixture = (ROOT / "tools/native_transport/test_usb_ota_poc_receive.cpp").read_text()
        fixture = fixture.replace("// COFFEE_RECEIVE_PLATFORM", "\n".join((
            body("void set_job(uint32_t id,", "bool complete_job_payload("),
            body("uint32_t new_job(uint8_t kind,", "void set_job_file("),
            body("bool valid_ota_id(", "void record_ota_rebooting_frame("),
            extract_function(native, 'extern "C" bool coffee_data_plane_usb_ota_poc_diagnostics('),
            extract_function(native, "bool enqueue_ota(OtaCommand *command)"),
            body("static uint32_t submit_update(", "static bool dual_slot_ota_status("),
            extract_function(native, 'extern "C" uint32_t coffee_data_plane_ota_confirm_boot('),
            body('extern "C" bool coffee_data_plane_usb_ota_poc_status(',
                 'extern "C" bool coffee_data_plane_usb_ota_poc_diagnostics('),
            body("static bool dual_slot_ota_status(",
                 'extern "C" bool coffee_data_plane_ota_status('),
        )))
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            for name in ('freertos/FreeRTOS.h', 'freertos/queue.h',
                         'freertos/semphr.h', 'freertos/task.h',
                         'freertos/idf_additions.h',
                         'esp_heap_caps.h', 'esp_timer.h'):
                stub = directory / name
                stub.parent.mkdir(parents=True, exist_ok=True)
                stub.write_text('#include "network_test_platform.h"\n')
            fixture_path = directory / "receive.cpp"
            binary = directory / "receive"
            fixture_path.write_text(fixture)
            journal_object = directory / "journal.o"
            subprocess.run([compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                            "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "firmware/native_transport"), "-c",
                            "-DCOFFEE_JOURNAL_MAP", str(ROOT / "firmware/native_transport/ota_journal.c"),
                            "-o", str(journal_object)], check=True)
            built_fixture = subprocess.run([
                cxx, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                "-I", str(directory),
                "-I", str(ROOT / "tools/native_transport"),
                "-I", str(ROOT / "firmware/native_transport"),
                str(fixture_path),
                str(ROOT / "firmware/native_transport/network_stream.cpp"),
                str(journal_object), *rust_link_args(feature="update-host"), "-o", str(binary),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(built_fixture.returncode, 0, built_fixture.stderr)
            result = subprocess.run([str(binary)], check=False, cwd=directory,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("writer/finalizer ownership witnesses passed",
                          result.stdout)

    def test_native_receiver_keeps_payload_out_of_python_and_network(self):
        source = (ROOT / "firmware/native_transport/coffee_usb.c").read_text()
        receiver_start = source.index("static mp_obj_t coffee_usb_ota_poc_receive(")
        receiver = source[receiver_start:
                          source.index("static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(",
                                       receiver_start)]
        self.assertIn("coffee_usb_bulk_read(buffer", receiver)
        self.assertIn("coffee_data_plane_usb_ota_poc_receive_write", receiver)
        self.assertLess(receiver.index("coffee_usb_bulk_read(buffer"),
                        receiver.index("coffee_data_plane_usb_ota_poc_receive_write"))
        self.assertLess(receiver.index("coffee_data_plane_usb_ota_poc_receive_write"),
                        receiver.index("coffee_usb_poc_emit_ack"))
        self.assertNotIn("MICROPY_EVENT_POLL_HOOK", receiver)
        self.assertNotIn("socket", receiver)
        self.assertIn("static void yield_usb_poc_reader", source)
        self.assertIn("vTaskDelay(1)", source)

    def test_recovery_and_main_owner_wiring_preserves_authority_order(self):
        native = read_native_source("data_plane.cpp")
        component = (ROOT / "firmware/native_transport/micropython.cmake").read_text()
        recovery_component = (
            ROOT / "firmware/recovery/main/CMakeLists.txt").read_text()
        startup_patch = (
            ROOT / "firmware/upstream/main.patch").read_text()

        self.assertEqual(component.count("${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc_nvs.c"), 2)
        self.assertIn('"../../native_transport/usb_ota_poc_nvs.c"', recovery_component)
        self.assertIn("PRIV_REQUIRES esp_timer", recovery_component)
        self.assertLess(startup_patch.index("coffee_ota_watchdog_start();"),
                        startup_patch.index(
                            "coffee_usb_ota_poc_test_hold_if_requested();"))
        nvs = (ROOT / "firmware/native_transport/usb_ota_poc_nvs.c").read_text()
        self.assertIn("ESP_ERR_NVS_NOT_FOUND", nvs)
        self.assertIn("COFFEE_USB_OTA_POC_LOOKUP_CORRUPT", nvs)
        self.assertIn("nvs_set_blob", nvs)
        self.assertIn("nvs_commit(handle)", nvs)
        self.assertIn('"usb_poc_diag"', nvs)
        self.assertIn("nvs_set_u64", nvs)
        self.assertIn("nvs_get_u64", nvs)
        self.assertIn('"rec_entry_us"', nvs)
        self.assertIn('"rec_mount_us"', nvs)
        self.assertIn('"rec_copy_us"', nvs)
        self.assertIn('"rec_select_us"', nvs)
        self.assertIn('"main_health_us"', nvs)
        self.assertIn('"copy_profile"', nvs)
        self.assertIn("coffee_usb_ota_poc_nvs_recovery_profile_write", nvs)
        self.assertIn("nvs_get_blob", nvs)
        self.assertIn("profile_result != ESP_OK", nvs)
        self.assertIn("profile->valid != 1U", nvs)
        self.assertIn("nvs_set_blob(", nvs)
        self.assertIn("memset(&diagnostics->recovery_profile, 0", nvs)

        status_binding = read_native_source((ROOT / "firmware/native_transport/coffee_uart.c"))
        self.assertIn("coffee_data_plane_usb_ota_poc_diagnostics(&diagnostics)",
                      status_binding)
        self.assertNotIn("coffee_usb_ota_poc_nvs_diagnostics_read(&diagnostics)",
                         status_binding)
        self.assertIn('"recovery_entry_us"', status_binding)
        self.assertIn('"recovery_select_us"', status_binding)
        self.assertIn("MP_QSTR_recovery_profile", status_binding)
        self.assertIn("MP_QSTR_valid, mp_const_true", status_binding)
        self.assertIn("MP_QSTR_flash_write_us", status_binding)
        self.assertIn("MP_QSTR_source_generation", status_binding)
        main = (ROOT / "firmware/main.py").read_text()
        transport = (ROOT / "firmware/native_transport_profile.py").read_text()
        self.assertIn('"usb_ota_poc": usb_ota_poc', main)
        self.assertIn("def usb_ota_poc_status(self):", transport)


if __name__ == "__main__":
    unittest.main()
