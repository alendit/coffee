#!/usr/bin/env python3
"""Generate the immutable Python and native built-in packet views."""

import argparse
import json
from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SCHEMA = ROOT / "firmware/protocol_schema.json"
DEFAULT_PYTHON = ROOT / "firmware/lcc_builtin_protocol.py"
DEFAULT_NATIVE = ROOT / "firmware/native_transport/builtin_protocol.h"
DIRECTIONS = {"lcc_to_gicar": "COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR",
              "gicar_to_lcc": "COFFEE_PROTOCOL_DIRECTION_GICAR_TO_LCC"}
ENCODINGS = {"boolean": "COFFEE_BUILTIN_ENCODING_BOOLEAN",
             "unsigned": "COFFEE_BUILTIN_ENCODING_UNSIGNED",
             "signed": "COFFEE_BUILTIN_ENCODING_SIGNED"}


def _byte(value, field):
    try:
        result = int(value, 0) if isinstance(value, str) else value
    except (TypeError, ValueError):
        raise ValueError("%s must be a byte" % field)
    if isinstance(result, bool) or not isinstance(result, int) or \
            not 0 <= result <= 0xff:
        raise ValueError("%s must be a byte" % field)
    return result


def normalize_schema(schema):
    if not isinstance(schema, dict) or schema.get("schema_version") != 1:
        raise ValueError("unsupported protocol schema version")
    frames = []
    frame_names = set()
    for item in schema.get("frames", ()):
        if not isinstance(item, dict) or item.get("direction") not in DIRECTIONS:
            raise ValueError("frame direction or descriptor is invalid")
        name = item.get("name")
        if not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", name) \
                or name in frame_names:
            raise ValueError("frame name is invalid or duplicated")
        frame_names.add(name)
        length = item.get("length")
        if isinstance(length, bool) or not isinstance(length, int) or \
                not 2 <= length <= 64:
            raise ValueError("frame length is invalid")
        checksum_start = item.get("checksum_start")
        checksum_end = item.get("checksum_end")
        checksum_offset = item.get("checksum_offset")
        if any(isinstance(value, bool) or not isinstance(value, int)
               for value in (checksum_start, checksum_end, checksum_offset)) or \
                checksum_start < 0 or checksum_start > checksum_end or \
                checksum_end >= length or checksum_offset <= 0 or \
                checksum_offset >= length or \
                checksum_start <= checksum_offset <= checksum_end:
            raise ValueError("frame checksum range is invalid")
        header = _byte(item.get("header"), name + ".header")
        checksum_mask = _byte(item.get("checksum_mask"),
                              name + ".checksum_mask")
        if header == 0 or checksum_mask == 0:
            raise ValueError("frame header and checksum mask must be nonzero")
        editable = tuple(_byte(value, name + ".editable_mask")
                         for value in item.get("editable_mask", ()))
        valid = tuple(_byte(value, name + ".valid_mask")
                      for value in item.get("valid_mask", ()))
        if len(editable) != length or len(valid) != length or \
                editable[0] != 0 or editable[checksum_offset] != 0 or \
                header & (0xff ^ valid[0]) or \
                checksum_mask & (0xff ^ valid[checksum_offset]):
            raise ValueError("frame masks do not match its length and fields")
        if any(mask & (0xff ^ valid[index])
               for index, mask in enumerate(editable)):
            raise ValueError("editable frame bits exceed valid bits")
        hold_us = item.get("hold_us")
        if isinstance(hold_us, bool) or not isinstance(hold_us, int) or \
                not 1000 <= hold_us <= 250000:
            raise ValueError("frame hold duration is invalid")
        frames.append((name, item["direction"], length, header,
                       checksum_start, checksum_end, checksum_offset,
                       checksum_mask, hold_us, editable, valid,
                       item.get("evidence", "unverified"),
                       item.get("source", "")))
    if not frames:
        raise ValueError("protocol schema has no frames")

    frame_by_name = {row[0]: row for row in frames}
    signals = []
    signal_names = set()
    for item in schema.get("signals", ()):
        if not isinstance(item, dict):
            raise ValueError("signal descriptor is invalid")
        name = item.get("name")
        frame_name = item.get("frame")
        if not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", name) \
                or name in signal_names:
            raise ValueError("signal name is invalid or duplicated")
        signal_names.add(name)
        frame = frame_by_name.get(frame_name)
        offset = item.get("offset")
        shift = item.get("shift", 0)
        mask = _byte(item.get("mask"), name + ".mask")
        encoding = item.get("encoding")
        if frame is None or item.get("direction") != frame[1] or \
                isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset < frame[2] or \
                isinstance(shift, bool) or not isinstance(shift, int) or \
                not 0 <= shift <= 7 or mask == 0 or \
                mask & (0xff ^ frame[9][offset]) or encoding not in ENCODINGS:
            raise ValueError("signal direction, field, or encoding is invalid")
        if encoding == "boolean" and (mask >> shift) != 1:
            raise ValueError("boolean signal must describe one bit")
        minimum = item.get("minimum")
        maximum = item.get("maximum")
        if encoding in ("unsigned", "signed"):
            field_mask = mask >> shift
            if field_mask == 0 or field_mask & (field_mask + 1) or \
                    isinstance(minimum, bool) or not isinstance(minimum, int) or \
                    isinstance(maximum, bool) or not isinstance(maximum, int) or \
                    minimum > maximum:
                raise ValueError("numeric signal bounds or mask are invalid")
            width = field_mask.bit_length()
            if encoding == "unsigned" and (minimum < 0 or maximum > field_mask):
                raise ValueError("unsigned signal bounds exceed its field")
            if encoding == "signed" and (minimum < -(1 << (width - 1)) or
                                           maximum > (1 << (width - 1)) - 1):
                raise ValueError("signed signal bounds exceed its field")
        signals.append((name, frame_name, item["direction"], offset, mask,
                        shift, encoding, minimum, maximum,
                        item.get("evidence", "unverified"),
                        item.get("source", "")))
    if not signals:
        raise ValueError("protocol schema has no signals")
    return frames, signals


