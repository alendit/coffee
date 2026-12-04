"""Fixed LCC/Gicar metadata with all frame codecs delegated to native code."""

try:
    from .lcc_builtin_protocol import (BUILTIN_FRAME_ROWS,
                                       BUILTIN_SIGNAL_ROWS)
except ImportError:
    from lcc_builtin_protocol import (BUILTIN_FRAME_ROWS,
                                      BUILTIN_SIGNAL_ROWS)


DIRECTIONS = ("lcc_to_gicar", "gicar_to_lcc")
MAX_FRAME_BYTES = max(row[2] for row in BUILTIN_FRAME_ROWS)
MIN_HOLD_US = min(row[8] for row in BUILTIN_FRAME_ROWS)
MAX_HOLD_US = max(row[8] for row in BUILTIN_FRAME_ROWS)


def _frame_from_row(row):
    (name, direction, length, header, checksum_start, checksum_end,
     checksum_offset, checksum_mask, hold_us, editable_mask, valid_mask,
     evidence, source) = row
    return {"name": name, "direction": direction, "length": length,
            "header": header, "checksum_start": checksum_start,
            "checksum_end": checksum_end, "checksum_offset": checksum_offset,
            "checksum_mask": checksum_mask, "hold_us": hold_us,
            "editable_mask": tuple(editable_mask),
            "valid_mask": tuple(valid_mask), "evidence": evidence,
            "source": source}


def _signal_from_row(row):
    (name, frame, direction, offset, mask, shift, encoding, minimum, maximum,
     evidence, source) = row
    descriptor = {"name": name, "frame": frame, "direction": direction,
                  "offset": offset, "mask": mask, "shift": shift,
                  "encoding": encoding, "evidence": evidence,
                  "source": source}
    if minimum is not None:
        descriptor["minimum"] = minimum
    if maximum is not None:
        descriptor["maximum"] = maximum
    return descriptor


class _GeneratedDescriptorView:
    """Small read-only mapping over generated built-in rows."""

    def __init__(self, rows, convert):
        self._rows = rows
        self._convert = convert

    def __getitem__(self, name):
        for row in self._rows:
            if row[0] == name:
                return self._convert(row)
        raise KeyError(name)

    def __iter__(self):
        for row in self._rows:
            yield row[0]

    def __len__(self):
        return len(self._rows)

    def keys(self):
        return tuple(row[0] for row in self._rows)

    def items(self):
        return tuple((row[0], self._convert(row)) for row in self._rows)

    def get(self, name, default=None):
        try:
            return self[name]
        except KeyError:
            return default


FRAME_DESCRIPTORS = _GeneratedDescriptorView(BUILTIN_FRAME_ROWS,
                                             _frame_from_row)
SIGNAL_DESCRIPTORS = _GeneratedDescriptorView(BUILTIN_SIGNAL_ROWS,
                                              _signal_from_row)
_FRAME_ROWS = {row[0]: row for row in BUILTIN_FRAME_ROWS}
_SIGNAL_ROWS = {row[0]: row for row in BUILTIN_SIGNAL_ROWS}
_FRAME_NAMES = tuple(sorted(_FRAME_ROWS))
_SIGNAL_NAMES = tuple(sorted(_SIGNAL_ROWS))
_FRAME_NAME_BY_DIRECTION = {row[1]: row[0] for row in BUILTIN_FRAME_ROWS}


def _as_bytes(value):
    if isinstance(value, bytes):
        return value
    if isinstance(value, bytearray):
        return bytes(value)
    raise TypeError("frame must be bytes or bytearray")


