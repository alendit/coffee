#!/usr/bin/env python3
"""Stage a custom SD brew algorithm over USB; reboot with image control.

Hotload it explicitly through the running management service after startup.
"""
import argparse
import hashlib
import json
from pathlib import Path

from tools.ota_usb import OtaUsbError, RawReplSession


BREW_EVENT_PREFIX = b"COFFEE_BREW_EVENT:"
MAX_ALGORITHM_BYTES = 256 * 1024
TRANSFER_CHUNK_BYTES = 2048


def validate_asset(path):
    path = Path(path)
    raw = path.read_bytes()
    if len(raw) < 52 or len(raw) > MAX_ALGORITHM_BYTES or \
            raw[:7] != b"\x7fELF\x01\x01\x01":
        raise OtaUsbError("algorithm must be a bounded ELF32 little-endian file")
    if int.from_bytes(raw[16:18], "little") != 3 or \
            int.from_bytes(raw[18:20], "little") != 94:
        raise OtaUsbError("algorithm must be an Xtensa shared object")
    return path, raw, hashlib.sha256(raw).hexdigest()


def remote_source(size, digest):
    return ("import json, sys, micropython, coffee_uart as native\n"
        "SIZE=%d\nDIGEST=%r\n" % (size, digest) + r'''
def emit(kind, value):
    print("COFFEE_BREW_EVENT:" + kind + ":" + json.dumps(value))

def read_exact(length):
    value = bytearray()
    while len(value) < length:
        part = sys.stdin.buffer.read(length - len(value))
        if not part:
            raise OSError("USB input ended before the announced size")
        value.extend(part)
    return bytes(value)

def settle_receiver(token, writer):
    writer_idle = False
    management_idle = False
    reservation_released = False
    try:
        if writer and token is not None:
            try:
                native.brew_asset_abort(token)
            except Exception:
                pass
        prepared = native.brew_asset_prepare()
        writer_idle = prepared.get("state") in ("present", "missing")
        status = native.brew_status()
        if writer_idle and status.get("update_reserved") is True:
            active_token = status.get("update_token")
            if type(active_token) is int and active_token > 0:
                try:
                    ended = native.brew_update_end(active_token)
                    if ended.get("command_result") == 0:
                        status = native.brew_status()
                except Exception:
                    pass
        management_idle = status.get("management_busy") is not True
        reservation_released = status.get("update_reserved") is not True and \
            management_idle
    except Exception:
        pass
    return {"writer_idle": writer_idle,
            "management_idle": management_idle,
            "reservation_released": reservation_released,
            "receiver_settled": writer_idle and management_idle and
                reservation_released}

token = None
writer = False
interrupts_disabled = False
try:
    prior = native.brew_status()
    resuming = False
    if prior.get("update_reserved"):
        if prior.get("management_busy"):
            raise OSError("native update command has not completed")
        prepared = native.brew_asset_prepare()
        if prepared.get("state") == "busy":
            raise OSError("another native asset writer is active")
        status = prior
        resuming = True
    else:
        status = native.brew_update_begin(5000)
    if (not resuming and status.get("command_result") != 0) or \
            not status.get("update_reserved") or \
            status.get("loaded") or status.get("armed"):
        raise OSError("native update reservation was not acknowledged")
    token = status.get("update_token")
    if not isinstance(token, int) or token <= 0:
        raise OSError("native update token is invalid")
    native.brew_asset_begin(token, SIZE, DIGEST)
    writer = True
    micropython.kbd_intr(-1)
    interrupts_disabled = True
    emit("READY", {"token": token, "size": SIZE})
    offset = 0
    while offset < SIZE:
        length = min(2048, SIZE - offset)
        chunk = read_exact(length)
        offset = native.brew_asset_write(token, offset, chunk)
    native.brew_asset_commit(token)
    writer = False
    ended = native.brew_update_end(token)
    if ended.get("command_result") != 0:
        raise OSError("native update reservation is still active")
    emit("RESULT", {"staged": True, "sha256": DIGEST})
except Exception as exc:
    settled = settle_receiver(token, writer)
    emit("ERROR", {"type": type(exc).__name__, "message": str(exc)[:160],
                    "writer_idle": settled["writer_idle"],
                    "management_idle": settled["management_idle"],
                    "reservation_released": settled["reservation_released"],
                    "receiver_settled": settled["receiver_settled"]})
finally:
    if interrupts_disabled:
        try:
            micropython.kbd_intr(3)
        except Exception:
            pass
''')