def _render_python(frames, signals):
    lines = ['"""Generated from protocol_schema.json; do not edit by hand."""',
             "PROTOCOL_SCHEMA_VERSION = 1", "", "BUILTIN_FRAME_ROWS = ("]
    lines.extend("    %r," % (row,) for row in frames)
    lines.extend((")", "", "BUILTIN_SIGNAL_ROWS = ("))
    lines.extend("    %r," % (row,) for row in signals)
    lines.extend((")", ""))
    return "\n".join(lines)


def _enum_name(name):
    return re.sub(r"[^A-Z0-9]+", "_", name.upper())


def _byte_array(values, width):
    return "{ " + ", ".join("0x%02x" % value for value in values) + \
        (", " if len(values) < width else "") + \
        ", ".join("0x00" for _ in range(width - len(values))) + " }"


def _render_native(frames, signals):
    max_length = max(row[2] for row in frames)
    out = [
        "/* Generated from ../protocol_schema.json; do not edit by hand. */",
        "#ifndef COFFEE_BUILTIN_PROTOCOL_H",
        "#define COFFEE_BUILTIN_PROTOCOL_H",
        "",
        '#include "protocol_frame.h"',
        "#include <string.h>",
        "",
        "#define COFFEE_BUILTIN_MAX_FRAME_BYTES %dU" % max_length,
        "#define COFFEE_BUILTIN_FRAME_COUNT %dU" % len(frames),
        "#define COFFEE_BUILTIN_SIGNAL_COUNT %dU" % len(signals),
    ]
    for row in frames:
        enum = _enum_name(row[0])
        out.append("#define COFFEE_BUILTIN_FRAME_%s_LENGTH %dU" %
                   (enum, row[2]))
        out.append("#define COFFEE_BUILTIN_FRAME_%s_HEADER 0x%02xU" %
                   (enum, row[3]))
    out.extend(("", "typedef enum {"))
    for index, row in enumerate(frames):
        out.append("    COFFEE_BUILTIN_FRAME_%s = %d," %
                   (_enum_name(row[0]), index))
    out.append("    COFFEE_BUILTIN_FRAME_ID_COUNT = %d" % len(frames))
    out.extend(("} coffee_builtin_frame_id_t;", "", "typedef enum {"))
    for index, row in enumerate(signals):
        out.append("    COFFEE_BUILTIN_SIGNAL_%s = %d," %
                   (_enum_name(row[0]), index))
    out.append("    COFFEE_BUILTIN_SIGNAL_ID_COUNT = %d" % len(signals))
    out.extend(("} coffee_builtin_signal_id_t;", "",
                "typedef enum {"))
    for key, enum in DIRECTIONS.items():
        out.append("    %s = %d," % (enum, list(DIRECTIONS).index(key)))
    out.append("} coffee_protocol_direction_t;")
    out.extend(("", "typedef enum {"))
    for key, enum in ENCODINGS.items():
        out.append("    %s = %d," % (enum, list(ENCODINGS).index(key)))
    out.append("} coffee_builtin_encoding_t;")
    out.extend(("",
                "typedef struct {",
                "    const char *name;",
                "    uint8_t direction;",
                "    uint8_t length;",
                "    uint8_t header;",
                "    uint8_t checksum_start;",
                "    uint8_t checksum_end;",
                "    uint8_t checksum_offset;",
                "    uint8_t checksum_mask;",
                "    uint32_t hold_us;",
                "    const uint8_t *editable_mask;",
                "    const uint8_t *valid_mask;",
                "} coffee_builtin_frame_descriptor_t;",
                "",
                "typedef struct {",
                "    const char *name;",
                "    coffee_builtin_frame_id_t frame;",
                "    uint8_t direction;",
                "    uint8_t offset;",
                "    uint8_t mask;",
                "    uint8_t shift;",
                "    coffee_builtin_encoding_t encoding;",
                "    int32_t minimum;",
                "    int32_t maximum;",
                "} coffee_builtin_signal_descriptor_t;",
                ""))
    out.append("static const uint8_t coffee_builtin_editable_masks["
               "COFFEE_BUILTIN_FRAME_COUNT][COFFEE_BUILTIN_MAX_FRAME_BYTES] = {")
    for row in frames:
        out.append("    %s," % _byte_array(row[9], max_length))
    out.extend(("};", "", "static const uint8_t coffee_builtin_valid_masks["
                "COFFEE_BUILTIN_FRAME_COUNT][COFFEE_BUILTIN_MAX_FRAME_BYTES] = {"))
    for row in frames:
        out.append("    %s," % _byte_array(row[10], max_length))
    out.extend(("};", "", "static const coffee_builtin_frame_descriptor_t "
                "coffee_builtin_frames[COFFEE_BUILTIN_FRAME_COUNT] = {"))
    for index, row in enumerate(frames):
        out.append("    { \"%s\", %s, %dU, 0x%02xU, %dU, %dU, %dU, "
                   "0x%02xU, %dU, coffee_builtin_editable_masks[%d], "
                   "coffee_builtin_valid_masks[%d] }," % (
                       row[0], DIRECTIONS[row[1]], row[2], row[3], row[4],
                       row[5], row[6], row[7], row[8], index, index))
    out.extend(("};", "", "static const coffee_builtin_signal_descriptor_t "
                "coffee_builtin_signals[COFFEE_BUILTIN_SIGNAL_COUNT] = {"))
    frame_ids = {row[0]: "COFFEE_BUILTIN_FRAME_%s" % _enum_name(row[0])
                 for row in frames}
    for row in signals:
        minimum = 0 if row[7] is None else row[7]
        maximum = (1 if row[6] == "boolean" else 0) \
            if row[8] is None else row[8]
        out.append("    { \"%s\", %s, %s, %dU, 0x%02xU, %dU, %s, %d, %d }," %
                   (row[0], frame_ids[row[1]], DIRECTIONS[row[2]], row[3],
                    row[4], row[5], ENCODINGS[row[6]],
                    minimum, maximum))
    out.extend(("};", "", "static const coffee_builtin_signal_id_t "
                "coffee_builtin_signal_order[COFFEE_BUILTIN_SIGNAL_COUNT] = {"))
    for row in sorted(signals, key=lambda item: item[0]):
        out.append("    COFFEE_BUILTIN_SIGNAL_%s," % _enum_name(row[0]))
    out.extend(("};", "",
                "static inline const coffee_builtin_frame_descriptor_t *",
                "coffee_builtin_frame_descriptor(coffee_builtin_frame_id_t id) {",
                "    if ((unsigned)id >= COFFEE_BUILTIN_FRAME_COUNT) return NULL;",
                "    return &coffee_builtin_frames[(unsigned)id];",
                "}",
                "",
                "static inline coffee_builtin_frame_id_t",
                "coffee_builtin_frame_id_for_name(const char *name, size_t length) {",
                "    if (name == NULL) return COFFEE_BUILTIN_FRAME_ID_COUNT;",
                "    for (unsigned i = 0; i < COFFEE_BUILTIN_FRAME_COUNT; ++i) {",
                "        const char *candidate = coffee_builtin_frames[i].name;",
                "        if (strlen(candidate) == length &&",
                "            memcmp(candidate, name, length) == 0)",
                "            return (coffee_builtin_frame_id_t)i;",
                "    }",
                "    return COFFEE_BUILTIN_FRAME_ID_COUNT;",
                "}",
                "",
                "static inline const coffee_builtin_signal_descriptor_t *",
                "coffee_builtin_signal_descriptor(coffee_builtin_signal_id_t id) {",
                "    if ((unsigned)id >= COFFEE_BUILTIN_SIGNAL_COUNT) return NULL;",
                "    return &coffee_builtin_signals[(unsigned)id];",
                "}",
                "",
                "static inline coffee_builtin_signal_id_t",
                "coffee_builtin_signal_id_for_name(const char *name, size_t length) {",
                "    if (name == NULL) return COFFEE_BUILTIN_SIGNAL_ID_COUNT;",
                "    for (unsigned i = 0; i < COFFEE_BUILTIN_SIGNAL_COUNT; ++i) {",
                "        const char *candidate = coffee_builtin_signals[i].name;",
                "        if (strlen(candidate) == length &&",
                "            memcmp(candidate, name, length) == 0)",
                "            return (coffee_builtin_signal_id_t)i;",
                "    }",
                "    return COFFEE_BUILTIN_SIGNAL_ID_COUNT;",
                "}",
                "",
                "static inline bool coffee_builtin_frame_validate(",
                "    coffee_builtin_frame_id_t id, const uint8_t *frame,",
                "    size_t length) {",
                "    const coffee_builtin_frame_descriptor_t *descriptor =",
                "        coffee_builtin_frame_descriptor(id);",
                "    if (descriptor == NULL) return false;",
                "    return coffee_protocol_frame_valid(frame, length,",
                "        descriptor->length, descriptor->header,",
                "        descriptor->checksum_start, descriptor->checksum_end,",
                "        descriptor->checksum_offset, descriptor->checksum_mask,",
                "        descriptor->valid_mask);",
                "}",
                "",
                "static inline int coffee_builtin_gicar_adc_value(",
                "    const uint8_t *bytes) {",
                "    if (bytes == NULL || bytes[0] > 127 || bytes[1] > 127 ||",
                "        (bytes[2] != 0 && bytes[2] != 127)) return -1;",
                "    return ((int)bytes[0] << 8) + bytes[1] +",
                "        (bytes[2] == 127 ? 128 : 0);",
                "}",
                "",
                "/* Caller must validate a complete Gicar reply before this decode. */",
                "static inline bool coffee_builtin_gicar_sensor_adc_unchecked(",
                "    const uint8_t *frame, int32_t *adc) {",
                "    if (frame == NULL || adc == NULL) return false;",
                "    int value = coffee_builtin_gicar_adc_value(frame + 8);",
                "    /* Equivalent to 1.56789 < adc < 1018.15 for integer ADCs. */",
                "    if (value <= 1 || value >= 1019) return false;",
                "    *adc = value;",
                "    return true;",
                "}",
                "",
                "static inline bool coffee_builtin_frame_repair(",
                "    coffee_builtin_frame_id_t id, uint8_t *frame, size_t length) {",
                "    const coffee_builtin_frame_descriptor_t *descriptor =",
                "        coffee_builtin_frame_descriptor(id);",
                "    if (descriptor == NULL || frame == NULL ||",
                "        length != descriptor->length) return false;",
                "    frame[descriptor->checksum_offset] = coffee_protocol_checksum(",
                "        frame, descriptor->checksum_start, descriptor->checksum_end,",
                "        descriptor->checksum_mask);",
                "    return true;",
                "}",
                "",
                "static inline bool coffee_builtin_frame_make(",
                "    coffee_builtin_frame_id_t id, const uint8_t *payload,",
                "    size_t payload_length, uint8_t *frame) {",
                "    const coffee_builtin_frame_descriptor_t *descriptor =",
                "        coffee_builtin_frame_descriptor(id);",
                "    if (descriptor == NULL || payload == NULL || frame == NULL ||",
                "        payload_length != (size_t)descriptor->length - 2U)",
                "        return false;",
                "    memset(frame, 0, descriptor->length);",
                "    frame[0] = descriptor->header;",
                "    size_t payload_offset = 0;",
                "    for (unsigned i = 1; i < descriptor->length; ++i) {",
                "        if (i == descriptor->checksum_offset) continue;",
                "        frame[i] = payload[payload_offset++];",
                "    }",
                "    return coffee_builtin_frame_repair(id, frame,",
                "               descriptor->length) &&",
                "        coffee_builtin_frame_validate(id, frame, descriptor->length);",
                "}",
                "",
                "/* Caller validates the corresponding frame before extraction. */",
                "static inline uint8_t coffee_builtin_signal_extract(",
                "    coffee_builtin_signal_id_t id, const uint8_t *frame) {",
                "    const coffee_builtin_signal_descriptor_t *descriptor =",
                "        coffee_builtin_signal_descriptor(id);",
                "    if (descriptor == NULL || frame == NULL) return 0;",
                "    return (uint8_t)((frame[descriptor->offset] & descriptor->mask) >>",
                "                     descriptor->shift);",
                "}",
                "",
                "static inline bool coffee_builtin_signal_decode_unchecked(",
                "    coffee_builtin_signal_id_t id, const uint8_t *frame,",
                "    int32_t *value) {",
                "    const coffee_builtin_signal_descriptor_t *signal =",
                "        coffee_builtin_signal_descriptor(id);",
                "    uint8_t raw;",
                "    unsigned width;",
                "    int32_t sign;",
                "    if (signal == NULL || frame == NULL || value == NULL) return false;",
                "    raw = coffee_builtin_signal_extract(id, frame);",
                "    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN) {",
                "        *value = raw != 0;",
                "    } else if (signal->encoding == COFFEE_BUILTIN_ENCODING_SIGNED) {",
                "        width = 0;",
                "        for (uint8_t bits = (uint8_t)(signal->mask >> signal->shift);",
                "             bits != 0; bits >>= 1) ++width;",
                "        sign = (int32_t)1 << (width - 1);",
                "        *value = (raw & sign) != 0 ? raw - (sign << 1) : raw;",
                "    } else {",
                "        *value = raw;",
                "    }",
                "    return *value >= signal->minimum &&",
                "        *value <= signal->maximum;",
                "}",
                "",
                "static inline bool coffee_builtin_signal_decode(",
                "    coffee_builtin_signal_id_t id, const uint8_t *frame,",
                "    size_t length, int32_t *value) {",
                "    const coffee_builtin_signal_descriptor_t *signal =",
                "        coffee_builtin_signal_descriptor(id);",
                "    return signal != NULL && value != NULL &&",
                "        coffee_builtin_frame_validate(signal->frame, frame, length) &&",
                "        coffee_builtin_signal_decode_unchecked(id, frame, value);",
                "}",
                "",
                "static inline bool coffee_builtin_frame_decode(",
                "    coffee_builtin_frame_id_t id, const uint8_t *frame,",
                "    size_t length, int32_t *values, uint32_t *signal_mask) {",
                "    if (values == NULL || signal_mask == NULL ||",
                "        !coffee_builtin_frame_validate(id, frame, length))",
                "        return false;",
                "    *signal_mask = 0;",
                "    for (unsigned i = 0; i < COFFEE_BUILTIN_SIGNAL_COUNT; ++i) {",
                "        const coffee_builtin_signal_descriptor_t *signal =",
                "            coffee_builtin_signal_descriptor(",
                "                (coffee_builtin_signal_id_t)i);",
                "        if (signal->frame != id) continue;",
                "        if (!coffee_builtin_signal_decode_unchecked(",
                "                (coffee_builtin_signal_id_t)i, frame, &values[i]))",
                "            return false;",
                "        *signal_mask |= (uint32_t)1U << i;",
                "    }",
                "    return true;",
                "}",
                "",
                "static inline bool coffee_builtin_frame_decode_with_sensor_adc(",
                "    coffee_builtin_frame_id_t id, const uint8_t *frame,",
                "    size_t length, int32_t *values, uint32_t *signal_mask,",
                "    int32_t *sensor_adc) {",
                "    if (!coffee_builtin_frame_decode(id, frame, length, values,",
                "                                     signal_mask)) return false;",
                "    if (sensor_adc != NULL) {",
                "        *sensor_adc = -1;",
                "        if (id == COFFEE_BUILTIN_FRAME_GICAR_REPLY)",
                "            (void)coffee_builtin_gicar_sensor_adc_unchecked(",
                "                frame, sensor_adc);",
                "    }",
                "    return true;",
                "}",
                "",
                "static inline bool coffee_builtin_signal_encode(",
                "    coffee_builtin_signal_id_t id, int32_t value,",
                "    uint8_t *offset, uint8_t *mask, uint8_t *encoded) {",
                "    const coffee_builtin_signal_descriptor_t *signal =",
                "        coffee_builtin_signal_descriptor(id);",
                "    if (signal == NULL || offset == NULL || mask == NULL ||",
                "        encoded == NULL || value < signal->minimum ||",
                "        value > signal->maximum) return false;",
                "    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN &&",
                "        value != 0 && value != 1) return false;",
                "    const uint8_t field_mask = (uint8_t)(signal->mask >> signal->shift);",
                "    *offset = signal->offset;",
                "    *mask = signal->mask;",
                "    if (signal->encoding == COFFEE_BUILTIN_ENCODING_BOOLEAN) {",
                "        *encoded = value == 0 ? 0 : signal->mask;",
                "    } else {",
                "        *encoded = (uint8_t)(((uint32_t)value & field_mask) <<",
                "                             signal->shift);",
                "    }",
                "    return (*encoded & (uint8_t)~signal->mask) == 0;",
                "}",
                "",
                "#endif",
                ""))
    return "\n".join(out)


