"""Download one immutable native RGB framebuffer and write it as a PNG."""
import base64
import binascii
import math
import os
from pathlib import Path
import struct
import tempfile
import time
import uuid
import zlib
from urllib.parse import urlencode

from firmware.display_dimensions import (DEFAULT_ROTATION, ROTATION_COUNT,
    PORTRAIT_WIDTH, PORTRAIT_HEIGHT, LANDSCAPE_WIDTH, LANDSCAPE_HEIGHT,
    dimensions_for_rotation)

try:
    from .workspace_connection import (ControllerResponseError,
                                      WorkspaceConnectionError)
except ImportError:
    from workspace_connection import (ControllerResponseError,
                                      WorkspaceConnectionError)


WIDTH, HEIGHT = dimensions_for_rotation(DEFAULT_ROTATION)
STRIDE = WIDTH * 3
BYTE_COUNT = STRIDE * HEIGHT
MAX_WIDTH = max(PORTRAIT_WIDTH, LANDSCAPE_WIDTH)
MAX_HEIGHT = max(PORTRAIT_HEIGHT, LANDSCAPE_HEIGHT)
MAX_FRAME_BYTES = max(PORTRAIT_WIDTH * PORTRAIT_HEIGHT,
                      LANDSCAPE_WIDTH * LANDSCAPE_HEIGHT) * 3
MAX_READ_BYTES = 4096
POLL_INTERVAL_SECONDS = 0.05
DEFAULT_WAIT_SECONDS = 5.0
CAPTURE_PATH = "/v1/display/captures"


class ScreenshotError(WorkspaceConnectionError):
    def __init__(self, message, code="screenshot_failed", capture_id=None,
                 runtime_id=None):
        super().__init__(message, code=code, request_id=capture_id)
        self.message = message
        self.capture_id = capture_id
        self.runtime_id = runtime_id
        self.acknowledged = False
        self.slot_released = None

    def __str__(self):
        return self.message


def _valid_capture_id(value):
    return isinstance(value, str) and len(value) == 32 and all(
        char in "0123456789abcdef" for char in value)


def _identity(value, capture_id, runtime_id):
    if not isinstance(value, dict) or value.get("capture_id") != capture_id or \
            value.get("runtime_id") != runtime_id:
        raise ScreenshotError("controller returned a different capture or runtime",
                              "invalid_response", capture_id)


def _integer(value, name, maximum=None):
    if isinstance(value, bool) or not isinstance(value, int) or value < 0 or \
            (maximum is not None and value > maximum):
        raise ScreenshotError("controller returned invalid %s" % name,
                              "invalid_response")
    return value


def _metadata(value, capture_id, runtime_id):
    _identity(value, capture_id, runtime_id)
    if value.get("state") != "ready":
        raise ScreenshotError("capture is not ready", "capture_not_ready", capture_id)
    if value.get("pixel_format") != "rgb888":
        raise ScreenshotError("capture pixel format is not RGB888",
                              "invalid_response", capture_id)
    rotation = None if "rotation" not in value else _integer(
        value.get("rotation"), "rotation", ROTATION_COUNT - 1)
    geometry_generation = None if "display_geometry_generation" not in value else \
        _integer(value.get("display_geometry_generation"),
                 "display_geometry_generation")
    width = _integer(value.get("width"), "width", MAX_WIDTH)
    height = _integer(value.get("height"), "height", MAX_HEIGHT)
    stride = _integer(value.get("stride_bytes"), "stride_bytes", MAX_WIDTH * 3)
    byte_count = _integer(value.get("byte_count"), "byte_count", MAX_FRAME_BYTES)
    generation = _integer(value.get("presented_generation"),
                          "presented_generation")
    presented_at = _integer(value.get("presented_at_us"), "presented_at_us")
    captured_at = _integer(value.get("captured_at_us"), "captured_at_us")
    if value.get("display_awake") not in (True, False) or \
            type(value.get("display_awake")) is not bool:
        raise ScreenshotError("controller returned invalid display_awake",
                              "invalid_response", capture_id)
    supported_dimensions = (width, height) in (
        (PORTRAIT_WIDTH, PORTRAIT_HEIGHT),
        (LANDSCAPE_WIDTH, LANDSCAPE_HEIGHT))
    rotation_matches = rotation is None or \
        dimensions_for_rotation(rotation) == (width, height)
    if not supported_dimensions or not rotation_matches or \
            stride != width * 3 or \
            byte_count != stride * height:
        raise ScreenshotError("capture dimensions, stride, or byte count disagree",
                              "invalid_response", capture_id)
    return {
        "capture_id": capture_id,
        "runtime_id": runtime_id,
        "state": "ready",
        "width": width,
        "height": height,
        "rotation": rotation,
        "display_geometry_generation": geometry_generation,
        "pixel_format": "rgb888",
        "stride_bytes": stride,
        "byte_count": byte_count,
        "presented_generation": generation,
        "presented_at_us": presented_at,
        "captured_at_us": captured_at,
        "display_awake": value["display_awake"],
    }