class ProtocolRegistry:
    """Read-only built-in metadata; native bindings perform every codec step."""

    def __init__(self, native=None):
        self.native = native

    @property
    def frames(self):
        return {name: self.frame_descriptor(name) for name in self.frame_names()}

    @property
    def signals(self):
        return {name: self.signal_descriptor(name) for name in self.signal_names()}

    def frame_names(self):
        return _FRAME_NAMES

    def signal_names(self):
        return _SIGNAL_NAMES

    def has_signal(self, name):
        return name in _SIGNAL_ROWS

    def frame_descriptor(self, frame):
        if isinstance(frame, str):
            row = _FRAME_ROWS.get(frame)
            if row is None:
                raise ValueError("unknown built-in frame: %s" % frame)
            return _frame_from_row(row)
        if isinstance(frame, dict):
            name = frame.get("name")
            row = _FRAME_ROWS.get(name)
            if row is not None:
                expected = _frame_from_row(row)
                fields = ("direction", "length", "header", "checksum_start",
                          "checksum_end", "checksum_offset", "checksum_mask",
                          "hold_us")
                if all(frame.get(key) == expected[key] for key in fields) and \
                        tuple(frame.get("editable_mask", ())) == \
                        expected["editable_mask"] and \
                        tuple(frame.get("valid_mask", ())) == expected["valid_mask"]:
                    return expected
        raise ValueError("frame descriptor is not a built-in format")

    def signal_descriptor(self, name):
        row = _SIGNAL_ROWS.get(name)
        if row is None:
            raise ValueError("unknown built-in signal: %s" % name)
        value = _signal_from_row(row)
        value["frame_descriptor"] = self.frame_descriptor(value["frame"])
        return value

    def _native_method(self, name):
        method = getattr(self.native, name, None)
        if not callable(method):
            raise RuntimeError("native built-in protocol codec is unavailable")
        return method

    def encode_signal(self, name, value):
        try:
            result = self._native_method("protocol_encode_signal")(name, value)
        except (TypeError, OverflowError) as exc:
            raise ValueError(str(exc))
        if not isinstance(result, (tuple, list)) or len(result) != 3:
            raise RuntimeError("native signal encoder returned an invalid result")
        return tuple(result)

    def decode_signal(self, name, frame):
        return self._native_method("protocol_decode_signal")(
            name, _as_bytes(frame))

    def decode_signals(self, direction, frame):
        frame_name = _FRAME_NAME_BY_DIRECTION.get(direction)
        if frame_name is None:
            raise ValueError("unknown built-in frame direction")
        result = self._native_method("protocol_decode_frame")(
            frame_name, _as_bytes(frame))
        if not isinstance(result, dict):
            raise RuntimeError("native frame decoder returned an invalid result")
        return result

    def validate_frame(self, frame_descriptor, frame):
        descriptor = self.frame_descriptor(frame_descriptor)
        return bool(self._native_method("protocol_validate_frame")(
            descriptor["name"], _as_bytes(frame)))

    def repair_checksum(self, frame_descriptor, frame):
        descriptor = self.frame_descriptor(frame_descriptor)
        if not isinstance(frame, bytearray):
            raise ValueError("frame buffer must be a bytearray")
        repaired = _as_bytes(self._native_method("protocol_repair_frame")(
            descriptor["name"], frame))
        if len(repaired) != descriptor["length"]:
            raise RuntimeError("native checksum repair returned an invalid frame")
        frame[:] = repaired
        return frame

    def make_frame(self, frame_name, payload):
        descriptor = self.frame_descriptor(frame_name)
        return _as_bytes(self._native_method("protocol_make_frame")(
            descriptor["name"], _as_bytes(payload)))

    def decode_frame(self, frame_name, frame):
        descriptor = self.frame_descriptor(frame_name)
        raw = _as_bytes(frame)
        if not self.validate_frame(descriptor, raw):
            raise ValueError("frame does not match the built-in protocol")
        return {"direction": descriptor["direction"],
                "frame_name": descriptor["name"],
                "evidence": descriptor.get("evidence"), "bytes": raw}


def builtin_registry(native=None):
    """Create the fixed built-in metadata view over an optional native driver."""
    return ProtocolRegistry(native=native)


try:
    import coffee_uart as _native_driver
except ImportError:
    _native_driver = None

DEFAULT_REGISTRY = builtin_registry(_native_driver)


def frame_descriptor(name):
    return DEFAULT_REGISTRY.frame_descriptor(name)


def signal_descriptor(name):
    return DEFAULT_REGISTRY.signal_descriptor(name)


def encode_signal(name, value):
    return DEFAULT_REGISTRY.encode_signal(name, value)


def decode_signal(name, frame):
    return DEFAULT_REGISTRY.decode_signal(name, frame)


def validate_frame(frame_name, frame):
    return DEFAULT_REGISTRY.validate_frame(frame_name, frame)


def make_frame(frame_name, payload):
    return DEFAULT_REGISTRY.make_frame(frame_name, payload)


def decode_frame(frame_name, frame):
    return DEFAULT_REGISTRY.decode_frame(frame_name, frame)