def _render_rust(frames, signals):
    # The control owner indexes these two built-ins by wire direction.
    priority = {"lcc_command": 0, "gicar_reply": 1}
    frames = sorted(frames, key=lambda row: priority.get(row[0], 2))
    lines = ["// Generated from protocol_schema.json. Run tools/generate_protocol_schema.py --write.",
             "use super::{Descriptor, Signal};", "", "#[rustfmt::skip]",
             "pub const FRAMES: &[(Descriptor, &[u8])] = &["]
    for name, _, length, header, start, end, offset, mask, hold, editable, valid, *_ in frames:
        lines.extend([f"    // {name}", "    (Descriptor {",
                      f"        length: {length}, header: {header},",
                      f"        checksum_start: {start}, checksum_end: {end},",
                      f"        checksum_offset: {offset}, checksum_mask: {mask}, hold_us: {hold},",
                      f"        editable_mask: super::padded({list(editable)}),",
                      f"    }}, &{list(valid)}),"])
    lines.append("];")
    lines.extend(["", "#[rustfmt::skip]",
                  f"pub const SIGNALS: [Signal; {len(signals)}] = ["])
    for index, row in sorted(enumerate(signals), key=lambda pair: pair[1][0]):
        name, frame, _, offset, mask, shift, encoding, low, high, *_ = row
        lines.append(
            f"    Signal {{ id: {index}, direction: {priority.get(frame, 2)}, offset: {offset}, "
            f"mask: {mask}, shift: {shift}, boolean: {str(encoding == 'boolean').lower()}, "
            f"signed: {str(encoding == 'signed').lower()}, min: {low or 0}, "
            f"max: {high if high is not None else 1} }}, // {name}")
    lines.append("];")
    for name, frame, _, offset, mask, *_ in signals:
        if name == "heater_request" and frame == "lcc_command":
            lines.append(f"pub const HEATER: (usize, u8) = ({offset}, {mask});")
        elif name in {"brew_button", "steam_button", "hot_water_button",
                      "brew_path_pump", "brew_path_valve",
                      "top_brew_led", "bottom_hot_water_led"}:
            lines.append(f"pub const {name.upper()}: (usize, u8) = ({offset}, {mask});")
    return "\n".join([*lines, ""])