def _png_chunk(kind, data):
    crc = zlib.crc32(kind)
    crc = zlib.crc32(data, crc) & 0xffffffff
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", crc)


def encode_rgb_png(width, height, rgb_bytes):
    if type(width) is not int or type(height) is not int or \
            width <= 0 or height <= 0 or \
            not isinstance(rgb_bytes, (bytes, bytearray)) or \
            len(rgb_bytes) != width * height * 3:
        raise ValueError("RGB frame dimensions do not match its byte count")
    stride = width * 3
    scanlines = bytearray()
    for row in range(height):
        scanlines.append(0)
        start = row * stride
        scanlines.extend(rgb_bytes[start:start + stride])
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", header) +
            _png_chunk(b"IDAT", zlib.compress(scanlines, 6)) +
            _png_chunk(b"IEND", b""))


def _atomic_write(path, data):
    output = Path(path)
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(
                mode="wb", prefix="." + output.name + ".", suffix=".tmp",
                dir=str(output.parent), delete=False) as target:
            temporary = Path(target.name)
            target.write(data)
            target.flush()
            os.fsync(target.fileno())
        os.replace(str(temporary), str(output))
        temporary = None
    finally:
        if temporary is not None:
            try:
                temporary.unlink()
            except OSError:
                pass


def _status_path(capture_id, runtime_id):
    return "%s/%s?%s" % (CAPTURE_PATH, capture_id,
                          urlencode({"expected_runtime": runtime_id}))


def _read_path(capture_id, runtime_id, offset, length):
    query = urlencode({"expected_runtime": runtime_id, "offset": offset,
                       "length": length})
    return "%s/%s/range?%s" % (CAPTURE_PATH, capture_id, query)


