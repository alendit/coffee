"""Display capture, UI, and queued command APIs."""

try:
    from .native_transport_core import (
        CAPTURE_SCHEMA_REVISION,
        COMMAND_DIRECTIONS,
        DISPLAY_CAPTURE_BYTES,
        MAX_COMMAND_BYTES,
        MAX_DISPLAY_CAPTURE_READ_BYTES,
        MAX_DISPLAY_UI_COMMANDS,
        NativeTransportError,
        TRANSPORT_REVISION
    )
except ImportError:
    from native_transport_core import (
        CAPTURE_SCHEMA_REVISION,
        COMMAND_DIRECTIONS,
        DISPLAY_CAPTURE_BYTES,
        MAX_COMMAND_BYTES,
        MAX_DISPLAY_CAPTURE_READ_BYTES,
        MAX_DISPLAY_UI_COMMANDS,
        NativeTransportError,
        TRANSPORT_REVISION
    )

try:
    import ujson as _json
except ImportError:
    import json as _json

class _NativeTransportDisplayMixin:
    @staticmethod
    def _display_capture_id(capture_id):
        if not isinstance(capture_id, str) or len(capture_id) != 32 or \
                any(char not in "0123456789abcdef" for char in capture_id):
            raise NativeTransportError(
                "invalid_display_capture_id",
                "capture_id must be 32 lowercase hex digits")
        return capture_id

    def _display_capture_runtime(self, expected_runtime):
        if not isinstance(expected_runtime, str) or \
                expected_runtime != self.runtime_id:
            raise NativeTransportError(
                "stale_runtime", "display capture targets a different boot runtime")
        return expected_runtime

    @staticmethod
    def _display_capture_result(value):
        if not isinstance(value, dict):
            raise NativeTransportError(
                "invalid_response", "native display capture response is invalid")
        error = value.get("result_error")
        if error is not None:
            codes = {
                "busy": "display_capture_busy",
                "not_found": "display_capture_not_found",
                "capture_id_mismatch": "display_capture_id_mismatch",
                "not_ready": "display_capture_not_ready",
                "invalid_range": "invalid_display_capture_range",
                "invalid_id": "invalid_display_capture_id",
                "stale_runtime": "stale_runtime",
                "display_unavailable": "display_capture_unavailable",
            }
            code = codes.get(error, "display_capture_failed")
            raise NativeTransportError(code, "native display capture operation failed")
        return dict(value)

    @staticmethod
    def _display_capture_identity(value, capture_id):
        if value.get("capture_id") != capture_id or \
                value.get("state") not in ("pending", "ready", "failed"):
            raise NativeTransportError(
                "invalid_response", "native display capture identity is invalid")
        return value

    def display_capture_request(self, capture_id, expected_runtime):
        capture_id = self._display_capture_id(capture_id)
        expected_runtime = self._display_capture_runtime(expected_runtime)
        try:
            value = self._display_capture_identity(
                self._display_capture_result(
                    self._require_driver().display_capture_request(
                        capture_id, expected_runtime)), capture_id)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("display_capture_failed", str(exc))
        value["runtime_id"] = self.runtime_id
        return value

    def display_capture_status(self, capture_id, expected_runtime):
        capture_id = self._display_capture_id(capture_id)
        expected_runtime = self._display_capture_runtime(expected_runtime)
        try:
            value = self._display_capture_identity(
                self._display_capture_result(
                    self._require_driver().display_capture_status(
                        capture_id, expected_runtime)), capture_id)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("display_capture_status_failed", str(exc))
        value["runtime_id"] = self.runtime_id
        return value

    def display_capture_read(self, capture_id, expected_runtime, offset, length):
        capture_id = self._display_capture_id(capture_id)
        expected_runtime = self._display_capture_runtime(expected_runtime)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= DISPLAY_CAPTURE_BYTES:
            raise NativeTransportError("invalid_display_capture_range",
                                       "display capture offset is out of range")
        if isinstance(length, bool) or not isinstance(length, int) or \
                not 1 <= length <= MAX_DISPLAY_CAPTURE_READ_BYTES or \
                length > DISPLAY_CAPTURE_BYTES - offset:
            raise NativeTransportError(
                "invalid_display_capture_range",
                "display capture length must fit a bounded frame range")
        try:
            value = self._display_capture_result(
                self._require_driver().display_capture_read(
                    capture_id, expected_runtime, offset, length))
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("display_capture_read_failed", str(exc))
        if value.get("state") != "ready":
            raise NativeTransportError(
                "invalid_response", "native display capture range is not ready")
        returned_offset, returned_length = value.get("offset"), value.get("length")
        if value.get("capture_id") != capture_id or \
                isinstance(returned_offset, bool) or not isinstance(returned_offset, int) or \
                returned_offset != offset or isinstance(returned_length, bool) or \
                not isinstance(returned_length, int) or returned_length != length or \
                not isinstance(value.get("bytes"), bytes) or \
                len(value["bytes"]) != length:
            raise NativeTransportError(
                "invalid_response", "native display capture range identity is invalid")
        value["runtime_id"] = self.runtime_id
        return value

    def display_capture_release(self, capture_id, expected_runtime):
        capture_id = self._display_capture_id(capture_id)
        expected_runtime = self._display_capture_runtime(expected_runtime)
        try:
            value = self._display_capture_result(
                self._require_driver().display_capture_release(
                    capture_id, expected_runtime))
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("display_capture_release_failed", str(exc))
        if value.get("capture_id") != capture_id or value.get("released") is not True:
            raise NativeTransportError(
                "invalid_response", "native display capture release identity is invalid")
        value["runtime_id"] = self.runtime_id
        return value

    def _display_ui_commands(self, commands):
        if not isinstance(commands, (list, tuple)) or \
                isinstance(commands, (bytes, str)) or \
                not 1 <= len(commands) <= MAX_DISPLAY_UI_COMMANDS:
            raise NativeTransportError(
                "invalid_display_commands",
                "display frame must contain 1..%d commands" % MAX_DISPLAY_UI_COMMANDS)
        return commands

    def display_model(self):
        result = self._require_driver().display_model()
        if isinstance(result, dict):
            result["recipe"] = _json.loads(result.pop("recipe_json"))
        return result

    def display_context(self, context):
        return self._require_driver().display_context(context)

    def display_ui_validate(self, commands, geometry_generation=None):
        commands = self._display_ui_commands(commands)
        try:
            driver = self._require_driver()
            result = driver.display_ui_validate(commands) \
                if geometry_generation is None else \
                driver.display_ui_validate(commands, geometry_generation)
        except Exception as exc:
            raise NativeTransportError("display_validation_failed", str(exc))
        if result is not True and result is not False:
            raise NativeTransportError(
                "invalid_response", "native display validation result is invalid")
        return result

    def display_ui_publish(self, commands, geometry_generation=None):
        commands = self._display_ui_commands(commands)
        try:
            driver = self._require_driver()
            result = driver.display_ui_publish(commands) \
                if geometry_generation is None else \
                driver.display_ui_publish(commands, geometry_generation)
        except Exception as exc:
            raise NativeTransportError("display_publish_failed", str(exc))
        if result is False:
            raise NativeTransportError(
                "display_busy", "native display mailbox is busy; retry the frame")
        if result is not True:
            raise NativeTransportError(
                "invalid_response", "native display publish result is invalid")
        return {"published": True, "command_count": len(commands)}

    def display_ui_wake(self, expected_runtime, seconds=10):
        if not isinstance(expected_runtime, str) or \
                expected_runtime != self.runtime_id:
            raise NativeTransportError(
                "stale_runtime", "display wake targets a different boot runtime")
        if isinstance(seconds, bool) or not isinstance(seconds, int) or \
                not 1 <= seconds <= 30:
            raise NativeTransportError(
                "invalid_display_wake_seconds",
                "display wake duration must be an integer from 1 to 30 seconds")
        try:
            result = self._require_driver().display_ui_wake(
                expected_runtime, seconds)
        except Exception as exc:
            raise NativeTransportError("display_wake_failed", str(exc))
        if result is not True:
            raise NativeTransportError(
                "display_wake_unavailable",
                "native display owner is not ready for this wake request")
        return {"status": "ok", "wake_requested": True,
                "seconds": seconds, "runtime_id": self.runtime_id}

    @staticmethod
    def _display_rotation_value(rotation):
        if isinstance(rotation, bool) or not isinstance(rotation, int) or \
                not 0 <= rotation < 4:
            raise NativeTransportError(
                "invalid_display_rotation", "rotation must be an integer from 0 to 3")
        return rotation

    def display_rotation_initialize(self, rotation):
        rotation = self._display_rotation_value(rotation)
        try:
            accepted = self._require_driver().display_rotation_initialize(rotation)
        except Exception as exc:
            raise NativeTransportError("display_rotation_init_failed", str(exc))
        if accepted is not True:
            raise NativeTransportError(
                "display_rotation_init_rejected",
                "native display owner rejected its initial rotation")
        return {"configured": True, "rotation": rotation}

    def display_rotation_request(self, rotation):
        rotation = self._display_rotation_value(rotation)
        try:
            accepted = self._require_driver().display_rotation_request(rotation)
        except Exception as exc:
            raise NativeTransportError("display_rotation_request_failed", str(exc))
        if accepted is not True:
            raise NativeTransportError(
                "display_rotation_unavailable",
                "native display owner is not ready for rotation")
        return {"accepted": True, "rotation": rotation}

    def enqueue_command(self, direction, payload):
        if not isinstance(direction, str) or direction not in COMMAND_DIRECTIONS:
            raise NativeTransportError(
                "invalid_command_direction",
                "direction must be lcc_to_gicar or gicar_to_lcc")
        if not isinstance(payload, bytes) or not 1 <= len(payload) <= MAX_COMMAND_BYTES:
            raise NativeTransportError(
                "invalid_command_payload",
                "command payload must contain 1..%d bytes" % MAX_COMMAND_BYTES)
        self._bench_ports()
        if self.status().get("generated_command_available") is not True:
            raise NativeTransportError(
                "native_transport_stopped",
                "generated commands require a running native UART owner")
        try:
            receipt = dict(self._require_driver().enqueue_command(direction, payload))
        except Exception as exc:
            message = str(exc)
            raise NativeTransportError(
                "control_owns_target" if message == "control_owns_target" else
                "native_command_rejected", message)
        receipt["runtime_id"] = self.runtime_id
        receipt["profile_revision"] = self.profile_revision
        receipt["transport_revision"] = TRANSPORT_REVISION
        receipt["capture_schema_revision"] = CAPTURE_SCHEMA_REVISION
        receipt["source"] = "generated"
        return receipt

    def command_status(self, command_id):
        if isinstance(command_id, bool) or not isinstance(command_id, int) or command_id <= 0:
            raise NativeTransportError("invalid_command_id", "command id must be positive")
        try:
            receipt = dict(self._require_driver().command_status(command_id))
        except Exception as exc:
            raise NativeTransportError("command_status_failed", str(exc))
        receipt["runtime_id"] = self.runtime_id
        receipt["profile_revision"] = self.profile_revision
        return receipt