def cleanup_source():
    return r'''import json, coffee_uart as native
def cleanup():
    writer_idle = False
    management_idle = False
    reservation_released = False
    try:
        status = native.brew_status()
        token = status.get("update_token")
        if status.get("update_reserved") is True and type(token) is int and token > 0:
            try:
                native.brew_asset_abort(token)
            except Exception:
                pass
        prepared = native.brew_asset_prepare()
        writer_idle = prepared.get("state") in ("present", "missing")
        status = native.brew_status()
        token = status.get("update_token")
        if writer_idle and status.get("update_reserved") is True and \
                type(token) is int and token > 0:
            try:
                ended = native.brew_update_end(token)
                if ended.get("command_result") == 0:
                    status = native.brew_status()
            except Exception:
                pass
        management_idle = status.get("management_busy") is not True
        reservation_released = status.get("update_reserved") is not True and \
            management_idle
    except Exception:
        pass
    print("COFFEE_BREW_EVENT:CLEANUP:" + json.dumps({
        "writer_idle": writer_idle,
        "management_idle": management_idle,
        "reservation_released": reservation_released,
        "receiver_settled": writer_idle and management_idle and
            reservation_released}))
cleanup()
'''


def cleanup_acknowledged(output):
    marker = (BREW_EVENT_PREFIX + b"CLEANUP:")
    for line in output.splitlines():
        if not line.startswith(marker):
            continue
        try:
            payload = json.loads(line[len(marker):].decode("utf-8"))
        except (ValueError, UnicodeError):
            return False
        return payload.get("writer_idle") is True and \
            payload.get("management_idle") is True and \
            payload.get("reservation_released") is True and \
            payload.get("receiver_settled") is True
    return False


def update(port, asset_path, session_factory=None, timeout=90):
    path, data, digest = validate_asset(asset_path)
    session = (RawReplSession(port).open() if session_factory is None else
               session_factory(port))
    token = None
    receiver_settled = False
    restart_attempted = False
    binary_bytes_sent = 0
    try:
        session.enter()
        session.start_script(remote_source(len(data), digest))
        kind, payload = session.read_event(timeout=timeout,
                                           prefix=BREW_EVENT_PREFIX)
        if kind == "ERROR":
            session.read_script_result(timeout=30)
            receiver_settled = payload.get("receiver_settled") is True
            raise OtaUsbError("device rejected algorithm update: %s" %
                              payload.get("message", "unknown error"))
        if kind != "READY" or payload.get("size") != len(data) or \
                not isinstance(payload.get("token"), int):
            raise OtaUsbError("device returned invalid algorithm transfer parameters")
        token = payload["token"]
        offset = 0
        while offset < len(data):
            chunk = data[offset:offset + TRANSFER_CHUNK_BYTES]
            session.write_binary(chunk)
            offset += len(chunk)
            binary_bytes_sent += len(chunk)
        kind, payload = session.read_event(timeout=timeout,
                                           prefix=BREW_EVENT_PREFIX)
        session.read_script_result(timeout=30)
        if kind != "RESULT" or payload.get("staged") is not True or \
                payload.get("sha256") != digest:
            if kind == "ERROR":
                receiver_settled = payload.get("receiver_settled") is True
                if receiver_settled and binary_bytes_sent:
                    # The host sent the whole file before seeing this ERROR.
                    # Re-enter raw REPL to discard any unread binary tail before
                    # the restart command is admitted.
                    receiver_settled = False
                    try:
                        session.enter()
                    except Exception:
                        pass
                    else:
                        receiver_settled = True
                raise OtaUsbError("device rejected algorithm update: %s" %
                                  payload.get("message", "unknown error"))
            raise OtaUsbError("algorithm transfer ended without a verified staging acknowledgement")
        receiver_settled = True
        restart_attempted = True
        try:
            session.restart_application()
        except Exception as restart_error:
            raise OtaUsbError("algorithm staged, but application restart failed: %s" %
                              type(restart_error).__name__) from restart_error
        return {"state": "staged", "path": str(path), "bytes": len(data),
                "sha256": digest,
                "application_restart_requested": True}
    except Exception as primary_error:
        cleanup_note = None
        if not receiver_settled:
            try:
                session.enter()
                session.start_script(cleanup_source())
                cleanup_output = session.read_script_result(timeout=20)
                receiver_settled = cleanup_acknowledged(cleanup_output)
                if not receiver_settled:
                    cleanup_note = "receiver cleanup ambiguous; application left in raw REPL"
            except Exception as cleanup_error:
                cleanup_note = "receiver cleanup ambiguous (%s: %s); application left in raw REPL" % \
                    (type(cleanup_error).__name__, str(cleanup_error)[:120])
        if receiver_settled and not restart_attempted:
            restart_attempted = True
            try:
                session.restart_application()
            except Exception as restart_error:
                cleanup_note = "receiver settled, but application restart failed (%s)" % \
                    type(restart_error).__name__
        if cleanup_note:
            raise OtaUsbError("%s; %s" % (primary_error, cleanup_note)) from primary_error
        raise
    finally:
        session.close()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="explicit CoreS3 USB serial port")
    parser.add_argument("algorithm", help="Xtensa ELF algorithm asset")
    args = parser.parse_args(argv)
    result = update(args.port, args.algorithm)
    print("Staged %s (%d bytes, sha256 %s); reboot uses image, hotload explicitly" %
          (result["path"], result["bytes"], result["sha256"]))


if __name__ == "__main__":
    main()
