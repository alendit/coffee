"""Focused checks for Coffee BLE owners and memory-sensitive native seams."""
import ast
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import tarfile
import unittest
from tools.native_source import read_native_source
from types import SimpleNamespace

from firmware import display_dimensions
from firmware.task_view import TaskView
from tools.data_plane_test_source import data_plane_source_for_test
from tools.browser_source import assemble_browser_app


ROOT = Path(__file__).resolve().parents[1]
NATIVE = read_native_source((ROOT / "firmware/native_transport/coffee_ble.c"))
COFFEE_UART = read_native_source((ROOT / "firmware/native_transport/coffee_uart.c"))
DATA_PLANE = data_plane_source_for_test(__file__, '__module__')
CORE_CMAKE = (ROOT / "firmware/native_transport/micropython.cmake").read_text()
BREW_PATCH = (ROOT / "firmware/native_transport/uiflow-native-brew.patch").read_text()
QR_PSRAM_PATCH = (ROOT / "firmware/native_transport/uiflow-image-qr-psram.patch").read_text()
JPEG_ERROR_PATCH = (ROOT / "firmware/native_transport/uiflow-jpg-error-propagation.patch").read_text()
CAMERA_JPEG_PSRAM_PATCH = (
    ROOT / "firmware/native_transport/esp32-camera-jpeg-scratch-psram.patch"
).read_text()
CAMERA_RODATA_PATCH_PATH = (
    ROOT / "firmware/native_transport/esp32-camera-register-tables-flash.patch")
CAMERA_RODATA_SETTINGS = (
    "sensors/private_include/hm0360_settings.h",
    "sensors/private_include/hm1055_settings.h",
    "sensors/private_include/nt99141_settings.h",
    "sensors/private_include/ov3660_settings.h",
    "sensors/private_include/ov5640_settings.h",
)
BUILD = (ROOT / "tools/build-firmware.sh").read_text()
MAIN = (ROOT / "firmware/main.py").read_text()


