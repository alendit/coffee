"""Decode retained Coffee panic records or read them through MicroPython REPL."""

import argparse
import json
from pathlib import Path
import re
import struct

try:
    from .ota_usb import OtaUsbError, RawReplSession
except ImportError:  # direct script and OTA CLI diagnostic imports
    from ota_usb import OtaUsbError, RawReplSession


RTC_ADDRESS = 0x50001C00
REGION_BYTES = 1024
CONTEXT_BYTES = 256
RECORD_BYTES = 384
RECORD_COUNT = 2
CONTEXT_MAGIC = 0x43504358
RECORD_MAGIC = 0x43504E52
COMMIT_MAGIC = 0x434F4D54
SCHEMA = 1
ABORT_FLAG = 0x00000001
BOOT_TIMEOUT_FLAG = 0x00000002
BOOT_TIMEOUT_EXCEPTION = 0xFFFFFFFE
EXTENSION_MARKER = 0xA5
EXTENSION_MAGIC = 0x43504558
EXTENSION_VERSION = 1
EXTENSION_V1_BYTES = 117
EXTENSION_REGISTER_OFFSET = 13
EXTENSION_QUEUE_OFFSET = 69
EXTENSION_FLAG_REGISTERS = 0x00000001
EXTENSION_FLAG_QUEUE_COPY_FAULT = 0x00000002
EXTENSION_TIMEOUT_VERSION = 2
EXTENSION_TIMEOUT_BYTES = 26
EXTENSION_FLAG_BOOT_TIMEOUT = 0x00000004
EXTENSION_ABORT_VERSION = 3
EXTENSION_ABORT_BYTES = 129
EXTENSION_CALLERS_VERSION = 4
EXTENSION_CALLERS_BYTES = 129
EXTENSION_FLAG_CALLERS = 0x00000040
EXTENSION_FLAG_ABORT_CONTEXT = 0x00000008
EXTENSION_FLAG_ABORT_MESSAGE_TRUNCATED = 0x00000010
EXTENSION_FLAG_ABORT_LIBC_ORIGIN = 0x00000020
EXTENSION_ABORT_UPTIME_OFFSET = 69
EXTENSION_ABORT_CALLER_PC_OFFSET = 77
EXTENSION_ABORT_MESSAGE_OFFSET = 81
EXTENSION_ABORT_MESSAGE_BYTES = 48
_WORDS_PER_READ = 32
REGION_WORD_CHUNKS = (REGION_BYTES // 4 + _WORDS_PER_READ - 1) // _WORDS_PER_READ


def _text_field(data, start, capacity, required_length=None):
    field = data[start:start + capacity]
    nul = field.find(b"\x00")
    if nul < 0:
        return None, "unterminated_text"
    raw = field[:nul]
    try:
        value = raw.decode("ascii")
    except UnicodeError:
        return None, "non_ascii_text"
    if any(ord(character) < 0x20 or ord(character) > 0x7E
           for character in value):
        return None, "invalid_text"
    if required_length is not None and len(value) not in required_length:
        return None, "invalid_text_length"
    return value, None


def _checksum(data):
    value = 2166136261
    for index, byte in enumerate(data):
        if 12 <= index < 20:
            byte = 0
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def _extension(data):
    """Decode an optional panic-record extension without invalidating the base."""
    state = {"valid": False, "reason": None}
    if len(data) != RECORD_BYTES - 255:
        state["reason"] = "invalid_reserved_size"
        return state
    if data[0] != EXTENSION_MARKER:
        state["reason"] = "absent"
        return state
    magic, = struct.unpack_from("<I", data, 1)
    version, length = struct.unpack_from("<HH", data, 5)
    flags, = struct.unpack_from("<I", data, 9)
    if magic != EXTENSION_MAGIC:
        state["reason"] = "magic_mismatch"
        return state
    if version == EXTENSION_TIMEOUT_VERSION:
        if length != EXTENSION_TIMEOUT_BYTES:
            state["reason"] = "length_mismatch"
            return state
        if flags != EXTENSION_FLAG_BOOT_TIMEOUT:
            state["reason"] = "flags_mismatch"
            return state
        generation, elapsed_ms, deadline_ms = struct.unpack_from("<III", data, 13)
        candidate_slot = data[25]
        if deadline_ms == 0 or candidate_slot not in (0, 1, 255):
            state["reason"] = "boot_timeout_fields_mismatch"
            return state
        state.update({"valid": True, "version": version, "flags": flags,
                      "boot_timeout": {
                          "poc_trial_generation": generation,
                          "elapsed_ms": elapsed_ms,
                          "deadline_ms": deadline_ms,
                          "candidate_slot": None if candidate_slot == 255 else
                              candidate_slot,
                      }})
        return state
    if version == EXTENSION_CALLERS_VERSION:
        if length != EXTENSION_CALLERS_BYTES:
            state["reason"] = "length_mismatch"
            return state
        if not flags & EXTENSION_FLAG_CALLERS or flags & ~(
                EXTENSION_FLAG_CALLERS | EXTENSION_FLAG_REGISTERS):
            state["reason"] = "flags_mismatch"
            return state
        count, uptime_us = struct.unpack_from("<IQ", data, 117)
        if not 1 <= count <= 12:
            state["reason"] = "callers_count_mismatch"
            return state
        state.update({"valid": True, "version": version, "flags": flags,
                      "callers": list(struct.unpack_from(
                          "<%dI" % count, data, 69)),
                      "uptime_us": uptime_us})
        if flags & EXTENSION_FLAG_REGISTERS:
            values = struct.unpack_from("<14I", data, EXTENSION_REGISTER_OFFSET)
            state["registers"] = {
                "a%d" % (index + 2): value for index, value in enumerate(values)
            }
        return state
    if version == EXTENSION_ABORT_VERSION:
        if length != EXTENSION_ABORT_BYTES:
            state["reason"] = "length_mismatch"
            return state
        known_flags = (EXTENSION_FLAG_REGISTERS |
                       EXTENSION_FLAG_ABORT_CONTEXT |
                       EXTENSION_FLAG_ABORT_MESSAGE_TRUNCATED |
                       EXTENSION_FLAG_ABORT_LIBC_ORIGIN)
        if not flags & EXTENSION_FLAG_ABORT_CONTEXT or flags & ~known_flags:
            state["reason"] = "flags_mismatch"
            return state
        message, error = _text_field(
            data, EXTENSION_ABORT_MESSAGE_OFFSET,
            EXTENSION_ABORT_MESSAGE_BYTES)
        if error:
            state["reason"] = error
            return state
        state.update({"valid": True, "version": version, "flags": flags})
        if flags & EXTENSION_FLAG_REGISTERS:
            values = struct.unpack_from("<14I", data, EXTENSION_REGISTER_OFFSET)
            state["registers"] = {
                "a%d" % (index + 2): value for index, value in enumerate(values)
            }
        uptime_us, = struct.unpack_from(
            "<Q", data, EXTENSION_ABORT_UPTIME_OFFSET)
        caller_pc, = struct.unpack_from(
            "<I", data, EXTENSION_ABORT_CALLER_PC_OFFSET)
        state["abort_context"] = {
            "origin": "libc_abort_callsite"
                if flags & EXTENSION_FLAG_ABORT_LIBC_ORIGIN else
                "esp_system_abort_caller",
            "uptime_us": uptime_us,
            "caller_pc": caller_pc,
            "message": message,
            "message_truncated": bool(
                flags & EXTENSION_FLAG_ABORT_MESSAGE_TRUNCATED),
        }
        return state
    if version != EXTENSION_VERSION:
        state["reason"] = "unsupported_version"
        return state
    if length != EXTENSION_V1_BYTES:
        state["reason"] = "length_mismatch"
        return state
    known_flags = EXTENSION_FLAG_REGISTERS | EXTENSION_FLAG_QUEUE_COPY_FAULT
    if flags == 0 or flags & ~known_flags:
        state["reason"] = "flags_mismatch"
        return state

    state.update({"valid": True, "version": version, "flags": flags})
    if flags & EXTENSION_FLAG_REGISTERS:
        values = struct.unpack_from("<14I", data, EXTENSION_REGISTER_OFFSET)
        state["registers"] = {
            "a%d" % (index + 2): value for index, value in enumerate(values)
        }
    if flags & EXTENSION_FLAG_QUEUE_COPY_FAULT:
        values = struct.unpack_from("<12I", data, EXTENSION_QUEUE_OFFSET)
        queue = {
            "handle": values[0],
            "item_size": values[1],
            "pc_head": values[2],
            "pc_write_to": values[3],
            "item_source": values[4],
            "task_handle": values[5],
            "caller_pc": values[6],
            "queue_type": values[7],
            "length": values[8],
            "messages_waiting": values[9],
            "copy_position": values[10],
            "pc_read_from": values[11],
        }
        if queue["item_size"] == 0 or queue["item_source"] != 0:
            state.update({"valid": False, "reason": "queue_fields_mismatch"})
            state.pop("registers", None)
            return state
        state["queue_copy_fault"] = queue
    return state


def _context(data):
    magic, schema, size, generation, checksum, commit, flags = \
        struct.unpack_from("<IHHIIII", data, 0)
    state = {"valid": False, "reason": None}
    if commit != COMMIT_MAGIC:
        state["reason"] = "uncommitted"
        return state
    if magic != CONTEXT_MAGIC:
        state["reason"] = "magic_mismatch"
        return state
    if schema != SCHEMA or size != CONTEXT_BYTES:
        state["reason"] = "schema_mismatch"
        return state
    if checksum != _checksum(data):
        state["reason"] = "checksum_mismatch"
        return state
    transaction_id, error = _text_field(data, 24, 65, (0, 64))
    if error:
        state["reason"] = error
        return state
    release_id, error = _text_field(data, 89, 65, (0, 64))
    if error:
        state["reason"] = error
        return state
    runtime_id, error = _text_field(data, 154, 33)
    if error:
        state["reason"] = error
        return state
    version, error = _text_field(data, 187, 24)
    if error:
        state["reason"] = error
        return state
    state.update({"valid": True, "generation": generation, "flags": flags,
                  "transaction_id": transaction_id, "release_id": release_id,
                  "runtime_id": runtime_id, "firmware_version": version})
    return state


def _record(data, slot_index):
    (magic, schema, size, sequence, checksum, commit, flags, core, exception,
     pc, sp, a0, ps, exccause, excvaddr, address, sar,
     context_generation) = struct.unpack_from("<IHHIIIIIIIIIIIIIII", data, 0)
    state = {"slot": slot_index, "valid": False, "reason": None}
    if commit != COMMIT_MAGIC:
        state["reason"] = "uncommitted"
        return state
    if magic != RECORD_MAGIC:
        state["reason"] = "magic_mismatch"
        return state
    if schema != SCHEMA or size != RECORD_BYTES:
        state["reason"] = "schema_mismatch"
        return state
    if checksum != _checksum(data):
        state["reason"] = "checksum_mismatch"
        return state
    transaction_id, error = _text_field(data, 68, 65, (0, 64))
    if error:
        state["reason"] = error
        return state
    release_id, error = _text_field(data, 133, 65, (0, 64))
    if error:
        state["reason"] = error
        return state
    runtime_id, error = _text_field(data, 198, 33)
    if error:
        state["reason"] = error
        return state
    version, error = _text_field(data, 231, 24)
    if error:
        state["reason"] = error
        return state
    state.update({
        "valid": True, "sequence": sequence, "flags": flags,
        "abort": bool(flags & ABORT_FLAG),
        "boot_timeout": bool(flags & BOOT_TIMEOUT_FLAG), "core": core,
        "exception": exception, "pc": pc, "sp": sp, "a0": a0,
        "ps": ps, "exccause": exccause, "excvaddr": excvaddr,
        "address": address, "sar": sar,
        "context_generation": context_generation,
        "transaction_id": transaction_id, "release_id": release_id,
        "runtime_id": runtime_id, "firmware_version": version,
        "extension": _extension(data[255:]),
    })
    return state


def decode_region(raw):
    """Decode exactly one 1 KiB RTC region, retaining invalid-slot reasons."""
    raw = bytes(raw)
    if len(raw) != REGION_BYTES:
        raise ValueError("panic region must be exactly 1024 bytes")
    context = _context(raw[:CONTEXT_BYTES])
    slots = []
    for index in range(RECORD_COUNT):
        start = CONTEXT_BYTES + index * RECORD_BYTES
        slots.append(_record(raw[start:start + RECORD_BYTES], index))
    records = sorted((slot for slot in slots if slot["valid"]),
                     key=lambda slot: (slot["context_generation"],
                                       slot["sequence"]))
    return {"region_address": "0x%08x" % RTC_ADDRESS,
            "region_bytes": REGION_BYTES, "context": context,
            "records": records, "record_slots": slots}


def raw_read_script(word_offset, word_count):
    """Return bounded MicroPython code for one chunk of fixed RTC words."""
    if word_offset < 0 or word_count <= 0 or word_count > _WORDS_PER_READ or \
            word_offset + word_count > REGION_BYTES // 4:
        raise ValueError("invalid panic-region word range")
    byte_start = word_offset * 4
    byte_end = (word_offset + word_count) * 4
    return ("try:\n"
            " import coffee_uart\n"
            " if not hasattr(coffee_uart, 'panic_snapshot'): raise ImportError\n"
            " _coffee_raw = coffee_uart.panic_snapshot()\n"
            "except (ImportError, AttributeError):\n"
            " _coffee_raw = None\n"
            "if _coffee_raw is None:\n"
            " import machine\n"
            " print('CPR:%d:W:' + ''.join('%%08x' %% machine.mem32[%d + i * 4] "
            "for i in range(%d)))\n"
            "else:\n"
            " import ubinascii\n"
            " print('CPR:%d:B:' + ubinascii.hexlify(_coffee_raw[%d:%d]).decode())\n" %
            (word_offset, RTC_ADDRESS + word_offset * 4, word_count,
             word_offset, byte_start, byte_end))


def _decode_chunk(output, expected_offset, word_count):
    if isinstance(output, str):
        output = output.encode("ascii", "replace")
    match = re.search(rb"CPR:(\d+):([WB]):([0-9a-f]+)", output)
    if match is None or int(match.group(1)) != expected_offset:
        raise OtaUsbError("workspace returned an invalid panic-memory chunk")
    encoded = match.group(3)
    if match.group(2) == b"B":
        chunk = bytes.fromhex(encoded.decode("ascii"))
        if len(chunk) != word_count * 4:
            raise OtaUsbError("native panic snapshot chunk has the wrong size")
        return chunk
    if len(encoded) != word_count * 8:
        raise OtaUsbError("RTC memory chunk has the wrong size")
    result = bytearray()
    for index in range(0, len(encoded), 8):
        result.extend(struct.pack("<I", int(encoded[index:index + 8], 16)))
    return bytes(result)


def read_region_via_workspace(client, before_chunk=None, on_chunk=None):
    """Read the fixed RTC region using bounded, generic workspace executions."""
    words = bytearray()
    total_words = REGION_BYTES // 4
    for offset in range(0, total_words, _WORDS_PER_READ):
        count = min(_WORDS_PER_READ, total_words - offset)
        if before_chunk is not None:
            before_chunk()
        result = client.execute(raw_read_script(offset, count))
        if not isinstance(result, dict) or result.get("status") != "ok":
            raise OtaUsbError("workspace panic-memory execution failed")
        if result.get("output_truncated"):
            raise OtaUsbError("workspace panic-memory chunk was truncated")
        words.extend(_decode_chunk(result.get("output", ""), offset, count))
        if on_chunk is not None:
            on_chunk(offset, count)
    return bytes(words)


def read_region_via_raw_repl(port, session_factory=None):
    """Read the fixed RTC range through existing main firmware's machine.mem32."""
    if session_factory is None:
        session = RawReplSession(port).open()
    else:
        session = session_factory(port)
    words = bytearray()
    try:
        session.enter()
        total_words = REGION_BYTES // 4
        for offset in range(0, total_words, _WORDS_PER_READ):
            count = min(_WORDS_PER_READ, total_words - offset)
            session.start_script(raw_read_script(offset, count))
            output = session.read_script_result(output_limit=1024)
            words.extend(_decode_chunk(output, offset, count))
    finally:
        session.close()
    return bytes(words)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--port", help="explicit USB serial port for old-main fallback")
    source.add_argument("--input", type=Path, help="file containing an exact 1 KiB snapshot")
    args = parser.parse_args(argv)
    if args.input is not None:
        raw = args.input.read_bytes()
    else:
        raw = read_region_via_raw_repl(args.port)
    print(json.dumps(decode_region(raw), indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
