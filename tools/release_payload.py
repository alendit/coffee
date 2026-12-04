"""Deterministic, credential-free payload embedded in each CoreS3 app image."""

import hashlib
import json
from pathlib import PurePosixPath
import struct


MAGIC = b"CFREL1\0\0"
HEADER = struct.Struct(">8sH32s")
ENTRY = struct.Struct(">HI32s")
MAX_FILES = 128
MAX_PAYLOAD_BYTES = 1280 * 1024
FORBIDDEN_NAMES = {"coffee_secrets.py", "workspace_secrets.py", "hardware.json"}


class PayloadError(ValueError):
    pass


def _path_bytes(value):
    if not isinstance(value, str) or not value or "\\" in value:
        raise PayloadError("release path is invalid")
    path = PurePosixPath(value)
    if path.is_absolute() or path.as_posix() != value or \
            any(part in ("", ".", "..") for part in path.parts) or \
            any(ord(char) < 32 for char in value):
        raise PayloadError("release path must stay relative")
    if path.parts[0] not in ("controller", "browser"):
        raise PayloadError("release path must be under controller or browser")
    if path.name in FORBIDDEN_NAMES:
        raise PayloadError("private configuration is not a release source")
    encoded = value.encode("utf-8")
    if len(encoded) > 255:
        raise PayloadError("release path is too long")
    return encoded


def build_payload(files):
    """Return (payload, content_id, manifest entries) for relative-path bytes."""
    if not isinstance(files, dict) or not files or len(files) > MAX_FILES:
        raise PayloadError("release must contain 1..%d files" % MAX_FILES)
    entries = []
    for name, content in files.items():
        path = _path_bytes(name)
        if not isinstance(content, bytes):
            raise PayloadError("release file contents must be bytes")
        entries.append((path, content))
    entries.sort(key=lambda pair: pair[0])
    if any(entries[i - 1][0] == entries[i][0]
           for i in range(1, len(entries))):
        raise PayloadError("release contains duplicate paths")

    body = bytearray()
    manifest = []
    for path, content in entries:
        digest = hashlib.sha256(content).digest()
        body.extend(ENTRY.pack(len(path), len(content), digest))
        body.extend(path)
        body.extend(content)
        manifest.append({"path": path.decode("utf-8"),
                         "bytes": len(content), "sha256": digest.hex()})
    if len(body) > MAX_PAYLOAD_BYTES:
        raise PayloadError("release payload body is %d bytes; limit is %d bytes" %
                           (len(body), MAX_PAYLOAD_BYTES))
    digest = hashlib.sha256(body).digest()
    payload = HEADER.pack(MAGIC, len(entries), digest) + bytes(body)
    return payload, digest.hex(), manifest


def parse_payload(payload):
    """Validate every record and return (content_id, {path: bytes})."""
    if not isinstance(payload, bytes) or len(payload) < HEADER.size:
        raise PayloadError("release payload header is truncated")
    if len(payload) > MAX_PAYLOAD_BYTES + HEADER.size:
        raise PayloadError("release payload body is %d bytes; limit is %d bytes" %
                           (len(payload) - HEADER.size, MAX_PAYLOAD_BYTES))
    magic, count, expected_digest = HEADER.unpack_from(payload, 0)
    if magic != MAGIC or count == 0 or count > MAX_FILES:
        raise PayloadError("release payload header is invalid")
    body = payload[HEADER.size:]
    digest = hashlib.sha256(body).digest()
    if digest != expected_digest:
        raise PayloadError("release payload identity digest mismatch")

    files = {}
    offset = 0
    previous_path = None
    for _ in range(count):
        if len(body) - offset < ENTRY.size:
            raise PayloadError("release entry header is truncated")
        path_length, content_length, expected_file_digest = (
            ENTRY.unpack_from(body, offset))
        offset += ENTRY.size
        record_length = path_length + content_length
        if path_length == 0 or len(body) - offset < record_length:
            raise PayloadError("release entry is truncated")
        path_raw = body[offset:offset + path_length]
        offset += path_length
        try:
            path = path_raw.decode("utf-8")
        except UnicodeError as exc:
            raise PayloadError("release path is not valid UTF-8") from exc
        if _path_bytes(path) != path_raw:
            raise PayloadError("release path is not canonical")
        if previous_path is not None and path_raw <= previous_path:
            raise PayloadError("release paths must be unique and sorted")
        previous_path = path_raw
        content = body[offset:offset + content_length]
        offset += content_length
        if hashlib.sha256(content).digest() != expected_file_digest:
            raise PayloadError("release file digest mismatch")
        files[path] = content
    if offset != len(body):
        raise PayloadError("release payload has trailing bytes")
    return digest.hex(), files


def render_c_source(payload, release_id):
    """Render the native payload and its read-only stream index."""
    if not isinstance(payload, bytes) or len(payload) < HEADER.size:
        raise PayloadError("release payload is truncated")
    actual_id, files = parse_payload(payload)
    if actual_id != release_id:
        raise PayloadError("release identity does not match payload")
    rows = []
    for offset in range(0, len(payload), 12):
        rows.append("    " + ", ".join(
            "0x%02x" % value for value in payload[offset:offset + 12]) + ",")
    assets = []
    offset = HEADER.size
    for path, content in files.items():
        offset += ENTRY.size + len(path.encode("utf-8"))
        assets.append("    {%s, %dU, %dU}," %
                      (json.dumps(path), offset, len(content)))
        offset += len(content)
    return (
        '#include "coffee_release_assets.h"\n\n'
        "const uint8_t coffee_release_payload[] = {\n" +
        "\n".join(rows) +
        "\n};\n"
        "const size_t coffee_release_payload_size = sizeof(coffee_release_payload);\n"
        "const coffee_release_asset_t coffee_release_assets[] = {\n" +
        "\n".join(assets) + "\n};\n"
        "const size_t coffee_release_asset_count =\n"
        "    sizeof(coffee_release_assets) / sizeof(coffee_release_assets[0]);\n"
        'const char coffee_release_payload_id[] = "' + release_id + '";\n'
        'const char coffee_release_payload_identity_marker[] = "COFFEE_RELEASE_ID:' +
        release_id + '";\n'
    )
