#!/usr/bin/env python3
"""Direct native USB receive and dual-slot POC control for CoreS3 OTA."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

try:
    from . import ota_usb, ota_update
except ImportError:  # direct `python3 tools/ota_usb_poc.py` invocation
    import ota_usb
    import ota_update


# Accept installed 16 KiB receivers as well as smaller advertised blocks.
BLOCK_BYTES = 16 * 1024
EVENT_PREFIX = b"COFFEE_OTA_EVENT:"


class PocCliError(ValueError):
    pass


def _json(value):
    return json.dumps(value, separators=(",", ":"), sort_keys=True)


def _event_source(mode, *, size=0, digest="", release_id="", fail=False,
                  expected_generation=0, candidate_slot=0):
    values = {
        "__MODE__": json.dumps(mode),
        "__SIZE__": str(size),
        "__DIGEST__": json.dumps(digest),
        "__RELEASE__": json.dumps(release_id),
        "__FAIL__": "True" if fail else "False",
        "__GENERATION__": str(expected_generation),
        "__SLOT__": str(candidate_slot),
    }
    source = r'''import json, time
import coffee_uart as native
PREFIX = "COFFEE_OTA_EVENT:"
MODE = __MODE__
SIZE = __SIZE__
DIGEST = __DIGEST__
RELEASE = __RELEASE__
FAIL = __FAIL__
GENERATION = __GENERATION__
SLOT = __SLOT__
def emit(kind, value):
    print(PREFIX + kind + ":" + json.dumps(value, separators=(",", ":")))
def wait_job(receipt, timeout_ms=120000):
    job_id = receipt.get("job_id") if isinstance(receipt, dict) else None
    if not isinstance(job_id, int) or job_id <= 0:
        raise OSError("native POC operation was not queued")
    started = time.ticks_ms()
    while True:
        result = native.job(job_id)
        if result.get("state") in ("completed", "failed"):
            if result.get("state") != "completed":
                raise OSError(result.get("error") or "native POC job failed")
            return result
        if time.ticks_diff(time.ticks_ms(), started) >= timeout_ms:
            raise OSError("native POC operation did not settle")
        time.sleep_ms(10)
try:
    if MODE == "status":
        emit("RESULT", native.usb_ota_poc_status())
    elif MODE == "provision":
        receipt = native.usb_ota_poc_provision(True, SIZE, DIGEST, RELEASE)
        wait_job(receipt)
        emit("RESULT", native.usb_ota_poc_status())
    elif MODE == "activate":
        status = native.usb_ota_poc_status()
        candidate = status.get("slots", [])[SLOT]
        if status.get("lookup") != "present" or \
                status.get("state") != "READY" or \
                status.get("generation") != GENERATION or \
                status.get("good_slot") == SLOT or \
                candidate.get("release_id") != RELEASE or \
                candidate.get("sha256") != DIGEST or \
                candidate.get("size") != SIZE:
            emit("REJECTED", {"message": "READY receipt changed before activation"})
        else:
            receipt = native.usb_ota_poc_activate(True)
            emit("ATTEMPT", receipt)
    elif MODE == "upload":
        import micropython, coffee_usb
        micropython.kbd_intr(-1)
        try:
            receipt = coffee_usb.ota_poc_receive(True, SIZE, DIGEST, RELEASE, FAIL)
        finally:
            micropython.kbd_intr(3)
        emit("RESULT", receipt)
except Exception as exc:
    emit("ERROR", {"type": type(exc).__name__, "message": str(exc)[:160]})
'''
    for marker, value in values.items():
        source = source.replace(marker, value)
    return source.encode("ascii")


def _open_session(port, session_factory=None):
    if session_factory is None:
        return ota_usb.RawReplSession(port).open()
    session = session_factory(port)
    if hasattr(session, "open"):
        session.open()
    return session


def _finish_best_effort(session):
    try:
        session.finish_script(timeout=10)
        return True
    except Exception:
        return False


def _control(port, source, session_factory=None, timeout=120):
    session = _open_session(port, session_factory)
    try:
        session.enter()
        session.start_script(source)
        kind, payload = session.read_event(timeout=timeout, prefix=EVENT_PREFIX)
        finished = _finish_best_effort(session)
        return kind, payload, finished
    finally:
        try:
            session.close()
        except Exception:
            pass


def http_status(url, token_file, timeout=8):
    if not url or not token_file:
        raise PocCliError("HTTP status requires both --url and --token-file")
    token = ota_update.read_token(token_file)
    request = Request(url.rstrip("/") + "/v1/health",
                      headers={"Authorization": "Bearer " + token})
    try:
        with urlopen(request, timeout=timeout) as response:
            payload = response.read(16 * 1024 + 1)
    except (HTTPError, URLError, TimeoutError, OSError) as exc:
        raise PocCliError("workspace HTTP health failed: %s" %
                          type(exc).__name__) from exc
    if len(payload) > 16 * 1024:
        raise PocCliError("workspace health exceeded the bounded response size")
    try:
        health = json.loads(payload.decode("utf-8"))
        result = health["usb_ota_poc"]
    except Exception as exc:
        raise PocCliError("workspace health has no USB OTA POC status") from exc
    if not isinstance(result, dict):
        raise PocCliError("workspace USB OTA POC status is invalid")
    return result


def status(port=None, session_factory=None, state_dir=None,
           state_url=None, token_file=None):
    if state_url is not None or token_file is not None:
        result = http_status(state_url, token_file)
        finished = True
    else:
        if port is None:
            raise PocCliError("--port is required for raw-REPL status")
        kind, result, finished = _control(
            port, _event_source("status"), session_factory, timeout=30)
        if kind != "RESULT" or not isinstance(result, dict) or not finished:
            raise PocCliError("device returned an invalid POC status")
    if port is not None and finished:
        _reconcile_attempts(port, result, state_dir)
    return result


def _port_key(port):
    return hashlib.sha256(str(port).encode("utf-8")).hexdigest()[:20]


def _attempt_directory(state_dir=None):
    root = Path(state_dir) if state_dir is not None else \
        Path.home() / ".coffee-usb-ota-poc"
    return root / "activation-attempts"


def _attempt_files(port, state_dir=None):
    directory = _attempt_directory(state_dir)
    return sorted(directory.glob(_port_key(port) + "-*.json")) if directory.exists() else []


def _reconcile_attempts(port, current, state_dir=None):
    if current.get("lookup") != "present" or current.get("state") != "GOOD":
        return
    for path in _attempt_files(port, state_dir):
        try:
            attempt = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            continue
        if current.get("generation", 0) > attempt.get("generation", 0):
            path.unlink(missing_ok=True)


def _require_machine_off(machine_off):
    if not machine_off:
        raise PocCliError("--machine-off is required for native USB POC operations")


def provision(port, bundle, machine_off=False, state_dir=None,
              session_factory=None):
    _require_machine_off(machine_off)
    _, image, entry, release_id = ota_update.load_bundle(bundle)
    current = status(port, session_factory, state_dir)
    if current.get("lookup") == "present":
        good_slot = current.get("good_slot")
        slots = current.get("slots", [])
        good = slots[good_slot] if isinstance(good_slot, int) and \
            0 <= good_slot < len(slots) else {}
        if good.get("size") == entry["bytes"] and \
                good.get("sha256") == entry["sha256"] and \
                good.get("release_id") == release_id:
            return {"provisioned": False, "idempotent": True, "status": current}
        raise PocCliError("USB OTA POC is already provisioned with another good image")
    if current.get("lookup") != "absent":
        raise PocCliError("USB OTA POC record is corrupt or unavailable")
    if _attempt_files(port, state_dir):
        raise PocCliError("activation attempt is unresolved; reconcile before provisioning")
    kind, result, _ = _control(port, _event_source("provision",
        size=entry["bytes"], digest=entry["sha256"], release_id=release_id),
        session_factory, timeout=150)
    if kind != "RESULT":
        raise PocCliError(result.get("message", "device rejected provision"))
    if kind != "RESULT" or result.get("lookup") != "present" or \
            result.get("state") != "GOOD":
        raise PocCliError("device did not confirm one-time POC provision")
    return {"provisioned": True, "idempotent": False, "status": result}


def upload(port, bundle, machine_off=False, fail_startup=False,
           state_dir=None, session_factory=None):
    _require_machine_off(machine_off)
    _, image, entry, release_id = ota_update.load_bundle(bundle)
    if _attempt_files(port, state_dir):
        raise PocCliError("activation attempt is unresolved; reconcile before upload")
    initial = status(port, session_factory, state_dir)
    if initial.get("lookup") != "present" or \
            initial.get("state") not in ("GOOD", "READY"):
        raise PocCliError("USB OTA POC must be provisioned and have no pending boot")

    session = _open_session(port, session_factory)
    started = time.monotonic()
    try:
        session.enter()
        session.start_script(_event_source("upload", size=entry["bytes"],
            digest=entry["sha256"], release_id=release_id,
            fail=fail_startup))
        kind, ready = session.read_event(timeout=30, prefix=EVENT_PREFIX)
        block_bytes = ready.get("block_bytes")
        if kind != "READY" or ready.get("size") != entry["bytes"] or \
                isinstance(block_bytes, bool) or \
                not isinstance(block_bytes, int) or \
                not 1 <= block_bytes <= BLOCK_BYTES or \
                ready.get("target_slot") != (initial.get("good_slot") ^ 1):
            _finish_best_effort(session)
            raise PocCliError("native receiver returned an invalid READY receipt")
        offset = 0
        transfer_started = time.monotonic()
        with Path(image).open("rb") as source:
            while offset < entry["bytes"]:
                block = source.read(min(block_bytes, entry["bytes"] - offset))
                if not block:
                    raise PocCliError("local image ended before manifest size")
                session.write_binary(block)
                kind, ack = session.read_event(timeout=60, prefix=EVENT_PREFIX)
                expected = offset + len(block)
                if kind != "ACK" or ack.get("received") != expected:
                    raise PocCliError(
                        "native block acknowledgement is uncertain; inspect status")
                offset = expected
        transfer_seconds = max(time.monotonic() - transfer_started, 0.001)
        kind, result = session.read_event(timeout=120, prefix=EVENT_PREFIX)
        if kind != "RESULT" or result.get("state") != "READY" or \
                result.get("size") != entry["bytes"] or \
                result.get("sha256") != entry["sha256"] or \
                result.get("release_id") != release_id or \
                result.get("target_slot") != ready.get("target_slot") or \
                result.get("generation", 0) <= ready.get("generation", 0):
            raise PocCliError("native receive did not commit the expected READY identity")
        finished = _finish_best_effort(session)
        if not finished:
            raise PocCliError("raw REPL completion is uncertain; inspect POC status")
        return {
            "status": result,
            "bytes_transferred": offset,
            "block_bytes": block_bytes,
            "transfer_seconds": transfer_seconds,
            "elapsed_seconds": max(time.monotonic() - started, 0.001),
            "native_write_us": result.get("write_total_us"),
            "native_sync_us": result.get("sync_us"),
            "fail_startup": bool(fail_startup),
        }
    except Exception:
        # Do not reset or replay. The receiver's bounded native read timeout
        # aborts partial data and leaves the durable record GOOD.
        raise
    finally:
        try:
            session.close()
        except Exception:
            pass


def activate(port, machine_off=False, expected_release_id=None,
             state_dir=None, session_factory=None):
    _require_machine_off(machine_off)
    if _attempt_files(port, state_dir):
        raise PocCliError("activation was already attempted; query status, never resend")
    current = status(port, session_factory, state_dir)
    if current.get("lookup") != "present" or current.get("state") != "READY":
        raise PocCliError("only a READY POC image can be activated")
    good_slot = current.get("good_slot")
    slots = current.get("slots", [])
    if not isinstance(good_slot, int) or len(slots) != 2:
        raise PocCliError("device returned invalid slot receipt")
    candidate_slot = good_slot ^ 1
    candidate = slots[candidate_slot]
    if expected_release_id is not None and \
            candidate.get("release_id") != expected_release_id:
        raise PocCliError("READY candidate differs from requested release")
    directory = _attempt_directory(state_dir)
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(directory, 0o700)
    intent = {
        "port_key": _port_key(port), "generation": current["generation"],
        "good_slot": good_slot, "candidate_slot": candidate_slot,
        "size": candidate["size"], "sha256": candidate["sha256"],
        "release_id": candidate["release_id"],
    }
    fingerprint = hashlib.sha256(_json(intent).encode("utf-8")).hexdigest()[:20]
    attempt = directory / (_port_key(port) + "-" + fingerprint + ".json")
    try:
        fd = os.open(str(attempt), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    except FileExistsError as exc:
        raise PocCliError("this activation was already attempted; query status") from exc
    with os.fdopen(fd, "w") as output:
        output.write(_json(intent) + "\n")

    try:
        kind, receipt, finished = _control(port, _event_source("activate",
            size=candidate["size"], digest=candidate["sha256"],
            release_id=candidate["release_id"],
            expected_generation=current["generation"], candidate_slot=candidate_slot),
            session_factory, timeout=10)
    except Exception as exc:
        # The intent was persisted before entering REPL. A lost response may
        # follow native acceptance; preserve it and never replay here.
        return {"state": "unknown", "activation_outcome": "unknown",
                "error_type": type(exc).__name__, "intent": intent}
    if kind == "REJECTED":
        attempt.unlink(missing_ok=True)
        raise PocCliError(receipt.get("message", "activation rejected before queue"))
    if kind not in ("ATTEMPT", "ERROR") or not finished:
        return {"state": "unknown", "activation_outcome": "unknown",
                "receipt": receipt, "intent": intent}
    if kind == "ERROR":
        return {"state": "unknown", "activation_outcome": "unknown",
                "receipt": receipt, "intent": intent}
    return {"state": "queued", "activation_outcome": "unknown",
            "receipt": receipt, "intent": intent}


def update(port, bundle, machine_off=False, fail_startup=False,
           state_dir=None, session_factory=None):
    result = upload(port, bundle, machine_off=machine_off,
                    fail_startup=fail_startup, state_dir=state_dir,
                    session_factory=session_factory)
    activation = activate(port, machine_off=machine_off,
        expected_release_id=result["status"].get("release_id"),
        state_dir=state_dir, session_factory=session_factory)
    return {"upload": result, "activation": activation}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("provision", "upload", "update"):
        command = sub.add_parser(name)
        command.add_argument("bundle")
        command.add_argument("--port", required=True)
        command.add_argument("--machine-off", action="store_true")
        command.add_argument("--state-dir")
        if name != "provision":
            command.add_argument("--fail-startup", action="store_true")
    command = sub.add_parser("status")
    command.description = (
        "Prefer --url/--token-file while a candidate is booting; raw USB REPL "
        "status can interrupt its health window.")
    command.add_argument("--port")
    command.add_argument("--url")
    command.add_argument("--token-file")
    command.add_argument("--state-dir")
    command = sub.add_parser("activate")
    command.add_argument("--port", required=True)
    command.add_argument("--machine-off", action="store_true")
    command.add_argument("--release-id")
    command.add_argument("--state-dir")
    arguments = parser.parse_args(argv)
    try:
        if arguments.command == "status":
            result = status(arguments.port, state_dir=arguments.state_dir,
                state_url=arguments.url, token_file=arguments.token_file)
        elif arguments.command == "provision":
            result = provision(arguments.port, arguments.bundle,
                               machine_off=arguments.machine_off,
                               state_dir=arguments.state_dir)
        elif arguments.command == "upload":
            result = upload(arguments.port, arguments.bundle,
                            machine_off=arguments.machine_off,
                            fail_startup=arguments.fail_startup,
                            state_dir=arguments.state_dir)
        elif arguments.command == "activate":
            result = activate(arguments.port,
                machine_off=arguments.machine_off,
                expected_release_id=arguments.release_id,
                state_dir=arguments.state_dir)
        else:
            result = update(arguments.port, arguments.bundle,
                machine_off=arguments.machine_off,
                fail_startup=arguments.fail_startup,
                state_dir=arguments.state_dir)
    except (PocCliError, ota_usb.OtaUsbError, ota_update.OtaCliError) as exc:
        print("USB OTA POC failed: %s" % str(exc)[:200], file=sys.stderr)
        return 2
    print(_json(result))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
