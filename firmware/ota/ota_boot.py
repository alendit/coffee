"""Stable launcher support for app-embedded, versioned Python/UI releases."""
import hashlib
import os
import struct
import sys
import ubinascii

import coffee_release


_MAGIC = b"CFREL1\x00\x00"
_HEADER_FORMAT = ">8sH32s"
_ENTRY_FORMAT = ">HI32s"
_HEADER_SIZE = struct.calcsize(_HEADER_FORMAT)
_ENTRY_SIZE = struct.calcsize(_ENTRY_FORMAT)
_CHUNK_BYTES = 2048
_MAX_FILES = 128
_MAX_PATH_BYTES = 255
_ROOT = "/flash/releases"


def _read_payload(offset, length):
    if length < 0 or length > _CHUNK_BYTES + _ENTRY_SIZE + _MAX_PATH_BYTES:
        raise ValueError("release payload read is outside bounds")
    value = coffee_release.read(offset, length)
    if len(value) != length:
        raise ValueError("release payload is truncated")
    return value


def _valid_path(raw):
    try:
        path = raw.decode("utf-8")
    except Exception:
        raise ValueError("release path is not UTF-8")
    parts = path.split("/")
    if not parts or parts[0] not in ("controller", "browser") or \
            any(part in ("", ".", "..") for part in parts) or \
            "\\" in path or "\x00" in path or len(raw) > _MAX_PATH_BYTES:
        raise ValueError("release path is not a safe relative path")
    if path.rsplit("/", 1)[-1] in (
            "coffee_secrets.py", "workspace_secrets.py", "hardware.json"):
        raise ValueError("private configuration cannot be installed as release code")
    return path


def _exists(path):
    try:
        os.stat(path)
        return True
    except OSError:
        return False


def _remove_tree(path):
    try:
        entries = os.listdir(path)
    except OSError:
        return
    for name in entries:
        child = path + "/" + name
        try:
            mode = os.stat(child)[0]
            if mode & 0x4000:
                _remove_tree(child)
                os.rmdir(child)
            else:
                os.remove(child)
        except OSError:
            raise OSError("cannot clean incomplete release directory")


def _mkdir_parents(path):
    current = ""
    for part in path.split("/"):
        if not part:
            continue
        current += "/" + part
        if not _exists(current):
            os.mkdir(current)


def _marker_matches(path, release_id):
    marker = path + "/.installed"
    try:
        with open(marker, "r") as source:
            return source.read(66) == release_id + "\n"
    except OSError:
        return False


def _read_existing_release_id():
    release_id = coffee_release.release_id()
    if not isinstance(release_id, str) or len(release_id) != 64:
        raise ValueError("native release identity is invalid")
    for char in release_id:
        if char not in "0123456789abcdef":
            raise ValueError("native release identity is invalid")
    return release_id


def install():
    release_id = _read_existing_release_id()
    final = _ROOT + "/" + release_id
    if _marker_matches(final, release_id):
        return final

    payload_size = coffee_release.size()
    if payload_size < _HEADER_SIZE:
        raise ValueError("native release payload is missing")
    header = _read_payload(0, _HEADER_SIZE)
    magic, count, expected_digest = struct.unpack(_HEADER_FORMAT, header)
    if magic != _MAGIC or count == 0 or count > _MAX_FILES or \
            ubinascii.hexlify(expected_digest).decode() != release_id:
        raise ValueError("native release payload header is invalid")

    _mkdir_parents(_ROOT)
    temporary = _ROOT + "/.install-" + release_id
    if _exists(temporary):
        _remove_tree(temporary)
        os.rmdir(temporary)
    if _exists(final):
        _remove_tree(final)
        os.rmdir(final)
    os.mkdir(temporary)

    outer_hash = hashlib.sha256()
    offset = _HEADER_SIZE
    previous_path = None
    try:
        for _ in range(count):
            prefix = _read_payload(offset, _ENTRY_SIZE)
            offset += _ENTRY_SIZE
            outer_hash.update(prefix)
            path_length, content_length, expected_file_digest = struct.unpack(
                _ENTRY_FORMAT, prefix)
            if path_length == 0 or path_length > _MAX_PATH_BYTES or \
                    content_length > payload_size - offset:
                raise ValueError("native release record length is invalid")
            raw_path = _read_payload(offset, path_length)
            offset += path_length
            outer_hash.update(raw_path)
            relative_path = _valid_path(raw_path)
            if previous_path is not None and raw_path <= previous_path:
                raise ValueError("native release paths are not unique and sorted")
            previous_path = raw_path
            destination = temporary + "/" + relative_path
            parent = destination.rsplit("/", 1)[0]
            _mkdir_parents(parent)

            file_hash = hashlib.sha256()
            remaining = content_length
            with open(destination, "wb") as output:
                while remaining:
                    length = min(remaining, _CHUNK_BYTES)
                    chunk = _read_payload(offset, length)
                    output.write(chunk)
                    file_hash.update(chunk)
                    outer_hash.update(chunk)
                    offset += length
                    remaining -= length
                output.flush()
            if file_hash.digest() != expected_file_digest:
                raise ValueError("native release file digest mismatch")

        if offset != payload_size or outer_hash.digest() != expected_digest:
            raise ValueError("native release payload digest mismatch")
        with open(temporary + "/.installed", "w") as marker:
            marker.write(release_id + "\n")
            marker.flush()
        os.rename(temporary, final)
    except BaseException:
        _remove_tree(temporary)
        try:
            os.rmdir(temporary)
        except OSError:
            pass
        raise
    return final


def run(source_name):
    if source_name not in ("boot.py", "main.py"):
        raise ValueError("stable launcher source is invalid")
    root = install()
    controller = root + "/controller"
    if controller in sys.path:
        sys.path.remove(controller)
    sys.path.insert(0, controller)
    path = controller + "/" + source_name
    with open(path, "r") as source:
        code = source.read()
    namespace = {"__name__": "__main__", "__file__": path}
    exec(compile(code, path, "exec"), namespace, namespace)