def function_body(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    index = opening + 1
    while depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    return source[opening + 1:index - 1]


class NativeOwnerSeamTests(unittest.TestCase):
    def test_native_transport_staging_copies_header_only_worker_sources(self):
        self.assertIn('"$project"/firmware/native_transport/*.hpp', BUILD)
        native = ROOT / "firmware" / "native_transport"
        with tempfile.TemporaryDirectory(prefix="coffee-native-stage-") as directory:
            staged = Path(directory)
            for source_pattern in ("*.[ch]", "*.cpp", "*.hpp"):
                for source in native.glob(source_pattern):
                    shutil.copy2(source, staged / source.name)
            for name in ("pump_strength_state.hpp",
                         "pump_strength_transaction.hpp",
                         "pump_strength_interface.hpp",
                         "cores3_port_power_safety.hpp"):
                self.assertTrue((staged / name).is_file(), name)
                self.assertEqual((staged / name).read_bytes(),
                                 (native / name).read_bytes())
            self.assertFalse((staged / "pump_strength_i2c.hpp").exists())
        self.assertIn(
            'cp "$project/firmware/native_transport/cores3_port_power_safety.hpp"',
            BUILD)
        self.assertIn("m5unified-core-s3-porta-power.patch", BUILD)
        self.assertIn('git -C "$m5unified_root" apply --check',
                      BUILD)
        self.assertIn("m5unified-core-s3-porta-power.patch", BUILD)
        self.assertIn("cores3_port_power_safety.hpp", BUILD)

    def test_dimmerlink_owner_shares_standard_port_a_and_retries_active_shots(self):
        start = DATA_PLANE.index("constexpr int kPumpDimmerRxBufferBytes")
        end = DATA_PLANE.index("void telemetry_task", start)
        owner = DATA_PLANE[start:end]
        for token in ("COFFEE_PUMP_STRENGTH_UART_BAUD",
                      "UART_DATA_8_BITS", "UART_PARITY_DISABLE",
                      "UART_STOP_BITS_1",
                      "COFFEE_PUMP_STRENGTH_UART_TX_GPIO",
                      "COFFEE_PUMP_STRENGTH_UART_RX_GPIO",
                      "COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO",
                      "COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO",
                      "pump_strength_boot_probe(io, &link)",
                      "i2c_new_master_bus(&bus_config, &i2c_bus)",
                      "i2c_master_bus_add_device(i2c_bus, &pressure_config",
                      "kPumpUartCommandGapUs",
                      "wait_command_gap()",
                      "coffee_pump_strength_startup_calibration_attempt",
                      "kPumpStartupPrimeOnUs",
                      "coffee_brew_startup_prime_safe",
                      "coffee_uart_startup_prime_claim",
                      "coffee_uart_startup_prime_release",
                      "coffee_pump_strength_startup_retry_wait_required",
                      "pump_strength_deadline_wait_ticks(startup_retry_at_us)"):
            self.assertIn(token, owner)
        self.assertIn("coffee_pump_strength_retry_wait_remaining_us(", owner)
        self.assertIn("if (set_ack_uncertain && recovery_pending && retry_wait_us != 0)",
                      owner)
        self.assertIn("(void)ulTaskNotifyTake(pdTRUE, retry_wait);", owner)
        for token in ("M5.Ex_I2C", "COFFEE_PUMP_DIMMER_UART_SET_I2C",
                      "coffee_pump_link_resolve"):
            self.assertNotIn(token, owner)
        self.assertIn("bool uart_switch_to_i2c()", owner)
        self.assertIn("if (!interface_switch_committed()) return false;", owner)
        self.assertEqual(DATA_PLANE.count("i2c_new_master_bus("), 1)
        self.assertIn("if (uart_installed && !end_uart()) return false;", owner)
        self.assertIn("if ((i2c_ready || i2c_bus != nullptr || i2c_device != nullptr) &&", owner)
        self.assertIn("if (uart_ready) return true;", owner)
        self.assertIn("pump_strength_wait_for_work(io, &pressure", owner)
        self.assertIn("(void)ulTaskNotifyTake(pdTRUE, timeout);", owner)
        self.assertIn("coffee_uart_startup_prime_cancel", DATA_PLANE)
        self.assertIn("coffee_data_plane_pump_strength_startup_notify", COFFEE_UART)
        self.assertIn("MP_QSTR_startup_calibration_get_valid", COFFEE_UART)
        browser = assemble_browser_app(ROOT / "web").decode("utf-8")
        self.assertIn('value.task_view.pump_strength', browser)
        self.assertIn('pumpIndicator.dataset.state = pumpState', browser)
        self.assertIn('id="header-pump"',
                      (ROOT / "web/index.html").read_text())

    def test_coffee_config_preserves_client_and_enables_server_handlers(self):
        for line in (
            "+CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y",
            "+CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE=6144",
            "+CONFIG_BT_NIMBLE_ROLE_CENTRAL=y",
            "+CONFIG_BT_NIMBLE_ROLE_OBSERVER=y",
            "+CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y",
            "+# CONFIG_BT_NIMBLE_ROLE_BROADCASTER is not set",
            "+CONFIG_BT_NIMBLE_GATT_CLIENT=y",
            "+CONFIG_BT_NIMBLE_GATT_SERVER=y",
            "+CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1",
            "+CONFIG_BT_CTRL_BLE_MAX_ACT=2",
        ):
            self.assertIn(line, BREW_PATCH)
        self.assertIn("boards/sdkconfig.coffee_ble", BREW_PATCH)
        self.assertIn("#define MICROPY_PY_BLUETOOTH                (0)", BREW_PATCH)
        self.assertIn("boards/sdkconfig.coffee_ble", BUILD)
        self.assertIn("MICROPY_PY_BLUETOOTH", BUILD)
        self.assertIn("CONFIG_BT_CTRL_BLE_MAX_ACT=2", BUILD)
        self.assertIn("CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y", BUILD)
        self.assertIn("CONFIG_BT_NIMBLE_GATT_SERVER=y", BUILD)

    def test_peer_att_server_support_does_not_add_advertising_or_local_services(self):
        profile = BREW_PATCH.split(
            "diff --git a/m5stack/boards/sdkconfig.coffee_ble", 1)[1]
        profile = profile.split("diff --git ", 1)[0]
        self.assertNotIn("COFFEE_BLE_ATT_RX_DIAG", profile)
        for forbidden in ("ble_gap_adv_start(", "ble_svc_gap_init(",
                          "ble_svc_gatt_init(", "ble_gatts_count_cfg(",
                          "ble_gatts_add_svcs("):
            self.assertNotIn(forbidden, NATIVE)
        self.assertIn('"Enable bounded Bookoo ATT tracing and link diagnostics" OFF',
                      (ROOT / "firmware/native_transport/micropython.cmake").read_text())

    def test_uiflow_patches_apply_to_pristine_sources(self):
        uiflow = Path(os.environ.get(
            "COFFEE_DIAG_UIFLOW_PATH",
            "/private/tmp/coffee-bookoo-native-build-20261021/uiflow"))
        existing = (
            "m5stack/main/idf_component.yml",
            "m5stack/main.c",
            "m5stack/modules/_boot.py",
            "m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake",
            "m5stack/boards/M5STACK_CoreS3/mpconfigboard.h",
            "m5stack/cmodules/omv/modules/py_image.c",
            "m5stack/cmodules/omv/modules/py_jpg.c",
        )
        if not (uiflow / ".git").exists():
            self.skipTest("pinned UIFlow source checkout is unavailable")
        archived = subprocess.run(
            ["git", "-C", str(uiflow), "archive", "--format=tar", "HEAD",
             *existing],
            capture_output=True, check=False)
        self.assertEqual(archived.returncode, 0, archived.stderr.decode())
        with tempfile.TemporaryDirectory(prefix="coffee-ble-profile-") as tmp:
            with tarfile.open(fileobj=io.BytesIO(archived.stdout), mode="r:") as archive:
                archive.extractall(tmp)
            patches = (
                (ROOT / "firmware/native_transport/sdkconfig-coffee-ota.patch", False),
                (ROOT / "firmware/native_transport/uiflow-ota-main.patch", True),
                (ROOT / "firmware/native_transport/uiflow-native-brew.patch", False),
                (ROOT / "firmware/native_transport/uiflow-image-qr-psram.patch", True),
                (ROOT / "firmware/native_transport/uiflow-jpg-error-propagation.patch", True),
            )
            for patch_path, unidiff_zero in patches:
                mode = ["--unidiff-zero"] if unidiff_zero else []
                checked = subprocess.run(
                    ["git", "-C", tmp, "apply", "--check", *mode,
                     str(patch_path)],
                    text=True, capture_output=True, check=False)
                self.assertEqual(checked.returncode, 0,
                                 checked.stdout + checked.stderr)
                applied = subprocess.run(
                    ["git", "-C", tmp, "apply", *mode, str(patch_path)],
                    text=True, capture_output=True, check=False)
                self.assertEqual(applied.returncode, 0,
                                 applied.stdout + applied.stderr)

            profile = (Path(tmp) / "m5stack/boards/sdkconfig.coffee_ble").read_text()
            for setting in (
                    "CONFIG_BT_NIMBLE_ROLE_CENTRAL=y",
                    "CONFIG_BT_NIMBLE_ROLE_OBSERVER=y",
                    "CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y",
                    "CONFIG_BT_NIMBLE_GATT_CLIENT=y",
                    "CONFIG_BT_NIMBLE_GATT_SERVER=y",
                    "CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1",
                    "CONFIG_BT_CTRL_BLE_MAX_ACT=2"):
                self.assertIn(setting, profile)
            self.assertIn("boards/sdkconfig.coffee_ble",
                          (Path(tmp) /
                           "m5stack/boards/M5STACK_CoreS3/mpconfigboard.cmake").read_text())
            qr_source = (Path(tmp) /
                         "m5stack/cmodules/omv/modules/py_image.c").read_text()
            self.assertIn("heap_caps_calloc(1, sizeof(*qr_scratch)", qr_source)
            self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", qr_source)
            self.assertIn("quirc_decode(&qr_scratch->code, &qr_scratch->data)",
                          qr_source)
            self.assertNotIn("struct quirc_code code = {}", qr_source)
            self.assertIn("if (!ensure_qr_scratch())", qr_source)
            self.assertIn("quirc_destroy(qr_decoder);", qr_source)
            self.assertNotIn("quirc_decode(&code, &qr_data)", qr_source)
            jpg_source = (Path(tmp) /
                          "m5stack/cmodules/omv/modules/py_jpg.c").read_text()
            self.assertIn("img_jpg.data = NULL;", jpg_source)
            self.assertIn("if (!fmt2jpg(", jpg_source)
            self.assertIn("if (!jpg2rgb565(", jpg_source)
            self.assertIn("JPEG encode failed", jpg_source)
            self.assertIn("JPEG decode failed", jpg_source)
        self.assertIn('git -C "$workspace/uiflow" apply --check "$uiflow_brew_patch"',
                      BUILD)
        self.assertIn("heap_caps_calloc", QR_PSRAM_PATCH)
        self.assertIn("if (!fmt2jpg(", JPEG_ERROR_PATCH)
        self.assertIn('uiflow_qr_psram_patch="$project/firmware/native_transport/uiflow-image-qr-psram.patch"',
                      BUILD)
        self.assertIn('git -C "$workspace/uiflow" apply --unidiff-zero --check "$uiflow_qr_psram_patch"',
                      BUILD)
        self.assertIn('uiflow_jpg_error_patch="$project/firmware/native_transport/uiflow-jpg-error-propagation.patch"',
                      BUILD)

    def test_esp32_camera_jpeg_scratch_uses_reusable_psram_buffers(self):
        camera = Path(os.environ.get(
            "COFFEE_DIAG_CAMERA_PATH",
            "/private/tmp/coffee-uart-build-20261029/uiflow/m5stack/components/esp32-camera"))
        if not (camera / ".git").exists():
            self.skipTest("pinned esp32-camera source checkout is unavailable")
        sources = ("conversions/jpge.cpp", "conversions/to_bmp.c")
        archived = subprocess.run(
            ["git", "-C", str(camera), "archive", "--format=tar", "HEAD",
             *sources],
            capture_output=True, check=False)
        self.assertEqual(archived.returncode, 0, archived.stderr.decode())
        with tempfile.TemporaryDirectory(prefix="coffee-camera-jpeg-") as tmp:
            with tarfile.open(fileobj=io.BytesIO(archived.stdout), mode="r:") as archive:
                archive.extractall(tmp)
            checked = subprocess.run(
                ["git", "-C", tmp, "apply", "--unidiff-zero", "--check",
                 str(ROOT / "firmware/native_transport/esp32-camera-jpeg-scratch-psram.patch")],
                text=True, capture_output=True, check=False)
            self.assertEqual(checked.returncode, 0,
                             checked.stdout + checked.stderr)
            applied = subprocess.run(
                ["git", "-C", tmp, "apply", "--unidiff-zero",
                 str(ROOT / "firmware/native_transport/esp32-camera-jpeg-scratch-psram.patch")],
                text=True, capture_output=True, check=False)
            self.assertEqual(applied.returncode, 0,
                             applied.stdout + applied.stderr)

            jpge = (Path(tmp) / "conversions/jpge.cpp").read_text()
            self.assertNotIn("static uint m_huff_codes[4][256]", jpge)
            self.assertIn("heap_caps_calloc(1, sizeof(*candidate)", jpge)
            self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", jpge)
            self.assertNotIn("MALLOC_CAP_INTERNAL", jpge)
            encoder_init = function_body(jpge, "bool jpeg_encoder::init(")
            self.assertIn("if (ensure_jpeg_scratch() == NULL) return false;",
                          encoder_init)

            decoder = (Path(tmp) / "conversions/to_bmp.c").read_text()
            self.assertNotIn("static uint8_t work[3100]", decoder)
            self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", decoder)
            self.assertNotIn("MALLOC_CAP_INTERNAL", decoder)
            self.assertEqual(decoder.count("ensure_jpeg_work_buffer()"), 3)
            for signature in ("static bool jpg2rgb888(", "bool jpg2rgb565(",
                              "bool jpg2bmp("):
                decode_owner = function_body(decoder, signature)
                self.assertIn("ensure_jpeg_work_buffer()", decode_owner)
                self.assertIn("if (working_buffer == NULL)", decode_owner)
                self.assertIn("return false;", decode_owner)

        self.assertIn('camera_jpeg_scratch_patch="$project/firmware/native_transport/esp32-camera-jpeg-scratch-psram.patch"',
                      BUILD)
        self.assertIn('git -C "$camera_source" apply --unidiff-zero --check "$camera_jpeg_scratch_patch"',
                      BUILD)
        self.assertIn("heap_caps_calloc", CAMERA_JPEG_PSRAM_PATCH)

    def test_camera_sensor_tables_move_to_flash_without_content_changes(self):
        camera = Path(os.environ.get(
            "COFFEE_DIAG_CAMERA_PATH",
            "/private/tmp/coffee-average-release-549e36a/uiflow/m5stack/components/esp32-camera"))
        if not (camera / ".git").exists():
            self.skipTest("pinned esp32-camera source checkout is unavailable")
        revision = subprocess.run(
            ["git", "-C", str(camera), "rev-parse", "HEAD"],
            text=True, capture_output=True, check=False)
        self.assertEqual(revision.returncode, 0, revision.stderr)
        if revision.stdout.strip() != "b817e9b81041980608d1a3d3e0b08d86e3666382":
            self.skipTest("esp32-camera checkout does not match the pinned UIFlow gitlink")
        archived = subprocess.run(
            ["git", "-C", str(camera), "archive", "--format=tar", "HEAD",
             *CAMERA_RODATA_SETTINGS],
            capture_output=True, check=False)
        self.assertEqual(archived.returncode, 0, archived.stderr.decode())
        with tempfile.TemporaryDirectory(prefix="coffee-camera-rodata-") as tmp:
            with tarfile.open(fileobj=io.BytesIO(archived.stdout), mode="r:") as archive:
                archive.extractall(tmp)
            original = {
                relative: (Path(tmp) / relative).read_text(encoding="utf-8")
                for relative in CAMERA_RODATA_SETTINGS
            }
            checked = subprocess.run(
                ["git", "-C", tmp, "apply", "--check",
                 str(CAMERA_RODATA_PATCH_PATH)],
                text=True, capture_output=True, check=False)
            self.assertEqual(checked.returncode, 0,
                             checked.stdout + checked.stderr)
            applied = subprocess.run(
                ["git", "-C", tmp, "apply", str(CAMERA_RODATA_PATCH_PATH)],
                text=True, capture_output=True, check=False)
            self.assertEqual(applied.returncode, 0,
                             applied.stdout + applied.stderr)
            for relative in CAMERA_RODATA_SETTINGS:
                with self.subTest(path=relative):
                    before = original[relative]
                    old = "static const DRAM_ATTR uint16_t sensor_default_regs[][2] = {"
                    new = "static const uint16_t sensor_default_regs[][2] = {"
                    self.assertEqual(before.count(old), 1)
                    self.assertEqual(
                        (Path(tmp) / relative).read_text(encoding="utf-8"),
                        before.replace(old, new, 1),
                        "the table contents stay byte-for-byte unchanged")

    def test_capture_history_uses_psram_and_keeps_diagnostic_tasks_internal(self):
        ring_init = function_body(
            COFFEE_UART, "static bool ensure_storage_record_ring(")
        self.assertIn("heap_caps_calloc", ring_init)
        self.assertIn("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", ring_init)
        self.assertNotIn("MALLOC_CAP_INTERNAL", ring_init)
        self.assertIn("heap_caps_free(candidate)", ring_init)
        self.assertNotIn("heap_caps_free(coffee_uart.storage_records)",
                         COFFEE_UART)

        start = function_body(COFFEE_UART, "static mp_obj_t coffee_uart_start(")
        self.assertLess(start.index("ensure_storage_record_ring()"),
                        start.index("coffee_data_plane_start()"))
        storage_pop = function_body(COFFEE_UART, "bool coffee_uart_storage_pop(")
        self.assertIn("storage_records != NULL", storage_pop)
        self.assertIn("coffee_capture_ring_pop(storage_records, record)",
                      storage_pop)

        self.assertIn('xTaskCreate(telemetry_task, "coffee_telemetry"',
                      DATA_PLANE)
        self.assertIn('xTaskCreate(display_task, "coffee_display"',
                      DATA_PLANE)
        for stage in ("telemetry_task_enter", "telemetry_worker_ready",
                      "display_task_enter", "display_canvas_ready",
                      "display_canvas_create_failed"):
            self.assertIn('"%s"' % stage, DATA_PLANE)
        display_task = function_body(DATA_PLANE, "void display_task(")
        self.assertIn("vTaskDelete(nullptr)", display_task)

    def test_connect_call_and_connect_event_failures_have_distinct_status_stages(self):
        call = function_body(NATIVE, "static void begin_connect(")
        call_error = call.index("set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_CALL, result)")
        self.assertLess(call.index("begin_reconnect(result)"), call_error)

        event = function_body(NATIVE, "static void process_connection(")
        event_error = event.index(
            "set_runtime_error(COFFEE_SCALE_STAGE_CONNECT_EVENT, event->status)")
        self.assertLess(event.index("begin_reconnect(event->status)"), event_error)

        names = function_body(NATIVE, "static mp_obj_t stage_name(")
        self.assertIn('COFFEE_SCALE_STAGE_CONNECT_CALL: name = "connect_call"', names)
        self.assertIn('COFFEE_SCALE_STAGE_CONNECT_EVENT: name = "connect_event"', names)
        status = function_body(NATIVE, "static mp_obj_t status_object(")
        self.assertIn("MP_QSTR_last_error_stage, stage_name(runtime_stage)", status)

    def test_mtu_setup_precedes_discovery_and_fences_each_connection_generation(self):
        connect = function_body(NATIVE, "static void begin_connect(")
        self.assertIn("coffee_scale_processor_new_generation", connect)
        self.assertIn("pending_connection_generation = generation", connect)
        self.assertIn("(void *)(uintptr_t)generation", connect)

        callback = function_body(NATIVE,
            "static int setup_mtu_callback(uint16_t connection,")
        self.assertIn("EVENT_SETUP_MTU_COMPLETE", callback)
        self.assertIn(".negotiated_mtu = mtu", callback)
        self.assertIn("queue_callback_event(&event, false)", callback)

        connection = function_body(NATIVE, "static void process_connection(")
        self.assertIn("coffee_scale_lifecycle_take_connection_attempt", connection)
        failed_attempt = connection[
            connection.index("if (event->status != 0)"):]
        self.assertIn("connecting_device_set = false", failed_attempt)
        self.assertIn("memset(&connecting_device, 0, sizeof(connecting_device))",
                      failed_attempt)
        self.assertIn("if (!current_attempt) return;", connection)
        self.assertIn("event->connection_generation", connection)
        self.assertIn("COFFEE_SCALE_STAGE_MTU_EXCHANGE", connection)
        self.assertIn("begin_connection_mtu_setup", connection)
        self.assertNotIn("start_service_discovery", NATIVE)

        event = function_body(NATIVE, "static void process_setup_mtu_event(")
        self.assertIn("coffee_scale_gatt_setup_mtu_result", event)
        self.assertIn("COFFEE_SCALE_GATT_SETUP_RESULT_STALE", event)
        self.assertIn("begin_reconnect(gatt.setup_error)", event)
        self.assertIn("EVENT_SETUP_MTU_COMPLETE", function_body(
            NATIVE, "static void process_event("))

        current = function_body(NATIVE,
            "static bool callback_connection_is_current(")
        self.assertIn("event->connection_generation == live.generation", current)
        for signature in (
            "static int service_discovery_callback(",
            "static int characteristic_discovery_callback(",
        ):
            self.assertIn("connection_generation = (uint32_t)(uintptr_t)argument",
                          function_body(NATIVE, signature))
        for signature in (
            "static int gatt_discover_service(void *context, uint16_t handle,",
            "static int gatt_discover_characteristics(void *context, uint16_t handle,",
            "static int gatt_discover_descriptors(void *context, uint16_t handle,",
            "static int gatt_write_cccd(void *context, uint16_t handle,",
        ):
            self.assertIn("(void *)(uintptr_t)connection_generation",
                          function_body(NATIVE, signature))
        disconnect = function_body(NATIVE, "static void process_disconnect(")
        self.assertIn("event->connection_generation == live.generation", disconnect)
        wait = function_body(NATIVE, "static TickType_t next_wait_ticks(")
        self.assertIn("gatt.setup_deadline_us", wait)
        self.assertIn("COFFEE_SCALE_GATT_SETUP_MTU_PEER_PENDING", wait)
        timers = function_body(NATIVE, "static void process_timers(")
        self.assertIn("coffee_scale_gatt_setup_expire", timers)
        self.assertIn('COFFEE_SCALE_STAGE_MTU_EXCHANGE: name = "mtu_exchange"',
                      function_body(NATIVE, "static mp_obj_t stage_name("))

    def test_diagnostic_callbacks_keep_their_original_request_identity(self):
        capture = function_body(NATIVE,
            "static uint32_t diagnostic_callback_connection_generation(")
        self.assertIn("diagnostic_probe.request_id == request_id", capture)
        self.assertIn("diagnostic_probe.connection == connection", capture)
        self.assertIn("generation = diagnostic_probe.generation", capture)

        descriptor_callback = function_body(NATIVE,
            "static int diagnostic_command_descriptor_callback(")
        self.assertIn("request_id, true", descriptor_callback)
        copied_descriptor = function_body(NATIVE,
            "static int queue_descriptor_discovery_event(")
        self.assertIn("event.request_id = request_id", copied_descriptor)
        for signature in (
            "static int diagnostic_mtu_callback(",
            "static int diagnostic_command_write_callback(",
        ):
            callback = function_body(NATIVE, signature)
            self.assertIn("request_id = (uint32_t)(uintptr_t)argument", callback)
            self.assertIn(".request_id = request_id", callback)
            self.assertIn("diagnostic_callback_connection_generation", callback)

        match = function_body(NATIVE,
            "static bool diagnostic_probe_event_matches(")
        self.assertIn("diagnostic_probe.request_id == event->request_id", match)
        self.assertIn("coffee_scale_diag_probe_matches(&diagnostic_probe,",
                      match)
        self.assertIn("event->request_id, event->conn_handle", match)
        descriptor = function_body(NATIVE,
            "static int gatt_discover_descriptors(void *context, uint16_t handle,")
        self.assertIn("callback_argument = (void *)(uintptr_t)request_id",
                      descriptor)
        write = function_body(NATIVE,
            "static int gatt_write_cccd(void *context, uint16_t handle,")
        self.assertIn("diagnostic_command_write_callback", write)
        self.assertIn("(void *)(uintptr_t)request_id", write)
        mtu = function_body(NATIVE, "static void execute_diagnostic_probe(")
        self.assertIn("diagnostic_mtu_callback", mtu)
        self.assertIn("(void *)(uintptr_t)request->probe_id", mtu)

    def test_peer_completed_mtu_is_captured_before_owner_connect_processing(self):
        gap = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        self.assertIn("case BLE_GAP_EVENT_MTU:", gap)
        mtu_case = gap.split("case BLE_GAP_EVENT_MTU:", 1)[1].split(
            "case BLE_GAP_EVENT_DISCONNECT:", 1)[0]
        for evidence in (
            "(uint32_t)(uintptr_t)argument",
            "pending_connection_generation == generation",
            "connection_handle == event->mtu.conn_handle",
            "live.generation == generation",
            "event->mtu.channel_id",
            "event->mtu.value",
            "copy.channel_id = event->mtu.channel_id",
            "copy.kind = EVENT_PEER_MTU_COMPLETE",
            "copy.received_us",
            "BLE_L2CAP_CID_ATT",
            "coffee_scale_gatt_mtu_evidence_record",
            "queue_callback_event(&copy, false)",
        ):
            self.assertIn(evidence, mtu_case)
        for forbidden in ("ble_gap_", "ble_gattc_", "ble_att_"):
            self.assertNotIn(forbidden, mtu_case)
        queue = function_body(NATIVE, "static void queue_callback_event(")
        self.assertIn("wake_manager();", queue)

        connection = function_body(NATIVE, "static void process_connection(")
        attempt = connection.index(
            "coffee_scale_lifecycle_take_connection_attempt")
        live_connect = connection.index("coffee_scale_live_connect(&live")
        handle_bind = connection.index("connection_handle = event->conn_handle")
        first_unlock = connection.index("portEXIT_CRITICAL(&owner_mux)", attempt)
        self.assertLess(attempt, live_connect)
        self.assertLess(live_connect, first_unlock)
        self.assertLess(handle_bind, first_unlock)

        begin = function_body(NATIVE,
            "static int begin_connection_mtu_setup(")
        self.assertIn("peer_mtu_evidence_snapshot", begin)
        self.assertIn("coffee_scale_gatt_setup_begin_peer_mtu", begin)
        self.assertIn("coffee_scale_gatt_setup_begin_wait_peer_mtu", begin)

        peer_event = function_body(NATIVE,
            "static void process_peer_mtu_event(")
        self.assertIn("callback_connection_is_current", peer_event)
        self.assertIn("evidence.mtu != event->negotiated_mtu", peer_event)
        self.assertIn("coffee_scale_gatt_setup_peer_mtu_result", peer_event)
        process = function_body(NATIVE, "static void process_event(")
        self.assertIn("case EVENT_PEER_MTU_COMPLETE:", process)
        self.assertIn("process_peer_mtu_event(event)", process)

    def test_link_diagnostics_preserve_gap_request_acceptance(self):
        gap = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        cases = (
            "case BLE_GAP_EVENT_CONN_UPDATE_REQ:",
            "case BLE_GAP_EVENT_L2CAP_UPDATE_REQ:",
            "case BLE_GAP_EVENT_CONN_UPDATE:",
            "case BLE_GAP_EVENT_ENC_CHANGE:",
        )
        for case in cases:
            start = gap.index(case)
            next_case = gap.find("\n        case ", start + len(case))
            end = len(gap) if next_case < 0 else next_case
            self.assertNotIn("return", gap[start:end])
        self.assertTrue(gap.rstrip().endswith("return 0;"))
        self.assertIn("link_diag_record_update_request", gap)
        actual = function_body(NATIVE,
            "static bool link_diag_actual_connection(")
        self.assertIn("ble_gap_conn_find(handle, &desc)", actual)

    def test_native_module_is_staged_and_links_the_existing_idf_bt_owner(self):
        for source in ("coffee_ble.c", "bookoo_scale.c",
                       "bookoo_scale_gatt.c", "bookoo_scale_lifecycle.c"):
            self.assertIn(source, CORE_CMAKE)
        self.assertIn("idf_component_get_property(COFFEE_BT_COMPONENT_LIB bt COMPONENT_LIB)",
                      CORE_CMAKE)
        self.assertIn("target_link_libraries(usermod_coffee_ble INTERFACE ${COFFEE_BT_COMPONENT_LIB})",
                      CORE_CMAKE)
        self.assertIn("MP_REGISTER_MODULE(MP_QSTR_coffee_ble, coffee_ble_module)",
                      NATIVE)



    def test_discovery_completes_before_exact_address_connect(self):
        body = function_body(NATIVE, "static void process_scan_complete(")
        self.assertLess(body.index("scan_active = false;"),
                        body.index("find_remembered_candidate"))
        self.assertLess(body.index("find_remembered_candidate"),
                        body.index("begin_connect"))
        self.assertIn("find_remembered_candidate", body)
        self.assertIn("COFFEE_SCALE_CONNECTING", body)
        self.assertIn("BLE_GAP_EVENT_DISC_COMPLETE", NATIVE)
        self.assertIn("BLE_GAP_EVENT_DISC", NATIVE)
        self.assertIn("ble_gattc_disc_svc_by_uuid", NATIVE)
        self.assertIn("ble_gattc_disc_all_chrs", NATIVE)
        self.assertIn("ble_gattc_disc_all_dscs", NATIVE)
        self.assertIn("BOOKOO_CCCD_UUID", NATIVE)
        self.assertIn("coffee_scale_gatt_descriptor_event", NATIVE)
        self.assertIn("COFFEE_SCALE_RECONNECTING", NATIVE)
        self.assertIn("coffee_scale_tare_request_allowed", NATIVE)
        self.assertIn("coffee_scale_tare_verify_candidate", NATIVE)
        self.assertIn("coffee_scale_tare_disposition_unknown_on_disconnect", NATIVE)
        self.assertIn("BOOKOO_PLAIN_TARE[] = {0x03, 0x0A, 0x01, 0x00, 0x00, 0x08}",
                      NATIVE)

    def test_build_prepares_empty_idf_include_dir_and_propagates_failure(self):
        step = 'mspi_tuning_include_dir="$IDF_PATH/components/esp_hw_support/' \
            'mspi_timing_tuning/port/esp32s3/include"'
        self.assertIn(step, BUILD)
        self.assertLess(BUILD.index(step), BUILD.index("make BOARD=M5STACK_CoreS3"))
        lines = BUILD.splitlines()
        index = lines.index(step)
        script = "set -euo pipefail\n" + "\n".join(lines[index:index + 3]) + \
            "\necho build-step-complete\n"
        with tempfile.TemporaryDirectory(prefix="coffee-idf-include-") as temp:
            root = Path(temp)
            bad_idf = root / "bad-idf"
            bad_parent = bad_idf / "components/esp_hw_support/mspi_timing_tuning/port"
            bad_parent.mkdir(parents=True)
            (bad_parent / "esp32s3").write_text("fault injection", encoding="ascii")
            bad_log = root / "failed-stage.log"
            with bad_log.open("w") as log:
                failed = subprocess.run(["/bin/bash", "-c", script],
                    env=dict(os.environ, IDF_PATH=str(bad_idf)), stdout=log,
                    stderr=subprocess.STDOUT, check=False)
            self.assertNotEqual(failed.returncode, 0)
            self.assertNotIn("build-step-complete", bad_log.read_text())

            good_idf = root / "good-idf"
            success = subprocess.run(["/bin/bash", "-c", script],
                env=dict(os.environ, IDF_PATH=str(good_idf)), capture_output=True,
                text=True, check=False)
            self.assertEqual(success.returncode, 0, success.stdout + success.stderr)
            self.assertIn("build-step-complete", success.stdout)
            self.assertTrue((good_idf /
                "components/esp_hw_support/mspi_timing_tuning/port/esp32s3/include").is_dir())

    def test_clean_build_entrypoint_reports_precondition_failure_without_child_work(self):
        with tempfile.TemporaryDirectory(prefix="coffee-build-precondition-") as temp:
            existing_workspace = Path(temp) / "already-exists"
            existing_workspace.mkdir()
            log_path = Path(temp) / "build.log"
            with log_path.open("w") as log:
                result = subprocess.run([
                    "/bin/bash", str(ROOT / "tools/build-firmware.sh"),
                    str(existing_workspace)], stdout=log,
                    stderr=subprocess.STDOUT, check=False,
                    env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))
            self.assertEqual(result.returncode, 2)
            self.assertIn("Usage:", log_path.read_text(encoding="utf-8"))

    def test_pipeline_decoder_runs_after_handoff_lock_is_released(self):
        body = function_body(NATIVE, "static void process_timers(")
        lock_release = body.index("portEXIT_CRITICAL(&pipeline_mux)")
        decoder = body.index("coffee_scale_processor_process_one(")
        self.assertLess(lock_release, decoder)
        self.assertNotIn("portENTER_CRITICAL(&pipeline_mux)",
                         body[lock_release + 1:decoder])

    def test_scale_handoff_loss_retains_callback_receive_range(self):
        body = function_body(NATIVE, "static void process_timers(")
        self.assertIn("&handoff_loss_first_us", body)
        self.assertIn("&handoff_loss_last_us", body)
        loss_start = body.index("if (lost_frames != last_handoff_lost_frames)")
        loss_end = body.index("uint32_t callback_drops", loss_start)
        handoff = body[loss_start:loss_end]
        self.assertIn("submit_scale_loss", handoff)
        self.assertIn("handoff_loss_first_us", handoff)
        self.assertIn("handoff_loss_last_us", handoff)
        self.assertNotIn("submit_scale_quality(COFFEE_SHOT_SCALE_REASON_HANDOFF_LOSS",
                         handoff)

    def test_tare_submission_is_recorded_before_plain_write(self):
        body = function_body(NATIVE, "static void execute_request(")
        submission = body.index(
            "submit_scale_quality(COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED")
        write = body.index("ble_gattc_write_flat(connection, handle,")
        self.assertLess(submission, write)
        self.assertIn("request->tare_id", body[submission:write])

    def test_brew_timer_phase_reaches_connection_bound_ble_write_owner(self):
        publisher = function_body(DATA_PLANE,
            "void publish_shot_live_status(")
        phase = publisher.index("coffee_bookoo_timer_phase_observe(")
        handoff = publisher.index("coffee_ble_brew_timer_event(&timer_event)")
        self.assertLess(phase, handoff)
        self.assertLess(publisher.rfind("portEXIT_CRITICAL(&s_lock)"), phase)
        self.assertIn("shot_live.preinfusion.normal_brew_start_us", publisher)
        self.assertIn("shot_live.machine_end_us", publisher)
        self.assertIn("cleaning_brew_rise_us", publisher)
        telemetry = function_body(DATA_PLANE, "void telemetry_task(void *context) {")
        self.assertIn("xQueueReceive(s_telemetry_queue, &input", telemetry)
        self.assertIn("pdMS_TO_TICKS(100)", telemetry)
        self.assertIn("qualification_deadline_us", telemetry)
        self.assertIn("qualification_wait_ticks", telemetry)
        self.assertIn("input_queue_drained", telemetry)
        self.assertIn("telemetry_cleaning_qualification_advance(&telemetry",
                      telemetry)
        self.assertIn("uxQueueMessagesWaiting(s_telemetry_queue) == 0",
                      telemetry)
        cleaning_expiry = function_body(DATA_PLANE,
            "void telemetry_expire_cleaning_edges(")
        self.assertIn("kCleaningChordWindowUs", cleaning_expiry)
        cleaning = function_body(DATA_PLANE,
            "bool telemetry_observe_cleaning_edges(TelemetryState *state, bool brew_rise,\n        bool hot_water_rise, bool brew_starts_machine_cycle, uint64_t at) {")
        self.assertIn("telemetry_expire_cleaning_edges(state, at)", cleaning)

        enqueue = function_body(NATIVE, "bool coffee_ble_brew_timer_event(")
        self.assertIn("coffee_bookoo_timer_event_queue_push", enqueue)
        self.assertIn("xTaskNotifyGive(task)", enqueue)
        self.assertIn("COFFEE_BOOKOO_TIMER_REASON_OWNER_NOT_READY", enqueue)

        advance = function_body(NATIVE, "static void advance_brew_timer(")
        self.assertIn("coffee_bookoo_timer_link_matches", advance)
        self.assertIn("coffee_bookoo_timer_command_payload", advance)
        self.assertIn("ble_gattc_write_flat", advance)
        self.assertIn("COFFEE_BLE_MTU_SETUP_TIMEOUT_US", advance)
        self.assertIn("tare_state == TARE_QUEUED", advance)
        self.assertIn("tare_state == TARE_SUBMITTED", advance)
        self.assertIn("tare_diagnostic_busy_locked()", advance)

        callback = function_body(NATIVE, "static void process_write_event(")
        self.assertIn("WRITE_BREW_TIMER", callback)
        self.assertIn("coffee_bookoo_timer_complete", callback)
        manager = function_body(NATIVE, "static void manager_task(void *argument) {")
        self.assertIn("process_brew_timer_events()", manager)
        self.assertIn("advance_brew_timer()", manager)
        self.assertIn("request_conflicts_with_brew_timer_write", manager)
        timeout = function_body(NATIVE, "static void process_timers(void) {")
        self.assertIn("coffee_bookoo_timer_expire", timeout)
        self.assertIn("begin_reconnect(ESP_ERR_TIMEOUT)", timeout)

    def test_telemetry_worker_advances_scale_only_after_shared_queue_drain(self):
        progress = function_body(DATA_PLANE,
            "void telemetry_advance_scale_watermark_if_drained(")
        self.assertIn("uxQueueMessagesWaiting(s_telemetry_queue) != 0", progress)
        self.assertIn("advance_scale_watermark(now_us())", progress)
        worker = function_body(DATA_PLANE, "void telemetry_task(void *context) {")
        drop_apply = worker.index("telemetry_apply_scale_drops(&telemetry)")
        progress_call = worker.index(
            "telemetry_advance_scale_watermark_if_drained(&telemetry)")
        self.assertLess(drop_apply, progress_call)

    def test_gatt_shim_drives_the_same_nimble_range_and_subscription_ops(self):
        descriptor = function_body(NATIVE,
            "static int gatt_discover_descriptors(void *context, uint16_t handle,")
        self.assertIn("ble_gattc_disc_all_dscs(handle, start, end", descriptor)
        subscription = function_body(NATIVE,
            "static int gatt_write_cccd(void *context, uint16_t handle,")
        self.assertIn("coffee_scale_gatt_subscription", NATIVE)
        self.assertIn("ble_gattc_write_flat(handle, descriptor", subscription)
        notification = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        self.assertIn("coffee_scale_gatt_notification_route", notification)
        self.assertLess(notification.index("notify_callback_count++"),
                        notification.index("coffee_scale_gatt_notification_route"))
        for field in ("notify_route_match_count", "notify_route_reject_count",
                      "notify_copy_failure_count", "notify_handoff_failure_count"):
            self.assertIn(field, notification)
        status = function_body(NATIVE, "static mp_obj_t status_object(")
        for field in ("MP_QSTR_gatt_notify_value_handle",
                      "MP_QSTR_gatt_command_value_handle",
                      "MP_QSTR_gatt_cccd_handle",
                      "MP_QSTR_notification_callbacks_seen",
                      "MP_QSTR_last_notification_attribute_handle"):
            self.assertIn(field, status)

    def test_disconnect_fence_precedes_event_queue_and_blocks_publish(self):
        callback = function_body(NATIVE,
            "static int gap_event(struct ble_gap_event *event, void *argument) {")
        disconnect_start = callback.index("case BLE_GAP_EVENT_DISCONNECT:")
        disconnect_end = callback.index("case BLE_GAP_EVENT_NOTIFY_RX:", disconnect_start)
        disconnect = callback[disconnect_start:disconnect_end]
        self.assertLess(disconnect.index("disconnect_pending = true"),
                        disconnect.index("queue_callback_event"))
        self.assertIn("coffee_scale_live_invalidate", disconnect)
        timers = function_body(NATIVE, "static void process_timers(")
        publisher = function_body(NATIVE,
            "static void coffee_ble_publish_scale_snapshot_for_owner(")
        self.assertIn("coffee_ble_publish_scale_snapshot_for_owner(&processed, &snapshot)",
                      timers)
        self.assertIn("lifecycle.state == COFFEE_SCALE_READY &&\n"
                      "        !disconnect_pending", publisher)

    def test_saved_selection_enters_indefinite_reconnect_at_host_sync(self):
        body = function_body(NATIVE, "static void process_event(")
        sync = body[body.index("case EVENT_SYNC:"):body.index("case EVENT_HOST_RESET:")]
        self.assertIn("remembered_device_set", sync)
        self.assertIn("COFFEE_SCALE_RECONNECTING", sync)
        self.assertIn("begin_scan(!selected)", sync)
        scan = function_body(NATIVE, "static mp_obj_t coffee_ble_scan(")
        self.assertIn("state == COFFEE_SCALE_RECONNECTING", scan)

    def test_startup_deadline_fences_each_slow_host_stage(self):
        manager = function_body(NATIVE, "static void manager_task(void *argument) {")
        init_call = manager.index("start_ops.nimble_init")
        init_fence = manager.index("expire_startup_at_deadline", init_call)
        init_result = manager.index("coffee_scale_lifecycle_nimble_init_result", init_fence)
        host_gate = manager.index("may_start_host", init_result)
        host_call = manager.index("start_ops.host_task_start", host_gate)
        host_fence = manager.index("expire_startup_at_deadline", host_call)
        host_result = manager.index("coffee_scale_lifecycle_host_task_result", host_fence)
        self.assertLess(init_call, init_fence)
        self.assertLess(init_fence, init_result)
        self.assertLess(host_gate, host_call)
        self.assertLess(host_call, host_fence)
        self.assertLess(host_fence, host_result)

    def test_connect_gatt_and_disconnect_failures_share_capped_retry(self):
        retry = function_body(NATIVE,
            "static void schedule_reconnect_retry_locked(uint64_t now_us) {")
        self.assertIn("coffee_scale_lifecycle_schedule_reconnect_retry_us", retry)
        reconnect = function_body(NATIVE,
            "static void begin_reconnect_with_policy(int error, bool schedule_retry) {")
        self.assertIn("if (live.connected || disconnect_pending)", reconnect)
        self.assertIn("schedule_reconnect_retry_locked(now_us)", reconnect)
        self.assertIn("if (schedule_retry)", reconnect)
        self.assertIn("begin_reconnect(event->status)",
                      function_body(NATIVE, "static void process_connection("))
        for signature in (
            "static void process_service_event(",
            "static void process_characteristic_event(",
            "static void process_descriptor_event(",
            "static void process_write_event(",
        ):
            self.assertIn("begin_reconnect(", function_body(NATIVE, signature))
        disconnect = function_body(NATIVE, "static void process_disconnect(")
        self.assertIn("!select_pending && !manual_scan", disconnect)

    def test_manual_scan_during_reconnect_waits_for_link_then_stays_selectable(self):
        request = function_body(NATIVE, "static void execute_request(")
        scan_request = request[request.index("if (request->kind == REQUEST_SCAN)"):
                               request.index("if (request->kind == REQUEST_SELECT)")]
        self.assertIn("bool link_pending = live.connected || disconnect_pending ||", scan_request)
        self.assertIn("pending_manual_scan = true", scan_request)
        self.assertIn("termination_pending", scan_request)
        active_link = scan_request[
            scan_request.index("if ((state == COFFEE_SCALE_READY"):
            scan_request.index("if (state == COFFEE_SCALE_SELECTABLE &&")]
        self.assertNotIn("begin_scan", active_link)
        reconnect_wait = scan_request[scan_request.index("else if (state == COFFEE_SCALE_RECONNECTING)"):]
        self.assertLess(reconnect_wait.index("COFFEE_SCALE_SCANNING"),
                        reconnect_wait.index("begin_scan(true)"))
        disconnect = function_body(NATIVE, "static void process_disconnect(")
        self.assertLess(disconnect.index("else if (manual_scan)"),
                        disconnect.index("begin_scan(true)"))
        manual_disconnect = disconnect[disconnect.index("else if (manual_scan)"):]
        self.assertLess(manual_disconnect.index("COFFEE_SCALE_SCANNING"),
                        manual_disconnect.index("begin_scan(true)"))
        completion = function_body(NATIVE, "static void process_scan_complete(")
        self.assertIn("COFFEE_SCALE_SELECTABLE", completion)
        self.assertIn("scan_active = false", completion)
        self.assertNotIn("candidate_count = 0", completion)
        self.assertIn("coffee_scale_lifecycle_schedule_reconnect_retry_us", NATIVE)


if __name__ == "__main__":
    unittest.main()
