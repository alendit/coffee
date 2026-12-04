"""Focused tests for passive USB console observation."""

import json
import tempfile
from pathlib import Path
import threading
import time
import unittest
from unittest import mock

from tools import ota_observer, ota_update


class PassiveUsbConsoleTests(unittest.TestCase):
    def test_zero_bytes_are_reported_with_core_s3_lines_and_no_commands(self):
        class FakeSerial:
            instances = []

            def __init__(self):
                type(self).instances.append(self)
                self.dtr = self.rts = True
                self.dsrdtr = self.rtscts = True
                self.writes = []

            def open(self):
                self.lines_at_open = (self.dtr, self.rts,
                                      self.dsrdtr, self.rtscts)

            def read(self, _count):
                return b""

            def write(self, data):
                self.writes.append(data)

            def close(self):
                pass

        class FakeSerialModule:
            Serial = FakeSerial
            SerialException = OSError

        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "console.log"
            with mock.patch.object(ota_observer, "serial", FakeSerialModule):
                capture = ota_observer.PassiveUsbConsole("/dev/test", output)
                capture.poll()
                snapshot = capture.snapshot()
                capture.close()
            console_bytes = output.read_bytes()

            self.assertEqual(snapshot["outcome"], "no_output")
            self.assertEqual(snapshot["open_attempts"], 1)
            self.assertEqual(snapshot["open_successes"], 1)
            self.assertEqual(snapshot["bytes_received"], 0)
            self.assertFalse(FakeSerial.instances[0].lines_at_open[0])
            self.assertFalse(FakeSerial.instances[0].lines_at_open[1])
            self.assertTrue(FakeSerial.instances[0].dtr)
            self.assertFalse(FakeSerial.instances[0].rts)
            self.assertEqual(FakeSerial.instances[0].writes, [])
            self.assertEqual(console_bytes, b"")
            self.assertEqual(output.stat().st_mode & 0o777, 0o600)

    def test_serial_errors_and_reconnects_are_counted_with_captured_bytes(self):
        clock = [0.0]

        class FakeSerial:
            instances = []

            def __init__(self):
                self.read_calls = 0
                self.closed = False
                type(self).instances.append(self)

            def open(self):
                pass

            def read(self, _count):
                self.read_calls += 1
                if len(type(self).instances) == 1 and self.read_calls == 2:
                    raise OSError("port dropped")
                if len(type(self).instances) > 1:
                    return b"boot"
                return b""

            def close(self):
                self.closed = True

        class FakeSerialModule:
            Serial = FakeSerial
            SerialException = OSError

        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "console.log"
            with mock.patch.object(ota_observer.time, "monotonic",
                                   side_effect=lambda: clock[0]), \
                    mock.patch.object(ota_observer, "serial", FakeSerialModule):
                capture = ota_observer.PassiveUsbConsole("/dev/test", output)
                capture.poll()
                clock[0] = 1.0
                capture.poll()
                snapshot = capture.snapshot()
                capture.close()
            console_bytes = output.read_bytes()

        self.assertEqual(snapshot["outcome"], "captured")
        self.assertEqual(snapshot["bytes_received"], 4)
        self.assertEqual(snapshot["read_errors"], 1)
        self.assertEqual(snapshot["open_successes"], 2)
        self.assertEqual(snapshot["reconnects"], 1)
        self.assertTrue(FakeSerial.instances[0].closed)
        self.assertEqual(console_bytes, b"boot")

    def test_background_reader_failure_is_not_reported_as_no_output(self):
        failed = threading.Event()

        class FakeSerial:
            def __init__(self):
                self.read_calls = 0

            def open(self):
                pass

            def read(self, _count):
                self.read_calls += 1
                if self.read_calls == 1:
                    return b""
                failed.set()
                raise RuntimeError("private reader failure")

            def close(self):
                pass

        class FakeSerialModule:
            Serial = FakeSerial
            SerialException = OSError

        with mock.patch.object(ota_observer, "serial", FakeSerialModule):
            capture = ota_observer.PassiveUsbConsole("/dev/test")
            capture.start_background()
            self.assertTrue(failed.wait(timeout=1))
            snapshot = capture.snapshot()
            capture.close()

        self.assertEqual(snapshot["outcome"], "read_error")
        self.assertEqual(snapshot["background_error_type"], "RuntimeError")
        self.assertEqual(snapshot["bytes_received"], 0)

    def test_open_failure_is_visible_and_remains_zero_byte_capture(self):
        class FakeSerialModule:
            SerialException = OSError

        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "console.log"
            FakeSerialModule.Serial = mock.Mock(side_effect=OSError("no device"))
            with mock.patch.object(ota_observer, "serial", FakeSerialModule):
                capture = ota_observer.PassiveUsbConsole("/dev/missing", output)
                snapshot = capture.snapshot()
                capture.close()
            console_bytes = output.read_bytes()

        self.assertEqual(snapshot["outcome"], "open_failed")
        self.assertEqual(snapshot["open_errors"], 1)
        self.assertEqual(snapshot["bytes_received"], 0)
        self.assertEqual(console_bytes, b"")

    def test_existing_capture_file_is_never_overwritten(self):
        class FakeSerialModule:
            SerialException = OSError
            Serial = mock.Mock()

        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "console.log"
            output.write_bytes(b"preserve existing capture")
            with mock.patch.object(ota_observer, "serial", FakeSerialModule):
                with self.assertRaises(FileExistsError):
                    ota_observer.PassiveUsbConsole("/dev/test", output)

            self.assertEqual(output.read_bytes(), b"preserve existing capture")
            FakeSerialModule.Serial.assert_not_called()

    def test_background_reader_captures_while_http_status_probe_blocks(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        intent = {"transaction_id": transaction_id, "generation": 117,
                  "candidate_slot": 1, "candidate": candidate,
                  "good_slot": 0, "previous": previous}
        confirmed = {"backend": "dual_slot", "usb_ota_poc": {
            "lookup": "present", "state": "GOOD", "generation": 120,
            "good_slot": 1, "slots": [previous, candidate]}}
        reader_condition = threading.Condition()
        reader_threads = []

        class FakeSerial:
            def __init__(self):
                self.dtr = self.rts = False

            def open(self):
                pass

            def read(self, _count):
                with reader_condition:
                    reader_threads.append(threading.get_ident())
                    reader_condition.notify_all()
                return b"boot"

            def close(self):
                pass

        class FakeSerialModule:
            Serial = FakeSerial
            SerialException = OSError

        class BlockingClient:
            def __init__(self):
                self.probe_reads = []
                self.timeouts = []
                self.status_calls = 0

            def status(self, _transaction, timeout=None):
                caller = threading.get_ident()
                self.timeouts.append(timeout)
                with reader_condition:
                    before = len(reader_threads)
                    read_while_blocked = reader_condition.wait_for(
                        lambda: len(reader_threads) > before, timeout=0.5)
                    new_readers = reader_threads[before:]
                self.probe_reads.append(read_while_blocked and
                                        any(reader != caller for reader in new_readers))
                time.sleep(0.12)
                self.status_calls += 1
                if self.status_calls == 1:
                    raise ota_update.OtaCliError(
                        "controller request outcome is unknown: network request timed out",
                        kind="network_timeout")
                return confirmed

        with tempfile.TemporaryDirectory() as home, \
                mock.patch.object(Path, "home", return_value=Path(home)), \
                mock.patch.object(ota_observer, "serial", FakeSerialModule):
            attempt = Path(home) / ".coffee-ota" / "activation-attempts" / \
                (transaction_id + "-117")
            attempt.parent.mkdir(parents=True)
            attempt.write_text(json.dumps(intent), encoding="utf-8")
            report_path = Path(home) / "observation.json"
            capture = ota_observer.PassiveUsbConsole("/dev/test")
            capture.start_background()
            client = BlockingClient()
            try:
                report = ota_update._observe_activation(
                    client, transaction_id, 3.4, report_path, capture=capture)
            finally:
                capture.close()

        self.assertEqual(report["result"], "confirmed_candidate")
        self.assertTrue(client.probe_reads)
        self.assertTrue(all(client.probe_reads))
        self.assertTrue(all(0 < timeout <= 1.5 for timeout in client.timeouts))
        self.assertEqual(report["status_errors"], 1)


if __name__ == "__main__":
    unittest.main()
