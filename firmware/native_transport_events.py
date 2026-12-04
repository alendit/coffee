"""Machine event and protocol APIs."""

try:
    from .native_transport_core import (
        NativeTransportError
    )
except ImportError:
    from native_transport_core import (
        NativeTransportError
    )

class _NativeTransportEventsMixin:
    def service_request(self, session_id, request_id, payload):
        if not isinstance(session_id, str) or not session_id or \
                len(session_id) > 63:
            raise NativeTransportError("invalid_control_session",
                                       "control session identity is invalid")
        if isinstance(request_id, bool) or not isinstance(request_id, int) or \
                not 1 <= request_id <= 0x7fffffff:
            raise NativeTransportError("invalid_control_request",
                                       "control request identity is invalid")
        if not isinstance(payload, bytes) or not 9 <= len(payload) <= 1024:
            raise NativeTransportError("invalid_service_request",
                                       "bounded service request bytes are invalid")
        try:
            return dict(self._require_driver().control_service(
                session_id, request_id, payload))
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("native_service_request_failed", str(exc))

    def machine_events(self, after_sequence=0, limit=16):
        if isinstance(after_sequence, bool) or \
                not isinstance(after_sequence, int) or \
                not 0 <= after_sequence <= 0x7fffffff:
            raise NativeTransportError("invalid_machine_event_cursor",
                                       "machine event cursor is invalid")
        if isinstance(limit, bool) or not isinstance(limit, int) or \
                not 1 <= limit <= 16:
            raise NativeTransportError("invalid_machine_event_limit",
                                       "machine event limit is invalid")
        try:
            result = self._require_driver().machine_events(
                after_sequence, limit)
        except Exception as exc:
            raise NativeTransportError("native_machine_events_failed", str(exc))
        if not isinstance(result, dict):
            raise NativeTransportError("native_machine_events_invalid",
                                       "native machine event batch is malformed")
        records = result.get("records")
        if not isinstance(records, (list, tuple)) or len(records) > limit or \
                any(not isinstance(record, dict) for record in records):
            raise NativeTransportError("native_machine_events_invalid",
                                       "native machine event batch is malformed")
        return {"newest_sequence": result.get("newest_sequence", 0),
                "lost": result.get("lost", 0),
                "records": tuple(records)}

    def machine_events_filtered(self, after_sequence, limit, direction_mask,
                                signal_mask, kind_mask, view,
                                baseline_state=None):
        try:
            return self._require_driver().machine_events_filtered(
                after_sequence, limit, direction_mask, signal_mask, kind_mask,
                view, baseline_state)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("native_machine_events_filtered_failed",
                                       str(exc))

    def _protocol_call(self, method_name, *args):
        try:
            return getattr(self._require_driver(), method_name)(*args)
        except OverflowError as exc:
            raise ValueError(str(exc))
        except (TypeError, ValueError, NativeTransportError):
            raise
        except Exception as exc:
            raise NativeTransportError("native_protocol_codec_failed", str(exc))

    def protocol_validate_frame(self, frame_name, frame):
        return bool(self._protocol_call("protocol_validate_frame",
                                        frame_name, frame))

    def protocol_decode_frame(self, frame_name, frame):
        return self._protocol_call("protocol_decode_frame", frame_name, frame)

    def protocol_decode_signal(self, signal_name, frame):
        return self._protocol_call("protocol_decode_signal", signal_name, frame)

    def protocol_encode_signal(self, signal_name, value):
        return tuple(self._protocol_call("protocol_encode_signal",
                                         signal_name, value))

    def protocol_repair_frame(self, frame_name, frame):
        return bytes(self._protocol_call("protocol_repair_frame",
                                         frame_name, frame))

    def protocol_make_frame(self, frame_name, payload):
        return bytes(self._protocol_call("protocol_make_frame",
                                         frame_name, payload))

    def touch_events(self, after_sequence=0, limit=16):
        if isinstance(after_sequence, bool) or \
                not isinstance(after_sequence, int) or \
                not 0 <= after_sequence <= 0x7fffffff:
            raise NativeTransportError("invalid_touch_event_cursor",
                                       "touch event cursor is invalid")
        if isinstance(limit, bool) or not isinstance(limit, int) or \
                not 1 <= limit <= 16:
            raise NativeTransportError("invalid_touch_event_limit",
                                       "touch event limit is invalid")
        try:
            result = dict(self._require_driver().touch_events(
                after_sequence, limit))
        except Exception as exc:
            raise NativeTransportError("native_touch_events_failed", str(exc))
        records = result.get("records")
        if not isinstance(records, (list, tuple)) or len(records) > limit:
            raise NativeTransportError("native_touch_events_invalid",
                                       "native touch event batch is malformed")
        newest = result.get("newest_sequence", 0)
        lost = result.get("lost", 0)
        if isinstance(newest, bool) or not isinstance(newest, int) or \
                not 0 <= newest <= 0x7fffffff or isinstance(lost, bool) or \
                not isinstance(lost, int) or lost < 0:
            raise NativeTransportError("native_touch_events_invalid",
                                       "native touch cursor metadata is malformed")
        copied = []
        previous = after_sequence
        for record in records:
            if not isinstance(record, dict):
                raise NativeTransportError("native_touch_events_invalid",
                                           "native touch record is malformed")
            sequence = record.get("sequence")
            if isinstance(sequence, bool) or not isinstance(sequence, int) or \
                    not previous < sequence <= newest:
                raise NativeTransportError("native_touch_events_invalid",
                                           "native touch sequence is malformed")
            previous = sequence
            copied.append(dict(record))
        batch = {"newest_sequence": newest, "lost": lost,
                 "records": tuple(copied)}
        for key in ("display_rotation", "display_width", "display_height",
                    "display_geometry_generation"):
            if key in result:
                batch[key] = result[key]
        return batch