def export_screenshot(connection, runtime_id, output_path, capture_id=None,
                      wait_seconds=DEFAULT_WAIT_SECONDS,
                      sleep=time.sleep, monotonic=time.monotonic):
    """Capture once, download only that slot, write a PNG, and release it."""
    if not isinstance(runtime_id, str) or not runtime_id:
        raise ScreenshotError("controller runtime identity is unavailable",
                              "invalid_runtime", capture_id)
    if capture_id is None:
        capture_id = uuid.uuid4().hex
    if not _valid_capture_id(capture_id):
        raise ScreenshotError("capture_id must be 32 lowercase hex digits",
                              "invalid_capture_id", capture_id)
    if isinstance(wait_seconds, bool) or not isinstance(wait_seconds, (int, float)) or \
            not math.isfinite(float(wait_seconds)) or \
            wait_seconds <= 0 or wait_seconds > 60:
        raise ScreenshotError("screenshot wait must be between 0 and 60 seconds",
                              "invalid_wait", capture_id)

    submitted = False
    primary_error = None
    try:
        try:
            receipt = connection.request(
                "POST", CAPTURE_PATH,
                {"capture_id": capture_id, "expected_runtime": runtime_id})
        except ControllerResponseError:
            raise
        except WorkspaceConnectionError as exc:
            raise ScreenshotError(
                "capture submission outcome is unknown; inspect capture_id %s before requesting again" %
                capture_id, "unknown_outcome", capture_id, runtime_id) from exc
        submitted = True
        _identity(receipt, capture_id, runtime_id)
        if receipt.get("state") == "failed":
            raise ScreenshotError(
                "native capture failed: %s" % (receipt.get("error") or "unknown"),
                "capture_failed", capture_id)
        if receipt.get("state") not in ("pending", "ready"):
            raise ScreenshotError("controller returned an invalid capture state",
                                  "invalid_response", capture_id)

        deadline = monotonic() + float(wait_seconds)
        ready = receipt if receipt.get("state") == "ready" else None
        while ready is None and monotonic() < deadline:
            try:
                status = connection.request(
                    "GET", _status_path(capture_id, runtime_id))
            except WorkspaceConnectionError as exc:
                raise ScreenshotError(
                    "capture status request failed after acknowledgement",
                    "capture_status_failed", capture_id, runtime_id) from exc
            _identity(status, capture_id, runtime_id)
            state = status.get("state")
            if state == "ready":
                ready = status
                break
            if state == "failed":
                raise ScreenshotError(
                    "native capture failed: %s" % (status.get("error") or "unknown"),
                    "capture_failed", capture_id)
            if state != "pending":
                raise ScreenshotError("controller returned an invalid capture state",
                                      "invalid_response", capture_id)
            sleep(POLL_INTERVAL_SECONDS)
        if ready is None:
            raise ScreenshotError(
                "capture remained pending after the bounded wait",
                "capture_pending", capture_id, runtime_id)

        metadata = _metadata(ready, capture_id, runtime_id)
        frame = bytearray(metadata["byte_count"])
        for offset in range(0, metadata["byte_count"], MAX_READ_BYTES):
            length = min(MAX_READ_BYTES, metadata["byte_count"] - offset)
            try:
                page = connection.request(
                    "GET", _read_path(capture_id, runtime_id, offset, length))
            except WorkspaceConnectionError as exc:
                raise ScreenshotError(
                    "capture download failed after acknowledgement",
                    "capture_download_failed", capture_id, runtime_id) from exc
            page_metadata = _metadata(page, capture_id, runtime_id)
            returned_offset, returned_length = page.get("offset"), page.get("length")
            if page_metadata != metadata or type(returned_offset) is not int or \
                    returned_offset != offset or type(returned_length) is not int or \
                    returned_length != length:
                raise ScreenshotError("capture range metadata changed between reads",
                                      "invalid_response", capture_id)
            encoded = page.get("data_base64")
            if not isinstance(encoded, str):
                raise ScreenshotError("capture range omitted its bytes",
                                      "invalid_response", capture_id)
            if len(encoded) != 4 * ((length + 2) // 3):
                raise ScreenshotError("capture range base64 size is invalid",
                                      "invalid_response", capture_id)
            try:
                block = base64.b64decode(encoded, validate=True)
            except (binascii.Error, ValueError) as exc:
                raise ScreenshotError("capture range has invalid base64",
                                      "invalid_response", capture_id) from exc
            if len(block) != length:
                raise ScreenshotError("capture range length did not match its request",
                                      "invalid_response", capture_id)
            frame[offset:offset + length] = block

        if len(frame) != metadata["byte_count"]:
            raise ScreenshotError("capture frame is incomplete", "invalid_response",
                                  capture_id)
        _atomic_write(output_path,
                      encode_rgb_png(metadata["width"], metadata["height"], frame))
        return metadata
    except BaseException as exc:
        if submitted and isinstance(exc, Exception) and \
                not isinstance(exc, ScreenshotError):
            wrapped = ScreenshotError(
                "screenshot operation failed after capture acknowledgement",
                "capture_failed_after_ack", capture_id, runtime_id)
            wrapped.acknowledged = True
            primary_error = wrapped
            raise wrapped from exc
        primary_error = exc
        if isinstance(exc, ScreenshotError) and exc.capture_id is None:
            exc.capture_id = capture_id
            exc.request_id = capture_id
        if isinstance(exc, ScreenshotError):
            exc.runtime_id = runtime_id
            exc.acknowledged = submitted
        raise
    finally:
        # An unknown submission is deliberately left for explicit reconciliation.
        # Once the server acknowledges this ID, release exactly that owned slot.
        if submitted:
            try:
                released = connection.request(
                    "POST", "%s/%s/release" % (CAPTURE_PATH, capture_id),
                    {"expected_runtime": runtime_id})
                if released.get("capture_id") != capture_id or \
                        released.get("released") is not True:
                    raise ScreenshotError("capture slot release was not confirmed",
                                          "release_failed", capture_id, runtime_id)
                if isinstance(primary_error, ScreenshotError):
                    primary_error.slot_released = True
                    primary_error.message += "; capture slot was released during cleanup"
            except Exception as release_error:
                if primary_error is None:
                    error = ScreenshotError(
                        "screenshot was written but capture slot release was not confirmed; "
                        "inspect capture_id=%s runtime_id=%s before reuse" %
                        (capture_id, runtime_id),
                        "release_failed", capture_id, runtime_id)
                    error.acknowledged = True
                    error.slot_released = False
                    raise error from release_error
                if isinstance(primary_error, ScreenshotError):
                    primary_error.slot_released = False
                    primary_error.message += (
                        "; cleanup release was not confirmed; inspect capture_id=%s "
                        "with runtime_id=%s before further action" %
                        (capture_id, runtime_id))
