"""Production-linked portable witnesses for the two-slot USB OTA core."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.native_source import read_native_source
from tools.data_plane_test_source import data_plane_source_for_test


ROOT = Path(__file__).resolve().parents[1]


class UsbOtaPocTests(unittest.TestCase):
    def test_activation_worker_rechecks_exact_ready_candidate_before_recovery(self):
        native = data_plane_source_for_test(__file__, 'test_activation_worker_rechecks_exact_ready_candidate_before_recovery')
        worker_start = native.index("void process_usb_ota_poc_activate(")
        worker = native[worker_start:
            native.index("const char *usb_ota_poc_receive_path(", worker_start)]
        self.assertIn("coffee_usb_ota_poc_candidate_matches", worker)
        self.assertLess(worker.index("coffee_usb_ota_poc_candidate_matches"),
                        worker.index("coffee_usb_ota_poc_activate_from_main"))
        api_start = native.index(
            'extern "C" uint32_t coffee_data_plane_usb_ota_poc_activate_expected(')
        api = native[api_start:
            native.index('extern "C" uint32_t coffee_data_plane_ota_upload_begin(',
                         api_start)]
        self.assertGreaterEqual(api.count("coffee_usb_ota_poc_candidate_matches"), 2)
        self.assertIn("expected_generation", api)
        self.assertIn("expected_slot", api)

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
                str(ROOT / "firmware/native_transport/usb_ota_poc.c"),
                "-o", str(binary),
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
        recovery = (ROOT / "firmware/recovery/main/recovery_main.c").read_text()
        helper_start = recovery.index("static void save_usb_poc_recovery_profile(")
        helper = recovery[helper_start:
            recovery.index("\nstatic void __attribute__((noreturn)) recovery_error(",
                           helper_start)]
        copy_start = recovery.index("static bool usb_poc_write_main_from_slot(")
        copy_body = recovery[copy_start:
            recovery.index("\nstatic bool usb_poc_persist(", copy_start)]
        template = (ROOT /
            "tools/native_transport/test_usb_ota_poc_recovery_profile.cpp"
        ).read_text()
        image_chunk_define = next(
            line for line in recovery.splitlines()
            if line.startswith("#define IMAGE_CHUNK_BYTES "))
        fixture = template.replace("// COFFEE_RECOVERY_IMAGE_CHUNK_BYTES",
                                  image_chunk_define)
        fixture = fixture.replace("// COFFEE_SAVE_USB_POC_RECOVERY_PROFILE", helper)
        fixture = fixture.replace("// COFFEE_USB_POC_WRITE_MAIN_FROM_SLOT",
                                  copy_body)
        with tempfile.TemporaryDirectory() as temporary:
            fixture_path = Path(temporary) / "recovery-profile.cpp"
            binary = Path(temporary) / "recovery-profile"
            fixture_path.write_text(fixture)
            built = subprocess.run([
                compiler, "-std=c++17", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror", "-I",
                str(ROOT / "firmware/native_transport"),
                str(fixture_path), "-o", str(binary),
            ], capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False)
            self.assertEqual(completed.returncode, 0,
                             completed.stdout + completed.stderr)

    def test_production_main_identity_admission_uses_embedded_release(self):
        compiler = shutil.which("cc")
        cxx = shutil.which("c++")
        if compiler is None or cxx is None:
            self.skipTest("C/C++ compiler unavailable")
        native = data_plane_source_for_test(__file__, 'test_production_main_identity_admission_uses_embedded_release')
        start = native.index("bool usb_ota_poc_partition_is_confirmed_main(")
        implementation = native[start:
            native.index("\nbool usb_ota_poc_select_recovery(", start)]
        template = (
            ROOT / "tools/native_transport/test_usb_ota_poc_main_identity.cpp"
        ).read_text()
        fixture = template.replace("// COFFEE_PRODUCTION_MAIN_IDENTITY",
                                   implementation)
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            fixture_path = directory / "main-identity.cpp"
            core_object = directory / "usb-ota-poc.o"
            binary = directory / "main-identity"
            fixture_path.write_text(fixture)
            built_core = subprocess.run([
                compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"), "-c",
                str(ROOT / "firmware/native_transport/usb_ota_poc.c"),
                "-o", str(core_object),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(built_core.returncode, 0, built_core.stderr)
            built_fixture = subprocess.run([
                cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(fixture_path), str(core_object), "-o", str(binary),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(built_fixture.returncode, 0, built_fixture.stderr)
            result = subprocess.run([str(binary)], check=False,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("uses embedded release", result.stdout)

    def test_poc_diagnostics_are_cached_and_status_does_not_read_nvs(self):
        compiler = shutil.which("c++")
        if compiler is None:
            self.skipTest("C++ compiler unavailable")
        native = data_plane_source_for_test(__file__, 'test_poc_diagnostics_are_cached_and_status_does_not_read_nvs')
        uart = read_native_source((ROOT / "firmware/native_transport/coffee_uart.c"))
        helper_start = native.index(
            "coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics(")
        helper = native[helper_start:
            native.index("bool initialize_storage(bool startup_attempt)", helper_start)]
        self.assertLess(helper.index("coffee_usb_ota_poc_nvs_load"),
                        helper.index("coffee_usb_ota_poc_nvs_diagnostics_read"))
        self.assertLess(helper.index("coffee_usb_ota_poc_nvs_diagnostics_read"),
                        helper.index("publish_usb_ota_poc_diagnostics"))
        initialize_start = native.index("bool initialize_storage(bool startup_attempt)")
        initialize = native[initialize_start:
            native.index("void shot_store_failed(", initialize_start)]
        self.assertIn("load_usb_ota_poc_state_and_diagnostics()", initialize)
        self.assertNotIn("coffee_usb_ota_poc_record_t poc_record", initialize)
        self.assertNotIn("coffee_usb_ota_poc_diagnostics_t poc_diagnostics", initialize)
        self.assertEqual(native.count("coffee_usb_ota_poc_nvs_diagnostics_read("), 1)

        status_start = uart.index("static mp_obj_t coffee_uart_usb_ota_poc_status(")
        status = uart[status_start:
            uart.index("static MP_DEFINE_CONST_FUN_OBJ_0(", status_start)]
        self.assertIn("coffee_data_plane_usb_ota_poc_diagnostics(&diagnostics)",
                      status)
        self.assertNotIn("coffee_usb_ota_poc_nvs_diagnostics_read", status)
        confirm_start = native.index("bool confirm_running_usb_ota_poc(")
        confirm = native[confirm_start:
            native.index("bool confirm_running_image(", confirm_start)]
        self.assertIn("refresh_usb_ota_poc_main_health_diagnostic(", confirm)
        self.assertIn("coffee_usb_ota_poc_main_boot_elapsed_us()", confirm)

        publish_start = native.index("void publish_usb_ota_poc_diagnostics(")
        publish = native[publish_start:
            native.index("void refresh_usb_ota_poc_main_health_diagnostic(",
                         publish_start)]
        refresh_start = native.index(
            "void refresh_usb_ota_poc_main_health_diagnostic(")
        refresh = native[refresh_start:
            native.index("bool ota_journal_files_present(", refresh_start)]
        getter_start = native.index(
            'extern "C" bool coffee_data_plane_usb_ota_poc_diagnostics(')
        getter = native[getter_start:
            native.index('static uint8_t *allocate_usb_ota_poc_receive_buffer()',
                         getter_start)]
        fixture = (ROOT / "tools/native_transport/test_usb_ota_poc_diagnostics.cpp").read_text()
        fixture = fixture.replace("// COFFEE_PUBLISH_USB_OTA_POC_DIAGNOSTICS", publish)
        fixture = fixture.replace("// COFFEE_REFRESH_USB_OTA_POC_MAIN_HEALTH", refresh)
        fixture = fixture.replace("// COFFEE_USB_OTA_POC_DIAGNOSTICS_GETTER", getter)
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            fixture_path = directory / "diagnostics.cpp"
            binary = directory / "diagnostics"
            fixture_path.write_text(fixture)
            built = subprocess.run([
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(fixture_path), "-o", str(binary),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(binary)], check=False,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertIn("avoid NVS reads and refresh health", result.stdout)

    def test_production_storage_writer_preserves_usb_and_http_sync_boundaries(self):
        compiler = shutil.which("cc")
        cxx = shutil.which("c++")
        if compiler is None or cxx is None:
            self.skipTest("C/C++ compiler unavailable")
        native = data_plane_source_for_test(__file__, 'test_production_storage_writer_preserves_usb_and_http_sync_boundaries')
        writer_helper_start = native.index("const char *write_usb_ota_poc_block(")
        writer_helper = native[writer_helper_start:
            native.index("void process_usb_ota_poc_receive_write(",
                         writer_helper_start)]
        write_start = native.index("void process_usb_ota_poc_receive_write(")
        write_body = native[write_start:
            native.index("void process_usb_ota_poc_http_stream(", write_start)]
        http_stream_start = native.index("void process_usb_ota_poc_http_stream(")
        http_stream_body = native[http_stream_start:
            native.index("void process_usb_ota_poc_receive_finish(",
                         http_stream_start)]
        finish_start = native.index("void process_usb_ota_poc_receive_finish(")
        finish_body = native[finish_start:
            native.index("void process_usb_ota_poc_receive_abort(", finish_start)]
        receive_helpers_start = native.index(
            "const char *usb_ota_poc_receive_path(")
        receive_helpers = native[receive_helpers_start:
            native.index("void fail_usb_ota_poc_receive_begin(",
                         receive_helpers_start)]
        cleanup_start = native.index("void usb_ota_poc_receive_cleanup(")
        cleanup_body = native[cleanup_start:
            native.index("void fail_usb_ota_poc_receive_begin(", cleanup_start)]
        begin_start = native.index("void process_usb_ota_poc_receive_begin(")
        begin_body = native[begin_start:
            native.index("void process_usb_ota_poc_receive_write(", begin_start)]
        self.assertNotIn("s_usb_ota_poc_last_receive_stats", cleanup_body)
        self.assertIn("memset(&s_usb_ota_poc_last_receive_stats", begin_body)
        abort_start = native.index("void process_usb_ota_poc_receive_abort(")
        abort_body = native[abort_start:
            native.index("bool confirm_running_usb_ota_poc(", abort_start)]
        api_start = native.index(
            'extern "C" bool coffee_data_plane_usb_ota_poc_receive_write(')
        api_body = native[api_start:
            native.index('extern "C" bool coffee_data_plane_usb_ota_poc_receive_finish(',
                         api_start)]
        finish_api_start = native.index(
            'extern "C" bool coffee_data_plane_usb_ota_poc_receive_finish(')
        finish_api = native[finish_api_start:
            native.index('extern "C" bool coffee_data_plane_usb_ota_poc_receive_abort(',
                         finish_api_start)]
        status_start = native.index(
            'extern "C" bool coffee_data_plane_usb_ota_poc_status(')
        status_api = native[status_start:
            native.index('extern "C" bool coffee_data_plane_usb_ota_poc_diagnostics(',
                         status_start)]
        dual_status_start = native.index("static void copy_poc_upload_identity(")
        dual_status_body = native[dual_status_start:
            native.index('extern "C" bool coffee_data_plane_ota_status(',
                         dual_status_start)]
        http_api_start = native.index(
            'extern "C" uint32_t coffee_data_plane_usb_ota_poc_http_receive_stream(')
        http_api_body = native[http_api_start:
            native.index('extern "C" uint32_t coffee_data_plane_usb_ota_poc_provision(',
                         http_api_start)]
        abort_api_start = native.index(
            'extern "C" bool coffee_data_plane_usb_ota_poc_receive_abort(')
        abort_api_body = native[abort_api_start:
            native.index('extern "C" uint32_t coffee_data_plane_usb_ota_poc_http_receive_stream(',
                         abort_api_start)]
        self.assertLess(writer_helper.index("fwrite("),
                        writer_helper.index("s_usb_ota_poc_fwrite_us +="))
        self.assertLess(writer_helper.index("mbedtls_sha256_update"),
                        writer_helper.index("s_usb_ota_poc_sha_update_us +="))
        self.assertIn("write_usb_ota_poc_block", write_body)
        self.assertIn("coffee_network_stream_start", http_stream_body)
        self.assertIn("coffee_network_stream_finish", http_stream_body)
        self.assertLess(http_stream_body.index("written != command.length"),
                        http_stream_body.index("sync_file("))
        self.assertLess(http_stream_body.index("sync_file("),
                        http_stream_body.index("s_usb_ota_poc_http_durable_bytes ="))
        self.assertIn("s_usb_ota_poc_http_durable_bytes", http_stream_body)
        self.assertIn("coffee_usb_ota_poc_candidate_matches", native)
        self.assertIn("s_usb_ota_poc_last_receive_stats.finish_us", finish_body)
        self.assertLess(api_body.index("wait_usb_ota_poc_command"),
                        api_body.index("s_usb_ota_poc_storage_wait_us +="))
        template = (
            ROOT / "tools/native_transport/test_usb_ota_poc_receive.cpp"
        ).read_text()
        fixture = template.replace("// COFFEE_RECEIVE_HELPERS", receive_helpers)
        allocation_start = native.index("static uint8_t *allocate_usb_ota_poc_receive_buffer()")
        allocation = native[allocation_start:
            native.index("static bool usb_ota_poc_receive_begin_impl(", allocation_start)]
        fixture = fixture.replace("// COFFEE_RECEIVE_ALLOCATION", allocation)
        fixture = fixture.replace("// COFFEE_STATUS_API", status_api)
        fixture = fixture.replace("// COFFEE_DUAL_SLOT_UPLOAD_STATUS",
                                  dual_status_body)
        fixture = fixture.replace("// COFFEE_WRITE_POC_BLOCK", writer_helper)
        fixture = fixture.replace("// COFFEE_PROCESS_RECEIVE_WRITE", write_body)
        fixture = fixture.replace("// COFFEE_PROCESS_HTTP_STREAM", http_stream_body)
        fixture = fixture.replace("// COFFEE_PROCESS_RECEIVE_FINISH", finish_body)
        fixture = fixture.replace("// COFFEE_PROCESS_RECEIVE_ABORT", abort_body)
        fixture = fixture.replace("// COFFEE_RECEIVE_WRITE_API", api_body)
        fixture = fixture.replace("// COFFEE_RECEIVE_FINISH_API", finish_api)
        fixture = fixture.replace("// COFFEE_RECEIVE_ABORT_API", abort_api_body)
        fixture = fixture.replace("// COFFEE_HTTP_RECEIVE_API", http_api_body)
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
            core_object = directory / "usb-ota-poc.o"
            binary = directory / "receive"
            fixture_path.write_text(fixture)
            built_core = subprocess.run([
                compiler, "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"), "-c",
                str(ROOT / "firmware/native_transport/usb_ota_poc.c"),
                "-o", str(core_object),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(built_core.returncode, 0, built_core.stderr)
            built_fixture = subprocess.run([
                cxx, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                "-I", str(directory),
                "-I", str(ROOT / "tools/native_transport"),
                "-I", str(ROOT / "firmware/native_transport"),
                str(fixture_path),
                str(ROOT / "firmware/native_transport/network_stream.cpp"),
                str(core_object), "-o", str(binary),
            ], check=False, capture_output=True, text=True)
            self.assertEqual(built_fixture.returncode, 0, built_fixture.stderr)
            result = subprocess.run([str(binary)], check=False,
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

    def test_storage_owner_commits_good_before_truncate_and_ready_after_sync(self):
        native = data_plane_source_for_test(__file__, 'test_storage_owner_commits_good_before_truncate_and_ready_after_sync')
        writer_helper_start = native.index("const char *write_usb_ota_poc_block(")
        writer_helper = native[writer_helper_start:
            native.index("void process_usb_ota_poc_receive_write(",
                         writer_helper_start)]
        begin_start = native.index("void process_usb_ota_poc_receive_begin(")
        begin = native[begin_start:
                       native.index("void process_usb_ota_poc_receive_write(",
                                    begin_start)]
        write_start = native.index("void process_usb_ota_poc_receive_write(")
        write = native[write_start:
                       native.index("void process_usb_ota_poc_http_stream(",
                                    write_start)]
        finish_start = native.index("void process_usb_ota_poc_receive_finish(")
        finish = native[finish_start:
                        native.index("void process_usb_ota_poc_receive_abort(",
                                     finish_start)]
        begin_api_start = native.index(
            'static bool usb_ota_poc_receive_begin_impl(')
        begin_api = native[begin_api_start:
            native.index('extern "C" bool coffee_data_plane_usb_ota_poc_receive_begin(',
                         begin_api_start)]
        write_api_start = native.index(
            'extern "C" bool coffee_data_plane_usb_ota_poc_receive_write(')
        write_api = native[write_api_start:
            native.index('extern "C" bool coffee_data_plane_usb_ota_poc_receive_finish(',
                         write_api_start)]
        self.assertLess(begin_api.index("allocate_usb_ota_poc_receive_buffer()"),
                        begin_api.index("enqueue_usb_ota_poc"))
        self.assertLess(begin.index("coffee_usb_ota_poc_nvs_persist(&next)"),
                        begin.index('fopen(path, "wb")'))
        self.assertIn("usb_ota_poc_reserve_storage()", begin)
        self.assertIn("write_usb_ota_poc_block", write)
        self.assertIn("mbedtls_sha256_update", writer_helper)
        self.assertNotIn("sync_file", write)
        self.assertEqual(finish.count("sync_file("), 1)
        self.assertLess(finish.index("sync_file("),
                        finish.index("coffee_usb_ota_poc_finish_upload"))
        self.assertLess(finish.index("coffee_usb_ota_poc_nvs_persist(&next)"),
                        finish.index("usb_ota_poc_receive_cleanup"))
        self.assertIn("wait_usb_ota_poc_command", write_api)

    def test_recovery_and_main_owner_wiring_preserves_authority_order(self):
        native = data_plane_source_for_test(
            __file__, "test_recovery_and_main_owner_wiring_preserves_authority_order")
        recovery = (ROOT / "firmware/recovery/main/recovery_main.c").read_text()
        bootwatch = (ROOT / "firmware/native_transport/coffee_ota_bootwatch.c").read_text()
        component = (ROOT / "firmware/native_transport/micropython.cmake").read_text()
        recovery_component = (
            ROOT / "firmware/recovery/main/CMakeLists.txt").read_text()
        startup_patch = (
            ROOT / "firmware/native_transport/uiflow-ota-main.patch").read_text()
        build = (ROOT / "tools/build-firmware.sh").read_text()

        self.assertEqual(component.count("${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc.c"), 2)
        self.assertEqual(component.count("${CMAKE_CURRENT_LIST_DIR}/usb_ota_poc_nvs.c"), 2)
        self.assertIn('"../../native_transport/usb_ota_poc.c"', recovery_component)
        self.assertIn('"../../native_transport/usb_ota_poc_nvs.c"', recovery_component)
        self.assertIn("PRIV_REQUIRES esp_timer", recovery_component)
        recovery_error_prototype = (
            "static void __attribute__((noreturn)) recovery_error("
            "const char *message);")
        self.assertLess(recovery.index(recovery_error_prototype),
                        recovery.index("static void run_usb_poc_recovery("))
        self.assertLess(startup_patch.index("coffee_ota_watchdog_start();"),
                        startup_patch.index(
                            "coffee_usb_ota_poc_test_hold_if_requested();"))
        self.assertIn("coffee_usb_ota_poc_test_hold_if_requested();", build)
        self.assertIn("coffee_usb_ota_poc_nvs_load(&s_test_record)", bootwatch)
        self.assertIn("for (;;) vTaskDelay(pdMS_TO_TICKS(1000));", bootwatch)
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

        app_main = recovery[recovery.index("void app_main(void)"):]
        self.assertLess(app_main.index("coffee_usb_ota_poc_nvs_load"),
                        app_main.index("if (!load_record(&record))"))
        poc_write = recovery[
            recovery.index("static bool usb_poc_write_main_from_slot("):
            recovery.index("static bool usb_poc_persist(")]
        for operation in ("esp_partition_erase_range", "fread(",
                          "mbedtls_sha256_update", "esp_partition_write"):
            self.assertIn(operation, poc_write)
        self.assertLess(poc_write.index("stat(path"),
                        poc_write.index("esp_partition_erase_range"))
        self.assertLess(poc_write.index("esp_partition_erase_range"),
                        poc_write.index("fread("))
        self.assertNotIn("esp_ota_end", poc_write)
        self.assertNotIn("partition_sha256", poc_write)
        self.assertEqual(poc_write.count("save_usb_poc_recovery_profile("), 2)
        copy_loop = poc_write[poc_write.index("while (ok && offset <"):
                               poc_write.index("uint8_t digest[32]")]
        self.assertNotIn("coffee_usb_ota_poc_nvs_", copy_loop)
        for profile_field in (
                "erase_us", "sd_read_us", "sha_update_us",
                "flash_write_us", "yield_us", "yield_count",
                "chunk_count", "bytes_read", "bytes_written"):
            self.assertIn("s_usb_poc_recovery_profile." + profile_field,
                          poc_write)
        self.assertEqual(poc_write.count("save_usb_poc_recovery_profile("), 2)
        self.assertIn("s_usb_poc_recovery_source_generation = record->generation",
                      recovery)
        copy_loop = poc_write[poc_write.index("while (ok && offset <"):
                               poc_write.index("uint8_t digest[32]")]
        self.assertNotIn("nvs_", copy_loop)

        initialize = native[
            native.index("bool initialize_storage(bool startup_attempt)"):
            native.index("void shot_store_failed(")]
        self.assertLess(initialize.index("load_usb_ota_poc_state_and_diagnostics()"),
                        initialize.index("load_ota_record();"))
        self.assertIn("coffee_usb_ota_poc_nvs_load(&poc_record)",
                      native[native.index(
                          "coffee_usb_ota_poc_lookup_t load_usb_ota_poc_state_and_diagnostics("):
                          native.index("bool initialize_storage(bool startup_attempt)")])
        self.assertIn("if (poc_lookup == COFFEE_USB_OTA_POC_LOOKUP_ABSENT)",
                      initialize)
        confirm_start = native.index(
            "bool confirm_running_image(const OtaCommand &command,")
        confirm = native[confirm_start:
                         native.index("void make_ota_path(", confirm_start)]
        self.assertLess(confirm.index("confirm_running_usb_ota_poc"),
                        confirm.index("load_ota_record()"))
        poc_confirm = native[
            native.index("bool confirm_running_usb_ota_poc("):
            native.index("bool confirm_running_image(")]
        self.assertLess(poc_confirm.index("coffee_usb_ota_poc_nvs_persist(&updated)"),
                        poc_confirm.index("mark_running_image_valid(nullptr)"))
        self.assertIn("refresh_usb_ota_poc_main_health_diagnostic(", poc_confirm)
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
        self.assertIn('"usb_ota_poc_status": staticmethod(native.usb_ota_poc_status)',
                      main)
        self.assertIn('"usb_ota_poc": usb_ota_poc', main)
        self.assertIn("def usb_ota_poc_status(self):", transport)
        router = native[
            native.index("void process_ota_command(const OtaCommand &command,"):
            native.index("constexpr uint8_t kStorageWorkHadRecord")]
        self.assertLess(router.index("legacy OTA is disabled"),
                        router.index("process_ota_nonconfirm_command"))

        provision = native[
            native.index("void process_usb_ota_poc_provision("):
            native.index("void process_usb_ota_poc_activate(")]
        for operation in ("esp_partition_read", "fwrite(",
                          "mbedtls_sha256_update", "sync_file(file)"):
            self.assertIn(operation, provision)
        self.assertLess(provision.index("sync_file(file)"),
                        provision.index("coffee_usb_ota_poc_nvs_persist"))
        self.assertNotIn("hash_file(", provision)
        self.assertIn("UsbOtaPocFatReservation reservation;", provision)
        current_main = native[
            native.index("bool usb_ota_poc_partition_is_confirmed_main("):
            native.index("bool usb_ota_poc_select_recovery(")]
        self.assertIn("coffee_release_payload_id", current_main)
        self.assertNotIn("s_runtime_id", current_main)
        activation_start = native.index(
            "void process_usb_ota_poc_activate(")
        activation = native[activation_start:
            native.index("const char *usb_ota_poc_receive_path(", activation_start)]
        self.assertIn("coffee_usb_ota_poc_activate_from_main", activation)
        self.assertIn("coffee_release_payload_id", activation)
        self.assertNotIn("coffee_usb_ota_poc_nvs_persist", activation)
        self.assertNotIn("s_runtime_id", activation)
        self.assertIn("coffee_usb_ota_poc_confirm_for_command", poc_confirm)
        self.assertIn("coffee_release_payload_id", poc_confirm)
        self.assertNotIn("s_runtime_id", poc_confirm)


if __name__ == "__main__":
    unittest.main()