def render_outputs(schema):
    frames, signals = normalize_schema(schema)
    return {"python": _render_python(frames, signals),
            "native": _render_native(frames, signals), "rust": _render_rust(frames, signals)}


def _write_or_check(outputs, paths, check):
    stale = []
    for key, path in paths.items():
        expected = outputs[key]
        if check:
            if not path.is_file() or path.read_text(encoding="utf-8") != expected:
                stale.append(path)
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(expected, encoding="utf-8")
    if stale:
        for path in stale:
            print("stale generated protocol view: %s" % path, file=sys.stderr)
        return False
    return True


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA)
    parser.add_argument("--python-output", type=Path, default=DEFAULT_PYTHON)
    parser.add_argument("--native-output", type=Path, default=DEFAULT_NATIVE)
    parser.add_argument("--rust-output", type=Path, default=ROOT / "firmware/rust/control/protocol.rs")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true",
                      help="fail if a checked-in view is stale")
    mode.add_argument("--write", action="store_true",
                      help="update all generated views")
    args = parser.parse_args(argv)
    try:
        schema = json.loads(args.schema.read_text(encoding="utf-8"))
        outputs = render_outputs(schema)
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print("cannot generate built-in protocol views: %s" % exc,
              file=sys.stderr)
        return 2
    paths = {"python": args.python_output, "native": args.native_output, "rust": args.rust_output}
    if not _write_or_check(outputs, paths, args.check):
        return 1
    if not args.check:
        for path in paths.values():
            print(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
