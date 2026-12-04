"""Host adapter that invokes the generated production C codec with ctypes."""

import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from firmware.lcc_builtin_protocol import BUILTIN_FRAME_ROWS, BUILTIN_SIGNAL_ROWS


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "firmware/native_transport"
TEST_NATIVE = ROOT / "tools/native_transport"
_SIGNALS = {row[0]: row for row in BUILTIN_SIGNAL_ROWS}


def _array(data):
    return (ctypes.c_uint8 * len(data)).from_buffer_copy(data)


def _build_library():
    compiler = shutil.which("cc") or shutil.which("clang") or \
        shutil.which("gcc")
    if compiler is None:
        raise RuntimeError("a C compiler is required for native codec tests")
    work = tempfile.TemporaryDirectory(prefix="coffee-native-codec-")
    suffix = ".dylib" if sys.platform == "darwin" else ".so"
    output = Path(work.name) / ("protocol_codec" + suffix)
    command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
               "-fPIC", "-I", str(NATIVE)]
    command.extend(["-dynamiclib"] if sys.platform == "darwin" else ["-shared"])
    command.extend([str(TEST_NATIVE / "protocol_codec_test_adapter.c"),
                    "-o", str(output)])
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                            timeout=60)
    if result.returncode != 0:
        work.cleanup()
        raise RuntimeError(result.stdout + result.stderr)
    return work, ctypes.CDLL(os.fspath(output))


class NativeProtocolCodec:
    """Expose the same typed operations as coffee_uart over generated C code."""

    def __init__(self):
        self._work, self._library = _build_library()
        byte_pointer = ctypes.POINTER(ctypes.c_uint8)
        self._library.coffee_test_protocol_validate.argtypes = [
            ctypes.c_char_p, byte_pointer, ctypes.c_size_t]
        self._library.coffee_test_protocol_validate.restype = ctypes.c_int
        self._library.coffee_test_protocol_decode_frame.argtypes = [
            ctypes.c_char_p, byte_pointer, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_int32), ctypes.POINTER(ctypes.c_uint32),
            ctypes.POINTER(ctypes.c_int32)]
        self._library.coffee_test_protocol_decode_frame.restype = ctypes.c_int
        self._library.coffee_test_protocol_decode_signal.argtypes = [
            ctypes.c_char_p, byte_pointer, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_int32)]
        self._library.coffee_test_protocol_decode_signal.restype = ctypes.c_int
        self._library.coffee_test_protocol_encode_signal.argtypes = [
            ctypes.c_char_p, ctypes.c_int32, byte_pointer, byte_pointer,
            byte_pointer]
        self._library.coffee_test_protocol_encode_signal.restype = ctypes.c_int
        self._library.coffee_test_protocol_repair_frame.argtypes = [
            ctypes.c_char_p, byte_pointer, ctypes.c_size_t]
        self._library.coffee_test_protocol_repair_frame.restype = ctypes.c_int
        self._library.coffee_test_protocol_make_frame.argtypes = [
            ctypes.c_char_p, byte_pointer, ctypes.c_size_t, byte_pointer]
        self._library.coffee_test_protocol_make_frame.restype = ctypes.c_int

    @staticmethod
    def _name(name):
        if not isinstance(name, str):
            raise TypeError("protocol name must be a string")
        return name.encode("ascii")

    def protocol_validate_frame(self, frame_name, frame):
        raw = bytes(frame)
        return bool(self._library.coffee_test_protocol_validate(
            self._name(frame_name), _array(raw), len(raw)))

    def protocol_decode_frame(self, frame_name, frame):
        raw = bytes(frame)
        values = (ctypes.c_int32 * len(BUILTIN_SIGNAL_ROWS))()
        signal_mask = ctypes.c_uint32()
        sensor_adc = ctypes.c_int32(-1)
        if not self._library.coffee_test_protocol_decode_frame(
                self._name(frame_name), _array(raw), len(raw), values,
                ctypes.byref(signal_mask), ctypes.byref(sensor_adc)):
            raise ValueError("frame does not match the built-in protocol")
        decoded = {}
        for index, row in enumerate(BUILTIN_SIGNAL_ROWS):
            if signal_mask.value & (1 << index):
                decoded[row[0]] = bool(values[index]) if row[6] == "boolean" \
                    else int(values[index])
        if frame_name == "gicar_reply":
            decoded["_sensor_adc"] = None if sensor_adc.value < 0 else \
                int(sensor_adc.value)
        return decoded

    def protocol_decode_signal(self, signal_name, frame):
        raw = bytes(frame)
        value = ctypes.c_int32()
        if not self._library.coffee_test_protocol_decode_signal(
                self._name(signal_name), _array(raw), len(raw),
                ctypes.byref(value)):
            raise ValueError("frame does not match the signal protocol")
        row = _SIGNALS[signal_name]
        return bool(value.value) if row[6] == "boolean" else int(value.value)

    def protocol_encode_signal(self, signal_name, value):
        row = _SIGNALS[signal_name]
        if row[6] == "boolean":
            if type(value) is not bool:
                raise TypeError("boolean signal needs bool")
            numeric = int(value)
        else:
            if isinstance(value, bool) or not isinstance(value, int):
                raise TypeError("numeric signal needs int")
            numeric = value
        offset = ctypes.c_uint8()
        mask = ctypes.c_uint8()
        encoded = ctypes.c_uint8()
        if not self._library.coffee_test_protocol_encode_signal(
                self._name(signal_name), numeric, ctypes.byref(offset),
                ctypes.byref(mask), ctypes.byref(encoded)):
            raise ValueError("signal value is out of range")
        return offset.value, mask.value, encoded.value

    def protocol_repair_frame(self, frame_name, frame):
        raw = bytes(frame)
        repaired = _array(raw)
        if not self._library.coffee_test_protocol_repair_frame(
                self._name(frame_name), repaired, len(raw)):
            raise ValueError("frame length does not match")
        return bytes(repaired)

    def protocol_make_frame(self, frame_name, payload):
        raw = bytes(payload)
        row = next((item for item in BUILTIN_FRAME_ROWS
                    if item[0] == frame_name), None)
        if row is None:
            raise ValueError("unknown built-in frame")
        frame = (ctypes.c_uint8 * row[2])()
        if not self._library.coffee_test_protocol_make_frame(
                self._name(frame_name), _array(raw), len(raw), frame):
            raise ValueError("payload does not match the built-in frame")
        return bytes(frame)


NATIVE_PROTOCOL = NativeProtocolCodec()
