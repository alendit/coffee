"""Raw MicroPython USB REPL transport."""

import json
import time


EVENT_PREFIX = b"COFFEE_OTA_EVENT:"


class OtaUsbError(ValueError):
    pass


class RawReplSession:
    """Small raw-REPL client; the OTA binary itself stays outside the REPL parser."""

    def __init__(self, port, serial_module=None, timeout=20):
        self.port = port
        self.timeout = timeout
        self._serial_module = serial_module
        self._serial = None
        self._rx = bytearray()
        self._raw = False
        self._script_ended = False

    def open(self):
        if self._serial_module is None:
            try:
                import serial
            except ImportError as exc:
                raise OtaUsbError(
                    "USB OTA requires pyserial; install tools/requirements.txt") from exc
            serial_module = serial
        else:
            serial_module = self._serial_module
        connection = serial_module.Serial()
        connection.port = self.port
        connection.baudrate = 115200
        connection.timeout = 0.1
        connection.write_timeout = self.timeout
        # CoreS3 TinyUSB needs DTR asserted for reliable CDC output. Keep RTS
        # low throughout: bootloader entry requires a prior RTS-high/DTR-low state.
        connection.dtr = False
        connection.rts = False
        connection.dsrdtr = False
        connection.rtscts = False
        try:
            connection.open()
            connection.dtr = True
            # TinyUSB observes the CDC line state asynchronously. Commands sent
            # immediately after DTR can be lost before the console is ready.
            time.sleep(0.5)
        except Exception as exc:
            try:
                connection.close()
            except Exception:
                pass
            raise OtaUsbError("could not open explicit USB port %s: %s" %
                              (self.port, type(exc).__name__)) from exc
        self._serial = connection
        return self

    def close(self):
        if self._serial is not None:
            try:
                self._serial.close()
            finally:
                self._serial = None

    def enter(self):
        # The running application can discard input adjacent to its interrupt.
        # These separate writes and settling intervals also work when a prior
        # session left the console in raw mode (CTRL-A resets its banner).
        self._write(b"\r\x03")
        time.sleep(2)
        self._write(b"\x03")
        time.sleep(2)
        self._write(b"\x01")
        deadline = time.monotonic() + self.timeout
        data = bytearray()
        while time.monotonic() < deadline and len(data) < 16384:
            data.extend(self._read_exact(1, deadline=deadline))
            if data.endswith(b">") and b"raw REPL" in data:
                self._raw = True
                return
        raise OtaUsbError("USB port did not enter MicroPython raw REPL")

    def start_script(self, source):
        if not self._raw:
            raise OtaUsbError("raw REPL is not active")
        self._script_ended = False
        if isinstance(source, str):
            source = source.encode("utf-8")
        self._write(b"\x05A\x01")
        response = self._read_exact(2, deadline=time.monotonic() + self.timeout)
        if response == b"R\x01":
            increment = int.from_bytes(
                self._read_exact(2, deadline=time.monotonic() + self.timeout),
                "little")
            if increment <= 0:
                raise OtaUsbError("MicroPython raw-paste window is invalid")
            self._send_raw_paste(source, increment)
            self._read_until_byte(b"\x04", time.monotonic() + self.timeout)
        elif response == b"R\x00":
            self._write(source + b"\x04")
            if b"OK" not in self._read_until(
                    b"OK", time.monotonic() + self.timeout, 256):
                raise OtaUsbError("MicroPython did not acknowledge raw code")
        elif response == b"ra":
            self._read_until(b">", time.monotonic() + self.timeout, 256)
            self._write(source + b"\x04")
            self._read_until(b"OK", time.monotonic() + self.timeout, 256)
        else:
            raise OtaUsbError("MicroPython rejected raw-paste negotiation")

    def _send_raw_paste(self, source, increment):
        offset = 0
        credit = increment
        while offset < len(source):
            if credit == 0:
                token = self._read_exact(
                    1, deadline=time.monotonic() + self.timeout)
                if token == b"\x04":
                    self._write(b"\x04")
                    raise OtaUsbError("MicroPython ended raw-paste input early")
                if token != b"\x01":
                    raise OtaUsbError("invalid MicroPython raw-paste flow token")
                credit += increment
            count = min(credit, len(source) - offset)
            self._write(source[offset:offset + count])
            offset += count
            credit -= count
        self._write(b"\x04")

    def write_binary(self, value):
        self._write(value)

    def read_event(self, timeout=90, prefix=None):
        event_prefix = EVENT_PREFIX if prefix is None else prefix
        if isinstance(event_prefix, str):
            event_prefix = event_prefix.encode("ascii")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = self._read_line(deadline)
            if not line.startswith(event_prefix):
                continue
            try:
                _, kind, payload = line.split(b":", 2)
                return kind.decode("ascii"), json.loads(payload.decode("utf-8"))
            except (ValueError, UnicodeError) as exc:
                raise OtaUsbError("device returned an invalid USB OTA event") from exc
        raise OtaUsbError("timed out waiting for USB OTA progress; query status before retrying")

    def finish_script(self, timeout=30):
        self._read_until(b"\x04\x04>", time.monotonic() + timeout, 8192)
        self._script_ended = True

    def read_script_result(self, timeout=None, output_limit=4096,
                           error_limit=4096):
        """Read stdout and stderr from a finite raw-REPL script without reset."""
        if not self._raw or self._script_ended:
            raise OtaUsbError("cannot read a result without an active raw script")
        duration = self.timeout if timeout is None else timeout
        deadline = time.monotonic() + duration
        output = self._read_until(b"\x04", deadline, output_limit)
        error = self._read_until(b"\x04", deadline, error_limit)
        self._read_until(b">", deadline, 64)
        self._script_ended = True
        if error[:-1].strip():
            raise OtaUsbError("remote raw script failed; inspect its bounded output")
        return output[:-1]

    def restart_application(self):
        if not self._raw or not self._script_ended:
            raise OtaUsbError("cannot safely restart while the USB receiver is active")
        self.start_script(b"import machine\nmachine.reset()\n")
        self._serial.flush()

    def _write(self, value):
        if self._serial is None:
            raise OtaUsbError("USB serial port is closed")
        view = memoryview(value)
        offset = 0
        while offset < len(view):
            written = self._serial.write(view[offset:])
            if not written:
                raise OtaUsbError("USB serial write made no progress")
            offset += written

    def _read_exact(self, count, deadline):
        result = bytearray()
        while len(result) < count:
            if self._rx:
                result.append(self._rx.pop(0))
                continue
            if time.monotonic() >= deadline:
                raise OtaUsbError("USB serial response timed out")
            part = self._serial.read(count - len(result))
            if part:
                result.extend(part)
        return bytes(result)

    def _read_until(self, marker, deadline, limit):
        result = bytearray()
        while marker not in result and len(result) < limit:
            result.extend(self._read_exact(1, deadline))
        if marker not in result:
            raise OtaUsbError("USB raw-REPL response exceeded its bound")
        return bytes(result)

    def _read_until_byte(self, marker, deadline):
        while True:
            if self._read_exact(1, deadline) == marker:
                return

    def _read_line(self, deadline):
        result = bytearray()
        while True:
            result.extend(self._read_exact(1, deadline))
            if result.endswith(b"\n"):
                return bytes(result).strip()
            if result.endswith(b"\x04\x04>") or result.endswith(b"\x04>"):
                raise OtaUsbError("remote raw script ended without an OTA event")
            diagnostic = bytes(result).replace(b"\x04", b"")
            if b"Traceback" in diagnostic or b"SyntaxError" in diagnostic:
                message = diagnostic[:160].decode("utf-8", "replace").strip()
                raise OtaUsbError("remote raw script failed before an OTA event: " + message)
            if len(result) > 4096:
                raise OtaUsbError("USB OTA event line exceeded its bound")
