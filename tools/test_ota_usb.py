"""Tests for the shared raw MicroPython USB connection."""

import types
import unittest
from unittest import mock

from tools import ota_usb


class FakeSerial:
    def __init__(self):
        self.rx = bytearray()
        self.writes = []
        self.source = bytearray()
        self.window = 64
        self.used = 0
        self.opened = False
        self._dtr = None
        self._rts = None
        self.line_states = []
        self.bootloader_requests = 0
        self.port = None
        self.baudrate = None
        self.timeout = None
        self.write_timeout = None

    @property
    def dtr(self):
        return self._dtr

    @dtr.setter
    def dtr(self, value):
        previous = (self._dtr, self._rts)
        self._dtr = value
        self._record_lines(previous)

    @property
    def rts(self):
        return self._rts

    @rts.setter
    def rts(self, value):
        previous = (self._dtr, self._rts)
        self._rts = value
        self._record_lines(previous)

    def _record_lines(self, previous):
        current = (self._dtr, self._rts)
        self.line_states.append(current)
        if previous == (False, True) and current == (True, False):
            self.bootloader_requests += 1

    def open(self):
        self.opened = True
        self.assert_lines_low()

    def assert_lines_low(self):
        if self.dtr is not False or self.rts is not False:
            raise AssertionError("USB open attempted to assert modem lines")

    def close(self):
        self.opened = False

    def flush(self):
        pass

    def write(self, value):
        value = bytes(value)
        self.writes.append(value)
        if value in (b"\r\x03", b"\x03"):
            self.rx.extend(b"KeyboardInterrupt\r\n>>> ")
        elif value == b"\x01":
            self.rx.extend(b"\r\nraw REPL; CTRL-B to exit\r\n>")
        elif value == b"\x05A\x01":
            self.rx.extend(b"R\x01" + self.window.to_bytes(2, "little"))
            self.source.clear()
            self.used = 0
        elif value == b"\x04":
            self.rx.append(4)
        else:
            self.source.extend(value)
            self.used += len(value)
            if self.used == self.window:
                self.rx.append(1)
                self.used = 0
        return len(value)

    def read(self, count):
        if not self.rx:
            return b""
        value = self.rx[:count]
        del self.rx[:count]
        return bytes(value)


class RawReplTests(unittest.TestCase):
    def test_raw_paste_obeys_credit_and_asserts_dtr_without_bootloader_transition(self):
        serial = FakeSerial()
        module = types.SimpleNamespace(Serial=lambda: serial)
        session = ota_usb.RawReplSession("/dev/test", serial_module=module)
        session.open()
        session.enter()
        source = b"x = 'coffee'\n" * 80
        session.start_script(source)
        self.assertEqual(bytes(serial.source), source)
        self.assertTrue(all(len(value) <= serial.window for value in serial.writes
                            if value not in (b"\r\x03", b"\x03", b"\x01", b"\x05A\x01", b"\x04")))
        self.assertEqual(serial.dtr, True)
        self.assertEqual(serial.rts, False)
        self.assertIn((False, False), serial.line_states)
        self.assertEqual(serial.line_states[-1], (True, False))
        self.assertEqual(serial.bootloader_requests, 0)
        session.close()

    def test_entry_separates_interrupts_and_raw_request(self):
        serial = FakeSerial()
        session = ota_usb.RawReplSession(
            "/dev/test", serial_module=types.SimpleNamespace(Serial=lambda: serial))
        with mock.patch.object(ota_usb.time, "sleep") as sleep:
            session.open()
            try:
                session.enter()
                self.assertEqual(serial.writes, [b"\r\x03", b"\x03", b"\x01"])
                self.assertEqual(sleep.call_args_list,
                                 [mock.call(0.5), mock.call(2), mock.call(2)])
                self.assertTrue(session._raw)
            finally:
                session.close()

    def test_raw_script_traceback_and_silent_end_fail_without_event_timeout(self):
        for response, expected in (
                (b"\x04Traceback (most recent call last):\n...\x04>", "Traceback"),
                (b"\x04\x04>", "ended without an OTA event")):
            serial = FakeSerial()
            serial.rx.extend(response)
            session = ota_usb.RawReplSession("/dev/test", serial_module=None)
            session._serial = serial
            session._raw = True
            with self.assertRaisesRegex(ota_usb.OtaUsbError, expected):
                session.read_event(timeout=5)

    def test_finite_raw_script_result_reads_output_without_reset(self):
        serial = FakeSerial()
        serial.rx.extend(b"COFFEE_PANIC:abc\x04\x04>")
        session = ota_usb.RawReplSession("/dev/test", serial_module=None)
        session._serial = serial
        session._raw = True

        self.assertEqual(session.read_script_result(), b"COFFEE_PANIC:abc")
        self.assertTrue(session._script_ended)
        self.assertFalse(any(b"machine.reset" in write for write in serial.writes))
        with self.assertRaisesRegex(ota_usb.OtaUsbError, "active raw script"):
            session.read_script_result()

    def test_finite_raw_script_reports_remote_stderr_without_exposing_it(self):
        serial = FakeSerial()
        serial.rx.extend(b"partial\x04secret traceback\x04>")
        session = ota_usb.RawReplSession("/dev/test", serial_module=None)
        session._serial = serial
        session._raw = True

        with self.assertRaisesRegex(ota_usb.OtaUsbError, "inspect its bounded output") as error:
            session.read_script_result()
        self.assertNotIn("secret", str(error.exception))

    def test_application_restore_uses_normal_machine_reset_not_bootloader(self):
        serial = FakeSerial()
        module = types.SimpleNamespace(Serial=lambda: serial)
        session = ota_usb.RawReplSession("/dev/test", serial_module=module)
        session.open()
        session._raw = True
        session._script_ended = True
        session.restart_application()
        source = b"".join(serial.writes)
        self.assertIn(b"import machine\nmachine.reset()\n", source)
        self.assertNotIn(b"bootloader", source.lower())
        session.close()


if __name__ == "__main__":
    unittest.main()
