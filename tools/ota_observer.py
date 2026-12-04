"""Small passive helpers shared by OTA observation entrypoints."""

import os
import time
import threading

try:
    import serial
except ImportError:
    serial = None


def _serial_error_types():
    if serial is None:
        return (OSError,)
    return (OSError, serial.SerialException)


class PassiveUsbConsole:
    """Capture console bytes; assert CoreS3 CDC DTR with RTS held low."""

    def __init__(self, port, output_path=None):
        self.port = port
        self.started = time.monotonic()
        self.next_open = self.started
        self.connection = None
        self.output_path = None if output_path is None else str(output_path)
        self.output = None
        if output_path is not None:
            descriptor = os.open(self.output_path,
                                 os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
            self.output = os.fdopen(descriptor, "wb")
        self.open_attempts = 0
        self.open_successes = 0
        self.reconnects = 0
        self.open_errors = 0
        self.read_errors = 0
        self.write_error = False
        self.last_open_error_type = None
        self.last_read_error_type = None
        self.bytes_received = 0
        self.first_byte_seconds = None
        self.last_byte_seconds = None
        self._stop = None
        self._thread = None
        self.background_error_type = None
        if port is not None:
            self.poll()

    def start_background(self):
        if self.port is None or self._thread is not None:
            return
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run_background, daemon=True)
        self._thread.start()

    @property
    def background_reading(self):
        return self._thread is not None and self._thread.is_alive()

    def _run_background(self):
        while not self._stop.is_set():
            try:
                self.poll()
            except Exception as exc:
                self.background_error_type = type(exc).__name__
                return
            self._stop.wait(0.03)

    def stop_background(self):
        if self._stop is None:
            return
        self._stop.set()
        self._thread.join()
        self._thread = None
        self._stop = None

    def poll(self):
        if self.port is None:
            return
        now = time.monotonic()
        if self.connection is None and now >= self.next_open:
            self.open_attempts += 1
            if serial is None:
                self.open_errors += 1
                self.last_open_error_type = "SerialUnavailable"
                self.next_open = time.monotonic() + 1
                return
            candidate = None
            try:
                candidate = serial.Serial()
                candidate.port = self.port
                candidate.baudrate = 115200
                candidate.timeout = 0
                candidate.dtr = False
                candidate.rts = False
                candidate.dsrdtr = False
                candidate.rtscts = False
                candidate.open()
                # CoreS3 TinyUSB needs DTR asserted for reliable CDC output.
                # Keep RTS low so opening the console cannot request bootloader entry.
                candidate.dtr = True
                self.connection = candidate
                self.open_successes += 1
                if self.open_successes > 1:
                    self.reconnects += 1
            except _serial_error_types() as exc:
                self.open_errors += 1
                self.last_open_error_type = type(exc).__name__
                if candidate is not None:
                    try:
                        candidate.close()
                    except _serial_error_types():
                        pass
                self.next_open = time.monotonic() + 1

        if self.connection is None:
            return
        try:
            chunk = self.connection.read(65536)
        except _serial_error_types() as exc:
            self.read_errors += 1
            self.last_read_error_type = type(exc).__name__
            self._close_connection()
            self.next_open = time.monotonic() + 1
            return
        if not chunk:
            return
        now = time.monotonic()
        if self.first_byte_seconds is None:
            self.first_byte_seconds = now - self.started
        self.last_byte_seconds = now - self.started
        self.bytes_received += len(chunk)
        if self.output is not None and not self.write_error:
            try:
                self.output.write(chunk)
                self.output.flush()
            except OSError:
                self.write_error = True

    def _close_connection(self):
        connection, self.connection = self.connection, None
        if connection is not None:
            try:
                connection.close()
            except _serial_error_types():
                pass

    def snapshot(self):
        if self.port is None:
            outcome = "disabled"
        elif self.write_error:
            outcome = "write_error"
        elif self.bytes_received:
            outcome = "captured"
        elif self.background_error_type or self.read_errors:
            outcome = "read_error"
        elif self.open_successes:
            outcome = "no_output"
        elif self.open_errors:
            outcome = "open_failed"
        else:
            outcome = "not_opened"
        return {
            "enabled": self.port is not None,
            "port": self.port,
            "output_path": self.output_path,
            "outcome": outcome,
            "bytes_received": self.bytes_received,
            "open_attempts": self.open_attempts,
            "open_successes": self.open_successes,
            "reconnects": self.reconnects,
            "open_errors": self.open_errors,
            "last_open_error_type": self.last_open_error_type,
            "read_errors": self.read_errors,
            "last_read_error_type": self.last_read_error_type,
            "write_error": self.write_error,
            "first_byte_seconds": self.first_byte_seconds,
            "last_byte_seconds": self.last_byte_seconds,
            "background_error_type": self.background_error_type,
            "background_reading": self.background_reading,
            "connection_open": self.connection is not None,
        }

    def close(self):
        self.stop_background()
        self._close_connection()
        if self.output is not None:
            try:
                self.output.close()
            except OSError:
                self.write_error = True
            self.output = None
