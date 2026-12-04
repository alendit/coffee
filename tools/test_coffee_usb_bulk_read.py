"""Host witness for the production native USB stdio-ring drain loop."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class CoffeeUsbBulkReadTests(unittest.TestCase):
    def test_micropython_binding_uses_the_shared_stdio_ring(self):
        cmake = (ROOT / "firmware/native_transport/micropython.cmake").read_text()
        binding = (ROOT / "firmware/native_transport/coffee_usb.c").read_text()
        self.assertIn("${CMAKE_CURRENT_LIST_DIR}/coffee_usb.c", cmake)
        self.assertIn("${CMAKE_CURRENT_LIST_DIR}/coffee_usb_bulk_read.c", cmake)
        self.assertIn("espressif__tinyusb COMPONENT_DIR", cmake)
        self.assertIn("${COFFEE_TINYUSB_COMPONENT_DIR}/src", cmake)
        self.assertIn("ringbuf_avail(&stdin_ringbuf)", binding)
        self.assertIn("ringbuf_get_bytes(&stdin_ringbuf", binding)
        self.assertIn("mp_usbd_cdc_poll_interfaces(0)", binding)
        self.assertIn("usb_serial_jtag_poll_rx()", binding)
        self.assertIn(".empty_polls_per_yield = 4", binding)
        self.assertIn(".empty_polls_per_yield = 1", binding)
        self.assertIn('#if MICROPY_HW_ESP_USB_SERIAL_JTAG\n'
                      '#include "driver/usb_serial_jtag.h"', binding)
        self.assertIn("mp_interrupt_char != -1", binding)
        self.assertIn("destination.len > COFFEE_USB_MAX_READ_BYTES", binding)
        self.assertIn("timeout_ms < 1 || timeout_ms > COFFEE_USB_MAX_TIMEOUT_MS",
                      binding)
        self.assertIn("COFFEE_USB_MAX_TIMEOUT_MS 10000", binding)
        poc_output = binding.split(
            "static bool coffee_usb_poc_emit_cdc", 1)[1].split(
                "static bool coffee_usb_poc_emit_ack", 1)[0]
        self.assertIn("tud_cdc_write(event + offset", poc_output)
        self.assertIn("mp_usbd_task()", poc_output)
        self.assertIn("usb_serial_jtag_write_bytes", poc_output)
        self.assertNotIn("mp_hal_stdout_tx_strn", poc_output)
        self.assertNotIn("mp_os_dupterm_tx_strn", poc_output)

    def test_production_bulk_reader_preserves_bytes_and_bounds_waiting(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        if compiler is None:
            self.skipTest("a C compiler is required for the native USB witness")
        source = ROOT / "firmware/native_transport/coffee_usb_bulk_read.c"
        harness = ROOT / "tools/native_transport/test_coffee_usb_bulk_read.c"
        header = ROOT / "firmware/native_transport"
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "coffee-usb-bulk-read-test"
            built = subprocess.run(
                [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(header), str(source), str(harness),
                 "-o", str(binary)],
                capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            completed = subprocess.run([str(binary)], capture_output=True,
                                       text=True, check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_poc_receiver_reads_native_blocks_and_acks_only_after_storage(self):
        binding = (ROOT / "firmware/native_transport/coffee_usb.c").read_text()
        receiver_start = binding.index(
            "static mp_obj_t coffee_usb_ota_poc_receive(")
        receiver = binding[receiver_start:
            binding.index("static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(",
                          receiver_start)]
        self.assertIn('"data_plane.h"', binding)
        self.assertIn("coffee_usb_bulk_read(buffer", receiver)
        self.assertIn("COFFEE_USB_OTA_POC_BLOCK_BYTES", receiver)
        self.assertLess(receiver.index("coffee_usb_bulk_read(buffer"),
                        receiver.index(
                            "coffee_data_plane_usb_ota_poc_receive_write"))
        self.assertLess(receiver.index(
                            "coffee_data_plane_usb_ota_poc_receive_write"),
                        receiver.index("coffee_usb_poc_emit_ack"))
        self.assertIn("s_usb_poc_bulk_read_stats", receiver)
        self.assertIn("stats.bulk_read_us", receiver)
        self.assertIn("stats.ack_emit_us", receiver)
        self.assertIn("coffee_data_plane_usb_ota_poc_receive_abort(lease)",
                      receiver)
        self.assertIn('\\"size\\"', receiver)
        self.assertIn('\\"block_bytes\\"', receiver)
        self.assertIn('\\"target_slot\\"', receiver)
        self.assertIn('\\"generation\\"', receiver)
        self.assertNotIn("MICROPY_EVENT_POLL_HOOK", receiver)
        self.assertNotIn("socket", receiver)
        native_yield = binding[
            binding.index("static void yield_usb_poc_reader("):
            binding.index("static uint64_t usb_reader_now_ms(")]
        self.assertIn("vTaskDelay(1)", native_yield)
        self.assertNotIn("MICROPY_EVENT_POLL_HOOK", native_yield)


if __name__ == "__main__":
    unittest.main()
