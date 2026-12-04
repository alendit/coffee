#!/usr/bin/env python3
"""Upload, inspect, activate, or update an authenticated CoreS3 OTA transaction over HTTP."""

import argparse
import ast
import errno
import hashlib
import json
import math
import os
from pathlib import Path
import secrets
import socket
import stat
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.parse import quote, urlsplit
from urllib.request import Request, urlopen

MAX_IMAGE_BYTES = 0xE00000
HTTP_BATCH_BYTES = 1024 * 1024
OBSERVATION_PROBE_TIMEOUT = 1.5
DIAGNOSTIC_PROBE_TIMEOUT = 1.0
DIAGNOSTIC_EXECUTION_TIMEOUT = 4.0


class OtaCliError(ValueError):
    def __init__(self, message, kind=None):
        self.kind = kind
        super().__init__(message)


class OtaHttpError(OtaCliError):
    def __init__(self, status):
        self.status = status
        super().__init__("controller rejected request (HTTP %d)" % status,
                         kind="http_rejection")


def _network_error_details(exc):
    pending = [exc]
    seen = set()
    candidates = []
    while pending:
        current = pending.pop(0)
        if id(current) in seen:
            continue
        seen.add(id(current))
        candidates.append(current)
        reason = getattr(current, "reason", None)
        if isinstance(reason, BaseException):
            pending.insert(0, reason)
        for chained in (getattr(current, "__cause__", None),
                        getattr(current, "__context__", None)):
            if isinstance(chained, BaseException):
                pending.append(chained)

    for current in candidates:
        code = getattr(current, "errno", None)
        if isinstance(current, socket.gaierror):
            return "dns_resolution_failed", "DNS resolution failed", code
        if isinstance(current, (TimeoutError, socket.timeout)) or \
                code == errno.ETIMEDOUT:
            return "network_timeout", "network request timed out", code
        if code == errno.ECONNREFUSED:
            return "connection_refused", "connection refused", code
        if code in (errno.ECONNRESET, errno.ECONNABORTED):
            return "connection_reset", "connection reset", code
    code = next((getattr(current, "errno", None) for current in candidates
                 if isinstance(getattr(current, "errno", None), int)), None)
    return "network_error", "network transport failed", code


def _remaining_seconds(deadline):
    return max(0.0, deadline - time.monotonic())


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def read_token(path):
    path = Path(path)
    if path.is_symlink() or not path.is_file() or \
            stat.S_IMODE(path.stat().st_mode) & 0o077:
        raise OtaCliError("token file must be a regular mode-0600 file")
    module = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    values = {}
    for node in module.body:
        if not isinstance(node, ast.Assign) or len(node.targets) != 1 or \
                not isinstance(node.targets[0], ast.Name) or \
                node.targets[0].id != "TOKEN":
            raise OtaCliError("token file may contain only a literal TOKEN assignment")
        try:
            value = ast.literal_eval(node.value)
        except (ValueError, TypeError) as exc:
            raise OtaCliError("TOKEN must be a string literal") from exc
        if not isinstance(value, str):
            raise OtaCliError("TOKEN must be a string literal")
        values["TOKEN"] = value
    token = values.get("TOKEN", "")
    if len(token) != 64 or any(char not in "0123456789abcdef" for char in token):
        raise OtaCliError("TOKEN must contain 64 lowercase hexadecimal digits")
    return token


def load_bundle(path):
    root = Path(path).resolve()
    manifest = json.loads((root / "manifest.json").read_text(encoding="utf-8"))
    if manifest.get("artifact_schema") != "coffee-cores3-ota-v1":
        raise OtaCliError("unsupported release bundle")
    ota_info = manifest.get("ota", {})
    manifest_reference = Path(ota_info.get("manifest", ""))
    if manifest_reference.is_absolute() or ".." in manifest_reference.parts:
        raise OtaCliError("OTA manifest path is invalid")
    ota_manifest_path = root / manifest_reference
    if not ota_manifest_path.is_file() or sha256(ota_manifest_path) != \
            ota_info.get("manifest_sha256"):
        raise OtaCliError("OTA manifest is missing or has changed")
    ota_manifest = json.loads(ota_manifest_path.read_text(encoding="utf-8"))
    if ota_manifest.get("artifact_schema") != "coffee-cores3-ota-v1" or \
            ota_manifest.get("release_id") != manifest.get("release_id"):
        raise OtaCliError("OTA release identity does not match bundle manifest")
    firmware_entry = ota_manifest["firmware"]
    image = (ota_manifest_path.parent / firmware_entry["path"]).resolve()
    if image.parent != ota_manifest_path.parent.resolve() or not image.is_file():
        raise OtaCliError("OTA main image path is invalid")
    size = image.stat().st_size
    if size == 0 or size > min(MAX_IMAGE_BYTES, firmware_entry["max_bytes"]):
        raise OtaCliError("OTA main image does not fit the ota_0 slot")
    if size != firmware_entry["bytes"] or sha256(image) != firmware_entry["sha256"]:
        raise OtaCliError("OTA main image failed its size or SHA-256 check")
    release_id = manifest["release_id"]
    marker = b"COFFEE_RELEASE_ID:" + release_id.encode("ascii")
    with image.open("rb") as source:
        overlap = b""
        found = False
        for block in iter(lambda: source.read(1024 * 1024), b""):
            combined = overlap + block
            if marker in combined:
                found = True
                break
            overlap = combined[-len(marker) + 1:]
    if not found:
        raise OtaCliError("OTA image does not embed the manifest release identity")
    return root, image, firmware_entry, release_id


class OtaClient:
    # A 1 MiB request waits for every durable SD batch before its response.
    def __init__(self, url, token, timeout=90):
        self.base = url.rstrip("/")
        self.token = token
        self.timeout = timeout

    def request(self, method, path, body=None, headers=None, timeout=None):
        request_headers = {"Authorization": "Bearer " + self.token}
        request_headers.update(headers or {})
        data = body
        if isinstance(body, dict):
            data = json.dumps(body, separators=(",", ":")).encode()
            request_headers["Content-Type"] = "application/json"
        request = Request(self.base + path, data=data, headers=request_headers,
                          method=method)
        request_timeout = self.timeout if timeout is None else min(
            self.timeout, timeout)
        if request_timeout <= 0:
            raise OtaCliError("controller request deadline expired before request",
                              kind="network_timeout")
        try:
            with urlopen(request, timeout=request_timeout) as response:
                payload = response.read(65537)
        except HTTPError as exc:
            exc.close()
            raise OtaHttpError(exc.code) from exc
        except (URLError, TimeoutError, OSError) as exc:
            category, message, code = _network_error_details(exc)
            if code is not None:
                message += " (errno %d)" % code
            raise OtaCliError("controller request outcome is unknown: %s" %
                              message, kind=category) from exc
        if len(payload) > 65536:
            raise OtaCliError("controller JSON response exceeds 64 KiB",
                              kind="response_too_large")
        try:
            return json.loads(payload.decode("utf-8"))
        except Exception as exc:
            raise OtaCliError("controller returned an invalid JSON response",
                              kind="invalid_json") from exc

    def status(self, transaction_id=None, timeout=None):
        path = "/v1/ota/status"
        if transaction_id is not None:
            path += "?transaction_id=" + quote(transaction_id)
        return self.request("GET", path, timeout=timeout)


def wait_for_received(client, transaction_id, expected, deadline_seconds=60):
    deadline = time.monotonic() + deadline_seconds
    while True:
        remaining = _remaining_seconds(deadline)
        if remaining <= 0:
            break
        status = client.status(transaction_id, timeout=remaining)
        if status.get("error"):
            raise OtaCliError("device OTA staging failed: %s" % status["error"])
        if status.get("state") == "failed":
            raise OtaCliError("device OTA staging failed: %s" % status.get("error"))
        if status.get("state") == "staged" and \
                status.get("received") == status.get("size"):
            return status
        if status.get("state") == "receiving" and \
                status.get("received", -1) >= expected:
            return status
        remaining = _remaining_seconds(deadline)
        if remaining <= 0:
            break
        time.sleep(min(0.1, remaining))
    raise OtaCliError("timed out waiting for native SD write; query status before retrying")


def upload(client, image, entry, release_id, transaction_id,
           batch_bytes=HTTP_BATCH_BYTES, machine_off=False,
           include_backend=False, before_complete=None):
    if isinstance(batch_bytes, bool) or not isinstance(batch_bytes, int) or \
            not 1 <= batch_bytes <= HTTP_BATCH_BYTES:
        raise OtaCliError("batch bytes must be from 1 to %d" % HTTP_BATCH_BYTES)
    status = client.status(None)
    backend = status.get("backend", "legacy")

    def result(transaction, current_status):
        return (transaction, backend, current_status) if include_backend else transaction

    if backend == "dual_slot":
        if not machine_off:
            raise OtaCliError(
                "--machine-off is required before a dual-slot upload")
        poc = status.get("usb_ota_poc") or {}
        if status.get("state") in ("receiving", "staged") and \
                status.get("sha256") == entry["sha256"] and \
                status.get("release_id") == release_id and \
                status.get("size") == entry["bytes"]:
            transaction_id = status.get("transaction_id")
        elif status.get("state") in ("confirmed", "activating") and \
                status.get("sha256") == entry["sha256"] and \
                status.get("release_id") == release_id and \
                status.get("size") == entry["bytes"]:
            transaction_id = status.get("transaction_id")
            print("Already %s: %s" % (
                "installed" if status["state"] == "confirmed" else "installing",
                transaction_id))
            return result(transaction_id, status)
        else:
            if status.get("state") == "receiving":
                raise OtaCliError(
                    "another dual-slot image is receiving; query status before retrying")
            if poc.get("state") in ("PENDING", "ROLLBACK"):
                raise OtaCliError(
                    "dual-slot recovery is active; query status before starting an upload")
            receipt = client.request("POST", "/v1/ota/uploads", {
                "transaction_id": transaction_id,
                "size": entry["bytes"],
                "sha256": entry["sha256"],
                "release_id": release_id,
                "machine_off": True,
            })
            transaction_id = receipt.get("transaction_id")
            if transaction_id != entry["sha256"]:
                raise OtaCliError("dual-slot receiver returned an invalid transaction ID")
            status = wait_for_received(client, transaction_id, 0)
    elif status.get("transaction_id") != transaction_id:
        client.request("POST", "/v1/ota/uploads", {
            "transaction_id": transaction_id,
            "size": entry["bytes"],
            "sha256": entry["sha256"],
            "release_id": release_id,
        })
        status = wait_for_received(client, transaction_id, 0)
    if status.get("sha256") != entry["sha256"] or \
            status.get("release_id") != release_id or \
            status.get("size") != entry["bytes"]:
        raise OtaCliError("device transaction metadata differs from this bundle")
    if status.get("state") in ("queued", "verifying"):
        status = wait_for_received(client, transaction_id, 0, deadline_seconds=90)
    if status.get("state") == "staged":
        print("Already staged: %s" % transaction_id)
        return result(transaction_id, status)
    if status.get("state") != "receiving":
        raise OtaCliError("cannot resume upload in state %s; reconcile this transaction" %
                          status.get("state"))

    offset = status.get("received", 0)
    if isinstance(offset, bool) or not isinstance(offset, int) or \
            not 0 <= offset <= entry["bytes"]:
        raise OtaCliError("device returned an invalid durable upload offset")
    initial_offset = offset
    transfer_started = time.monotonic()
    with Path(image).open("rb") as source:
        source.seek(offset)
        while offset < entry["bytes"]:
            chunk = source.read(min(batch_bytes, entry["bytes"] - offset))
            if not chunk:
                raise OtaCliError("local main image ended before its manifest size")
            path = "/v1/ota/uploads/%s/chunk" % quote(transaction_id)
            for attempt in range(6):  # Initial attempt plus five retries.
                try:
                    receipt = client.request("PUT", path, chunk, {
                        "Content-Type": "application/octet-stream",
                        "X-OTA-Offset": str(offset),
                    })
                    if not isinstance(receipt, dict) or \
                            receipt.get("durable") is not True or \
                            receipt.get("received") != offset + len(chunk) or \
                            receipt.get("bytes") != len(chunk):
                        raise OtaCliError("device did not durably acknowledge the OTA batch")
                    break
                except (OtaCliError, OSError):
                    if attempt == 5:
                        raise
                    # A lost response can hide a completed or partial write.
                    # Retry only the remaining bytes at the device's offset.
                    try:
                        current = client.status(transaction_id)
                    except (OtaCliError, OSError):
                        current = {}
                    received = current.get("received")
                    if current.get("state") == "receiving" and \
                            current.get("transaction_id") == transaction_id and \
                            isinstance(received, int) and offset <= received <= offset + len(chunk):
                        chunk = chunk[received - offset:]
                        offset = received
                        if not chunk:
                            break
                    print("Retrying OTA chunk at %d (%d/5)" % (offset, attempt + 1),
                          flush=True)
            offset += len(chunk)
            print("\rStaged %d/%d bytes" % (offset, entry["bytes"]), end="",
                  flush=True)
    print()
    elapsed = max(time.monotonic() - transfer_started, 0.001)
    transferred = offset - initial_offset
    print("Transferred %d bytes in %.2f s (%.1f KiB/s); verifying firmware." %
          (transferred, elapsed, transferred / elapsed / 1024))
    if before_complete is not None:
        before_complete()
    if backend == "dual_slot":
        authority = status["usb_ota_poc"]
        good_slot = authority["good_slot"]
        intent = {"transaction_id": transaction_id,
                  "generation": status["generation"],
                  "candidate_slot": good_slot ^ 1, "good_slot": good_slot,
                  "candidate": {"size": entry["bytes"], "sha256": entry["sha256"],
                                "release_id": release_id},
                  "previous": authority["slots"][good_slot]}
        attempt = _activation_attempt_path(transaction_id, status["generation"])
        attempt.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        descriptor = os.open(str(attempt), os.O_CREAT | os.O_TRUNC | os.O_WRONLY, 0o600)
        with os.fdopen(descriptor, "w") as output:
            json.dump(intent, output)
    try:
        receipt = client.request("POST", "/v1/ota/uploads/%s/complete" % quote(transaction_id),
                                 b"", {"Content-Length": "0"})
    except OtaHttpError:
        raise
    except OtaCliError as exc:
        if backend != "dual_slot":
            raise
        receipt = {"state": "activating", "error": str(exc)}
    if backend == "dual_slot" and receipt.get("state") == "activating":
        print("Completion response unavailable; observe installation by transaction ID."
              if receipt.get("error") else
              "Upload complete; controller is installing firmware.")
        return result(transaction_id, receipt)
    deadline = time.monotonic() + 90
    while True:
        remaining = _remaining_seconds(deadline)
        if remaining <= 0:
            break
        status = client.status(transaction_id, timeout=remaining)
        if status.get("state") == "staged":
            print("Staged release %s in transaction %s" % (release_id, transaction_id))
            return result(transaction_id, status)
        if status.get("state") == "failed":
            raise OtaCliError("device rejected staged image: %s" % status.get("error"))
        remaining = _remaining_seconds(deadline)
        if remaining <= 0:
            break
        time.sleep(min(0.2, remaining))
    raise OtaCliError("timed out finalizing SD image; query status before retrying")


def activate(client, transaction_id, machine_off):
    if not machine_off:
        raise OtaCliError("--machine-off is required before activation")
    state_root = Path.home() / ".coffee-ota" / "activation-attempts"
    state_root.mkdir(mode=0o700, parents=True, exist_ok=True)
    status = client.status(transaction_id)
    if status.get("state") != "staged":
        raise OtaCliError("transaction is not staged; current state is %s" %
                          status.get("state"))
    dual_slot = status.get("backend") == "dual_slot"
    intent = None
    if dual_slot:
        generation = status.get("generation")
        candidate_slot = status.get("slot")
        authority = status.get("usb_ota_poc")
        slots = authority.get("slots", []) if isinstance(authority, dict) else []
        good_slot = authority.get("good_slot") if isinstance(authority, dict) else None
        if isinstance(generation, bool) or not isinstance(generation, int) or \
                isinstance(candidate_slot, bool) or not isinstance(candidate_slot, int) or \
                isinstance(good_slot, bool) or not isinstance(good_slot, int) or \
                len(slots) != 2 or candidate_slot != (good_slot ^ 1):
            raise OtaCliError("device returned an invalid dual-slot READY identity")
        candidate = slots[candidate_slot]
        previous = slots[good_slot]
        if candidate.get("sha256") != status.get("sha256") or \
                candidate.get("release_id") != status.get("release_id") or \
                candidate.get("size") != status.get("size"):
            raise OtaCliError("READY image identity differs from OTA status")
        attempt = _activation_attempt_path(transaction_id, generation)
        intent = {
            "transaction_id": transaction_id,
            "generation": generation,
            "candidate_slot": candidate_slot,
            "candidate": candidate,
            "good_slot": good_slot,
            "previous": previous,
        }
    else:
        attempt = _activation_attempt_path(transaction_id)
    if attempt.exists():
        raise OtaCliError(
            "activation was already attempted for this transaction; query status instead")
    try:
        descriptor = os.open(str(attempt), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    except FileExistsError as exc:
        raise OtaCliError(
            "activation was already attempted for this transaction; query status instead") from exc
    with os.fdopen(descriptor, "w") as output:
        output.write(json.dumps(intent, separators=(",", ":")) + "\n"
                     if intent is not None else "activation request attempted\n")

    # This request is intentionally sent once. A transport error after send is
    # ambiguous; only a later status query may reconcile it.
    try:
        body = {
            "transaction_id": transaction_id,
            "machine_off": True,
        }
        if intent is not None:
            body.update({
                "expected_generation": intent["generation"],
                "expected_slot": intent["candidate_slot"],
                "size": intent["candidate"]["size"],
                "sha256": intent["candidate"]["sha256"],
                "release_id": intent["candidate"]["release_id"],
            })
        return client.request("POST", "/v1/ota/activate", body)
    except OtaHttpError:
        # An HTTP response proves the server rejected this attempt.
        attempt.unlink(missing_ok=True)
        raise
    except OtaCliError as exc:
        raise OtaCliError(
            "activation outcome is unknown; query status for %s and do not resend (%s)" %
            (transaction_id, exc), kind=exc.kind) from exc


def _valid_transaction_id(value):
    return isinstance(value, str) and len(value) == 64 and all(
        char in "0123456789abcdef" for char in value)


def _activation_attempt_path(transaction_id, generation=None):
    name = transaction_id if generation is None else \
        "%s-%d" % (transaction_id, generation)
    return Path.home() / ".coffee-ota" / "activation-attempts" / name


def _reconcile_dual_slot_activation(status, transaction_id):
    if status.get("backend") != "dual_slot":
        return status
    directory = Path.home() / ".coffee-ota" / "activation-attempts"
    if not directory.exists():
        return status
    attempts = []
    for path in directory.glob(transaction_id + "-*"):
        try:
            intent = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if intent.get("transaction_id") == transaction_id:
            attempts.append(intent)
    if not attempts:
        return status
    authority = status.get("usb_ota_poc") or {}
    state = authority.get("state")
    if state in ("PENDING", "ROLLBACK"):
        status["activation_outcome"] = "unknown"
        return status
    current_generation = authority.get("generation", 0)
    good_slot = authority.get("good_slot")
    slots = authority.get("slots", [])
    for intent in sorted(attempts, key=lambda item: item.get("generation", 0),
                         reverse=True):
        if state != "GOOD" or current_generation <= intent.get("generation", 0) or \
                isinstance(good_slot, bool) or not isinstance(good_slot, int) or \
                len(slots) != 2:
            continue
        current = slots[good_slot]
        if current == intent.get("candidate"):
            status["activation_outcome"] = "confirmed"
            return status
        if current == intent.get("previous"):
            status["activation_outcome"] = "rolled_back"
            return status
    status["activation_outcome"] = "unknown"
    return status


def _load_activation_intent(transaction_id):
    directory = Path.home() / ".coffee-ota" / "activation-attempts"
    if not directory.is_dir():
        return None
    intents = []
    for path in directory.glob(transaction_id + "-*"):
        if path.is_symlink():
            continue
        try:
            intent = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if isinstance(intent, dict) and \
                intent.get("transaction_id") == transaction_id and \
                isinstance(intent.get("generation"), int) and \
                not isinstance(intent.get("generation"), bool):
            intents.append(intent)
    return max(intents, key=lambda item: item["generation"]) if intents else None


def _valid_slot_identity(value):
    size = value.get("size") if isinstance(value, dict) else None
    return isinstance(value, dict) and isinstance(size, int) and \
        not isinstance(size, bool) and size > 0 and \
        _valid_transaction_id(value.get("sha256")) and \
        _valid_transaction_id(value.get("release_id"))


def _observation_result(status, transaction_id, intent):
    if not isinstance(status, dict) or not isinstance(intent, dict) or \
            intent.get("transaction_id") != transaction_id:
        return "inconclusive", "status or matching activation intent is unavailable", None
    poc = status.get("usb_ota_poc")
    if status.get("backend") != "dual_slot" or not isinstance(poc, dict) or \
            poc.get("lookup") != "present":
        return "inconclusive", \
            "firmware does not expose dual-slot identity diagnostics", None

    generation = intent.get("generation")
    candidate_slot = intent.get("candidate_slot")
    previous_slot = intent.get("good_slot")
    candidate = intent.get("candidate")
    previous = intent.get("previous")
    if isinstance(generation, bool) or not isinstance(generation, int) or \
            isinstance(candidate_slot, bool) or \
            not isinstance(candidate_slot, int) or candidate_slot not in (0, 1) or \
            isinstance(previous_slot, bool) or \
            not isinstance(previous_slot, int) or previous_slot not in (0, 1) or \
            candidate_slot == previous_slot or not _valid_slot_identity(candidate) or \
            not _valid_slot_identity(previous):
        return "inconclusive", "activation intent lacks a valid slot identity", None

    current_generation = poc.get("generation")
    good_slot = poc.get("good_slot")
    slots = poc.get("slots")
    record = {
        "generation": current_generation,
        "authority_state": poc.get("state"),
        "good_slot": good_slot,
    }
    if isinstance(current_generation, bool) or \
            not isinstance(current_generation, int) or \
            isinstance(good_slot, bool) or not isinstance(good_slot, int) or \
            good_slot not in (0, 1) or \
            not isinstance(slots, list) or len(slots) != 2:
        return "inconclusive", "no terminal post-activation slot record yet", record
    current = slots[good_slot]
    if isinstance(current, dict):
        record["good_slot_identity"] = {
            "size": current.get("size"),
            "sha256": current.get("sha256"),
            "release_id": current.get("release_id"),
        }
    if current_generation <= generation or poc.get("state") != "GOOD":
        return "inconclusive", "slot authority is not a post-activation GOOD record", record
    if good_slot == candidate_slot and current == candidate:
        return "confirmed_candidate", None, record
    if good_slot == previous_slot and current == previous:
        return "confirmed_fallback", None, record
    return "inconclusive", "GOOD slot identity does not match the activation intent", record


def _new_observation_report_path(requested, transaction_id):
    if requested is not None:
        path = Path(requested).expanduser()
        if path.exists() or path.is_symlink():
            raise OtaCliError("observation report path already exists: %s" % path)
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        return path
    directory = Path.home() / ".coffee-ota" / "observations"
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    name = "%s-%d-%s.json" % (transaction_id, int(time.time()), secrets.token_hex(4))
    path = directory / name
    if path.exists() or path.is_symlink():
        raise OtaCliError("observation report path already exists: %s" % path)
    return path


def _save_observation_report(path, report):
    if not path.exists() and not path.is_symlink():
        descriptor = os.open(str(path), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
        try:
            with os.fdopen(descriptor, "w", encoding="utf-8") as output:
                json.dump(report, output, indent=2, sort_keys=True)
                output.write("\n")
                output.flush()
                os.fsync(output.fileno())
        except BaseException:
            path.unlink(missing_ok=True)
            raise
        return
    if path.is_symlink() or not path.is_file():
        raise OtaCliError("observation report path is not a regular file")
    temporary = path.with_name(path.name + "." + secrets.token_hex(4) + ".tmp")
    descriptor = os.open(str(temporary), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as output:
            json.dump(report, output, indent=2, sort_keys=True)
            output.write("\n")
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, path)
    except BaseException:
        temporary.unlink(missing_ok=True)
        raise


def _start_passive_capture(port, report_path):
    if port is None:
        return None
    try:
        from .ota_observer import PassiveUsbConsole
    except ImportError:  # direct `python3 tools/ota_update.py` invocation
        from ota_observer import PassiveUsbConsole
    return PassiveUsbConsole(port, report_path.with_suffix(".console.log"))


def _prepare_observation(args, transaction_id):
    if not args.observe_boot:
        return None, None
    report_path = _new_observation_report_path(
        args.observation_report, transaction_id)
    report = {
        "transaction_id": transaction_id,
        "started_wall_time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "observation_timeout_seconds": args.observation_timeout,
        "observation_probe_timeout_seconds": OBSERVATION_PROBE_TIMEOUT,
        "diagnostic_collection_timeout_seconds": args.diagnostic_timeout,
        "startup_namespace_attested": args.startup_namespace_exists,
        "observation_scope":
            "host observation window; HTTP probes cap at 1.5s or remaining time; device watchdog unchanged",
        "device_watchdog_modified": False,
        "result": "inconclusive",
        "reason": "activation observation has not started",
        "activation_replayed": False,
        "samples": 0,
    }
    _save_observation_report(report_path, report)
    capture = None
    try:
        capture = _start_passive_capture(args.capture_port, report_path)
        if capture is not None:
            capture.start_background()
    except Exception as exc:
        report["capture_setup_error_type"] = type(exc).__name__
        report["reason"] = "passive USB capture could not be prepared"
        if capture is not None:
            try:
                capture.close()
            except Exception as close_exc:
                report["capture_close_error_type"] = type(close_exc).__name__
            try:
                report["serial_capture"] = capture.snapshot()
            except Exception as snapshot_exc:
                report["capture_snapshot_error_type"] = type(snapshot_exc).__name__
        _save_observation_report(report_path, report)
        raise
    return report_path, capture


def _finish_observation(client, args, transaction_id, report_path, capture,
                        activation_error=None, activation_attempted=False):
    try:
        report = _observe_activation(
            client, transaction_id, args.observation_timeout, report_path,
            capture=capture, activation_error=activation_error,
            activation_attempted=activation_attempted,
            diagnostic_timeout=args.diagnostic_timeout,
            startup_namespace_exists=args.startup_namespace_exists)
    except Exception as exc:
        try:
            report = json.loads(report_path.read_text(encoding="utf-8"))
            if not isinstance(report, dict):
                report = {}
        except (OSError, ValueError):
            report = {}
        report.update({
            "transaction_id": transaction_id,
            "result": "inconclusive",
            "reason": "observer failed (%s)" % type(exc).__name__,
            "observation_error_type": type(exc).__name__,
            "activation_replayed": False,
        })
    finally:
        if capture is not None:
            try:
                capture.close()
            except Exception as exc:
                report = locals().get("report", {})
                report["capture_close_error_type"] = type(exc).__name__
    report["activation_replayed"] = False
    report["serial_capture"] = capture.snapshot() if capture else {
        "enabled": False, "outcome": "disabled", "bytes_received": 0}
    if report.get("result") in ("confirmed_candidate", "confirmed_fallback"):
        try:
            _collect_observation_diagnostics(client, args, report_path, report)
        except Exception as exc:
            report["diagnostics"] = {
                "status": "error",
                "collection_budget_seconds": args.diagnostic_timeout,
                "startup_namespace_attested": args.startup_namespace_exists,
                "error": _safe_diagnostic_error(exc),
                "candidate_evidence": {"status": "unavailable",
                                       "reason": "diagnostic collection failed"},
            }
    else:
        report["diagnostics"] = {
            "status": "not_collected",
            "reason": "boot outcome did not settle",
            "collection_budget_seconds": args.diagnostic_timeout,
            "startup_namespace_attested": args.startup_namespace_exists,
        }
    _save_observation_report(report_path, report)
    summary = {
        "observation_result": report.get("result", "inconclusive"),
        "reason": report.get("reason"),
        "samples": report.get("samples", 0),
        "observation_timeout_seconds": report.get("observation_timeout_seconds"),
        "observation_probe_timeout_seconds":
            report.get("observation_probe_timeout_seconds"),
        "observation_scope": report.get("observation_scope"),
        "observation_timed_out": report.get("observation_timed_out", False),
        "diagnostics_status": report.get("diagnostics", {}).get("status"),
        "diagnostic_collection_timeout_seconds":
            report.get("diagnostics", {}).get("collection_budget_seconds"),
        "activation_request_outcome": report.get("activation_request_outcome"),
        "serial_capture": report["serial_capture"],
        "report": str(report_path),
        "activation_replayed": False,
    }
    print(json.dumps(summary, separators=(",", ":"), sort_keys=True))
    if report.get("result") == "confirmed_candidate":
        return 0
    if report.get("result") == "confirmed_fallback":
        return 1
    return 2


def _abort_observation(report_path, transaction_id, capture, exc, timeout=None,
                       diagnostic_timeout=None,
                       startup_namespace_exists=False):
    if report_path is None:
        return
    if capture is not None:
        try:
            capture.close()
        except Exception as close_exc:
            close_error_type = type(close_exc).__name__
        else:
            close_error_type = None
        try:
            serial_capture = capture.snapshot()
        except Exception as snapshot_exc:
            serial_capture = {"enabled": True, "outcome": "snapshot_error",
                              "error_type": type(snapshot_exc).__name__}
    else:
        serial_capture = {"enabled": False, "outcome": "disabled",
                          "bytes_received": 0}
        close_error_type = None
    report = {
        "transaction_id": transaction_id,
        "observation_timeout_seconds": timeout,
        "observation_probe_timeout_seconds": OBSERVATION_PROBE_TIMEOUT,
        "observation_scope":
            "host observation window; HTTP probes cap at 1.5s or remaining time; device watchdog unchanged",
        "device_watchdog_modified": False,
        "diagnostics": {
            "status": "not_collected",
            "reason": "activation did not reach a settled boot result",
            "collection_budget_seconds": diagnostic_timeout,
            "startup_namespace_attested": startup_namespace_exists,
        },
        "result": "inconclusive",
        "reason": "activation did not reach passive observation",
        "activation_request_outcome": "not_accepted",
        "activation_error_kind": getattr(exc, "kind", None) or type(exc).__name__,
        "activation_error": str(exc),
        "activation_replayed": False,
        "serial_capture": serial_capture,
    }
    if close_error_type:
        report["capture_close_error_type"] = close_error_type
    _save_observation_report(report_path, report)


class _DiagnosticBudgetExpired(TimeoutError):
    pass


class _BudgetedWorkspaceClient:
    def __init__(self, client, deadline):
        self.client = client
        self.deadline = deadline
        self.reconciliation_attempts = 0
        self.last_reconciliation_status = None

    def execute(self, code, context_id="default", on_request_id=None):
        remaining = max(0.0, self.deadline - time.monotonic())
        if remaining <= 0:
            raise _DiagnosticBudgetExpired("diagnostic collection budget expired")
        self.client.connection.timeout = min(DIAGNOSTIC_PROBE_TIMEOUT, remaining)
        self.client.execution_timeout = min(DIAGNOSTIC_EXECUTION_TIMEOUT,
                                            remaining)
        request_ids = []

        def remember_request_id(request_id):
            request_ids.append(request_id)
            if on_request_id is not None:
                on_request_id(request_id)

        try:
            return self.client.execute(code, context_id=context_id,
                                       on_request_id=remember_request_id)
        except Exception as exc:
            request_id = getattr(exc, "request_id", None) or \
                (request_ids[-1] if request_ids else None)
            outcome = getattr(exc, "code", None) or getattr(exc, "kind", None)
            if outcome != "unknown_outcome" or \
                    not isinstance(request_id, str) or not request_id:
                raise
            remaining = max(0.0, self.deadline - time.monotonic())
            if remaining <= 0:
                raise
            self.reconciliation_attempts += 1
            self.client.connection.timeout = min(DIAGNOSTIC_PROBE_TIMEOUT,
                                                 remaining)
            self.last_reconciliation_status = "requested"
            receipt = self.client.reconcile(request_id)
            state = receipt.get("status") if isinstance(receipt, dict) else None
            self.last_reconciliation_status = state or "invalid_receipt"
            result = receipt.get("result") if isinstance(receipt, dict) else None
            if state == "recorded" and isinstance(result, dict):
                return result
            raise OtaCliError(
                "diagnostic execution outcome remains unknown after reconciliation",
                kind="unknown_outcome") from exc


def _safe_diagnostic_error(exc):
    code = getattr(exc, "code", None) or getattr(exc, "kind", None)
    safe_codes = {
        "connection_failed", "invalid_response", "response_limit",
        "unknown_outcome", "credentials_invalid", "credentials_unavailable",
        "config_invalid", "unauthorized", "controller_rejected", "code_limit",
    }
    return {
        "type": type(exc).__name__,
        "code": code if code in safe_codes else None,
    }


def _native_diagnostic_evidence_present(diagnostics):
    startup = diagnostics.get("startup_records")
    records = startup.get("records") if isinstance(startup, dict) else None
    if isinstance(records, dict):
        for entry in records.values():
            if isinstance(entry, dict) and entry.get("status") == "ok" and \
                    isinstance(entry.get("record"), dict):
                return True
    panic = diagnostics.get("panic_record")
    region = panic.get("region") if isinstance(panic, dict) else None
    if isinstance(region, dict):
        context = region.get("context")
        if isinstance(context, dict) and context.get("valid") is True:
            return True
        panic_records = region.get("records")
        if isinstance(panic_records, list) and any(
                isinstance(record, dict) and record.get("valid") is True
                for record in panic_records):
            return True
    return False


def _diagnostic_reads_complete(diagnostics):
    startup = diagnostics.get("startup_records")
    panic = diagnostics.get("panic_record")
    if not isinstance(startup, dict) or \
            startup.get("status") not in ("ok", "unsupported") or \
            not isinstance(panic, dict) or panic.get("status") != "ok":
        return False
    records = startup.get("records")
    if startup.get("status") == "ok":
        if not isinstance(records, dict):
            return False
        if any(isinstance(entry, dict) and
               entry.get("status") in ("error", "corrupt")
               for entry in records.values()):
            return False
    return True


def _join_candidate_diagnostics(report, diagnostics):
    intent = report.get("activation_intent")
    candidate = intent.get("candidate") if isinstance(intent, dict) else None
    generation = intent.get("generation") if isinstance(intent, dict) else None
    slot = intent.get("candidate_slot") if isinstance(intent, dict) else None
    if not isinstance(candidate, dict) or not _valid_slot_identity(candidate) or \
            isinstance(generation, bool) or not isinstance(generation, int) or \
            isinstance(slot, bool) or not isinstance(slot, int) or slot not in (0, 1):
        return {"status": "unavailable", "reason": "activation identity is incomplete"}
    pending_generation = generation + 1
    if pending_generation > 0xffffffff:
        pending_generation = 1

    startup_match = None
    startup = diagnostics.get("startup_records")
    records = startup.get("records") if isinstance(startup, dict) else None
    if isinstance(records, dict):
        for key in ("current", "prior"):
            entry = records.get(key)
            record = entry.get("record") if isinstance(entry, dict) else None
            if not isinstance(record, dict) or \
                    record.get("release_id") != candidate.get("release_id") or \
                    record.get("trial_active") != 1 or \
                    record.get("poc_trial_generation") != pending_generation or \
                    record.get("poc_candidate_slot") != slot:
                continue
            startup_match = {
                "key": key,
                "stage": record.get("stage"),
                "status": record.get("status"),
                "elapsed_ms": record.get("startup_elapsed_ms"),
                "poc_trial_generation": record.get("poc_trial_generation"),
                "candidate_slot": record.get("poc_candidate_slot"),
            }
            break

    timeout_match = None
    panic = diagnostics.get("panic_record")
    region = panic.get("region") if isinstance(panic, dict) else None
    panic_records = region.get("records") if isinstance(region, dict) else None
    if isinstance(panic_records, list):
        for record in panic_records:
            extension = record.get("extension", {}) if isinstance(record, dict) else {}
            timeout = extension.get("boot_timeout") \
                if isinstance(extension, dict) else None
            if not isinstance(record, dict) or record.get("boot_timeout") is not True or \
                    record.get("transaction_id") != candidate.get("sha256") or \
                    record.get("release_id") != candidate.get("release_id") or \
                    not isinstance(timeout, dict) or \
                    timeout.get("poc_trial_generation") != pending_generation or \
                    timeout.get("candidate_slot") != slot:
                continue
            timeout_match = {
                "elapsed_ms": timeout.get("elapsed_ms"),
                "deadline_ms": timeout.get("deadline_ms"),
                "poc_trial_generation": timeout.get("poc_trial_generation"),
                "candidate_slot": timeout.get("candidate_slot"),
            }
            break

    if startup_match is not None and timeout_match is not None:
        status = "joined"
    elif startup_match is not None or timeout_match is not None:
        status = "partial"
    else:
        status = "unavailable"
    return {
        "status": status,
        "candidate": {
            "sha256": candidate.get("sha256"),
            "release_id": candidate.get("release_id"),
            "slot": slot,
            "ready_generation": generation,
            "expected_pending_generation": pending_generation,
        },
        "startup_record": startup_match,
        "retained_timeout": timeout_match,
        "reason": None if status == "joined" else
            "matching startup record or retained timeout was unavailable",
    }


def _collect_observation_diagnostics(client, args, report_path, report,
                                     save_report=None):
    started = time.monotonic()
    deadline = started + args.diagnostic_timeout
    persist = save_report or (lambda: _save_observation_report(report_path, report))
    diagnostics = {
        "status": "collecting",
        "native_evidence_status": "unknown",
        "collection_budget_seconds": args.diagnostic_timeout,
        "probe_timeout_seconds": DIAGNOSTIC_PROBE_TIMEOUT,
        "execution_timeout_seconds": DIAGNOSTIC_EXECUTION_TIMEOUT,
        "startup_namespace_attested": args.startup_namespace_exists,
        "observed_after_result": report.get("result"),
        "workspace_reconciliation_attempts": 0,
        "last_reconciliation_status": None,
        "startup_records": {"status": "not_read"},
        "panic_record": {"status": "not_read", "chunks_completed": 0},
        "candidate_evidence": {"status": "unavailable",
                                "reason": "collection has not completed"},
    }
    report["diagnostics"] = diagnostics
    persist()
    try:
        endpoint = urlsplit(client.base)
        if endpoint.scheme != "http" or not endpoint.hostname:
            diagnostics["status"] = "unsupported"
            diagnostics["native_evidence_status"] = "unavailable"
            diagnostics["reason"] = "workspace_http_endpoint_unavailable"
            diagnostics["candidate_evidence"] = \
                _join_candidate_diagnostics(report, diagnostics)
            diagnostics["elapsed_seconds"] = time.monotonic() - started
            persist()
            return diagnostics
        config = {"host": endpoint.hostname,
                  "port": endpoint.port or 80,
                  "token": client.token}
        try:
            from .workspace_client import WorkspaceClient
            from .startup_diagnostics import read_startup_diagnostics
            from .panic_record import (
                REGION_WORD_CHUNKS, decode_region, read_region_via_workspace)
        except ImportError:  # direct `python3 tools/ota_update.py` invocation
            from workspace_client import WorkspaceClient
            from startup_diagnostics import read_startup_diagnostics
            from panic_record import (
                REGION_WORD_CHUNKS, decode_region, read_region_via_workspace)

        remaining = max(0.0, deadline - time.monotonic())
        if remaining <= 0:
            raise _DiagnosticBudgetExpired("diagnostic collection budget expired")
        with WorkspaceClient(
                config, timeout=min(DIAGNOSTIC_PROBE_TIMEOUT, remaining),
                execution_timeout=min(DIAGNOSTIC_EXECUTION_TIMEOUT, remaining)
                ) as workspace:
            bounded = _BudgetedWorkspaceClient(workspace, deadline)
            diagnostics["startup_records"] = read_startup_diagnostics(
                bounded, namespace_exists=args.startup_namespace_exists)
            diagnostics["workspace_reconciliation_attempts"] = \
                bounded.reconciliation_attempts
            diagnostics["last_reconciliation_status"] = \
                bounded.last_reconciliation_status
            persist()

            def record_chunk(_offset, _word_count):
                diagnostics["panic_record"]["chunks_completed"] += 1
                diagnostics["workspace_reconciliation_attempts"] = \
                    bounded.reconciliation_attempts
                persist()

            raw = read_region_via_workspace(bounded, on_chunk=record_chunk)
            diagnostics["panic_record"] = {
                "status": "ok", "chunks_completed": REGION_WORD_CHUNKS,
                "region": decode_region(raw),
            }
        startup_status = diagnostics["startup_records"].get("status")
        evidence_present = _native_diagnostic_evidence_present(diagnostics)
        diagnostics["native_evidence_status"] = \
            "present" if evidence_present else "missing"
        if evidence_present:
            diagnostics["status"] = "collected" if startup_status == "ok" else "partial"
        elif _diagnostic_reads_complete(diagnostics):
            diagnostics["status"] = "missing"
            diagnostics["reason"] = \
                "no valid startup NVS record or retained RTC context/record was present"
        else:
            diagnostics["status"] = "partial"
    except Exception as exc:
        diagnostics["error"] = _safe_diagnostic_error(exc)
        if "bounded" in locals():
            diagnostics["workspace_reconciliation_attempts"] = \
                bounded.reconciliation_attempts
            diagnostics["last_reconciliation_status"] = \
                bounded.last_reconciliation_status
        evidence_present = _native_diagnostic_evidence_present(diagnostics)
        diagnostics["native_evidence_status"] = \
            "present" if evidence_present else "unavailable"
        diagnostics["status"] = "partial" if evidence_present else "error"
    diagnostics["candidate_evidence"] = \
        _join_candidate_diagnostics(report, diagnostics)
    diagnostics["elapsed_seconds"] = time.monotonic() - started
    persist()
    return diagnostics


def _observe_activation(client, transaction_id, timeout, report_path,
                        capture=None, activation_error=None,
                        activation_attempted=False, diagnostic_timeout=30,
                        startup_namespace_exists=False):
    started = time.monotonic()
    intent = _load_activation_intent(transaction_id)
    report = {
        "transaction_id": transaction_id,
        "started_wall_time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "observation_timeout_seconds": timeout,
        "observation_probe_timeout_seconds": OBSERVATION_PROBE_TIMEOUT,
        "diagnostic_collection_timeout_seconds": diagnostic_timeout,
        "startup_namespace_attested": startup_namespace_exists,
        "observation_scope":
            "host observation window; HTTP probes cap at 1.5s or remaining time; device watchdog unchanged",
        "device_watchdog_modified": False,
        "activation_request_outcome":
            "unknown" if activation_error else
            ("sent_once" if activation_attempted else "reconciling_prior_intent"),
        "activation_error": activation_error,
        "activation_intent": intent,
        "result": "inconclusive",
        "reason": None,
        "samples": 0,
        "status_errors": 0,
    }
    _save_observation_report(report_path, report)
    if intent is None:
        report["reason"] = "matching durable dual-slot activation intent is unavailable"
        report["serial_capture"] = capture.snapshot() if capture else {
            "enabled": False, "outcome": "disabled", "bytes_received": 0}
        _save_observation_report(report_path, report)
        return report

    deadline = started + timeout
    next_status = started
    stable_outcome = None
    stable_count = 0
    last_error = None
    samples = []
    while True:
        now = time.monotonic()
        remaining = max(0.0, deadline - now)
        if remaining <= 0:
            break
        if capture is not None and not capture.background_reading:
            capture.poll()
        now = time.monotonic()
        if now >= next_status:
            remaining = max(0.0, deadline - now)
            if remaining <= 0:
                break
            sample = {
                "elapsed_seconds": now - started,
                "wall_time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            }
            try:
                request_timeout = min(OBSERVATION_PROBE_TIMEOUT, remaining)
                status = client.status(transaction_id, timeout=request_timeout)
                outcome, reason, identity = _observation_result(
                    status, transaction_id, intent)
                sample["outcome"] = outcome
                sample["reason"] = reason
                sample["identity"] = identity
                last_error = None
            except Exception as exc:
                outcome = "inconclusive"
                category = getattr(exc, "kind", None) or type(exc).__name__
                reason = str(exc) if isinstance(exc, OtaCliError) else \
                    "status request failed (%s)" % category
                sample["error_kind"] = category
                sample["error"] = reason
                last_error = {"kind": category, "message": reason}
                report["status_errors"] += 1
            report["samples"] += 1
            samples.append(sample)
            if len(samples) > 120:
                samples = samples[-120:]
            if outcome in ("confirmed_candidate", "confirmed_fallback"):
                if outcome == stable_outcome:
                    stable_count += 1
                else:
                    stable_outcome = outcome
                    stable_count = 1
                if stable_count >= 2:
                    report["result"] = outcome
                    report["reason"] = None
                    report["last_error"] = last_error
                    report["samples_detail"] = samples
                    report["serial_capture"] = capture.snapshot() if capture else {
                        "enabled": False, "outcome": "disabled",
                        "bytes_received": 0}
                    _save_observation_report(report_path, report)
                    break
            else:
                stable_outcome = None
                stable_count = 0
                report["reason"] = reason
            report["last_error"] = last_error
            report["samples_detail"] = samples
            report["serial_capture"] = capture.snapshot() if capture else {
                "enabled": False, "outcome": "disabled", "bytes_received": 0}
            _save_observation_report(report_path, report)
            next_status = time.monotonic() + 1.0
        remaining = max(0.0, deadline - time.monotonic())
        if remaining <= 0:
            break
        until_status = max(0.0, next_status - time.monotonic())
        time.sleep(min(0.05, remaining, until_status or 0.05))

    report["observation_elapsed_seconds"] = time.monotonic() - started
    report["observation_timed_out"] = report["result"] == "inconclusive"
    report["last_error"] = last_error
    report["samples_detail"] = samples
    report["serial_capture"] = capture.snapshot() if capture else {
        "enabled": False, "outcome": "disabled", "bytes_received": 0}
    _save_observation_report(report_path, report)
    return report


def _positive_observation_timeout(value):
    try:
        seconds = float(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("observation timeout must be positive") from exc
    if seconds <= 0 or not math.isfinite(seconds):
        raise argparse.ArgumentTypeError("observation timeout must be positive")
    return seconds


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url",
                        help="controller base URL, such as http://192.168.1.20")
    parser.add_argument("--token-file", type=Path,
                        help="mode-0600 file containing only TOKEN = '...' ")
    parser.add_argument("--bundle", type=Path,
                        help="built or personalized OTA release directory")
    parser.add_argument("--transaction-id",
                        help="64-hex id to resume/query, or the activation identity")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--upload", action="store_true",
                        help="upload firmware; Wi-Fi dual-slot uploads install automatically")
    action.add_argument("--activate", action="store_true",
                        help="activate a staged image")
    action.add_argument("--update", action="store_true",
                        help="upload and install firmware")
    action.add_argument("--status", action="store_true")
    parser.add_argument("--machine-off", action="store_true",
                        help="confirm that the coffee machine is off")
    parser.add_argument("--batch-bytes", type=int, default=HTTP_BATCH_BYTES,
                        help="upload request size, at most 1048576; use 65536 on slower links")
    parser.add_argument("--observe-boot", action="store_true",
                        help="observe dual-slot installation and boot confirmation")
    parser.add_argument("--observation-timeout", type=_positive_observation_timeout,
                        metavar="SECONDS",
                        help="host observation window (default 900s); each HTTP probe caps at 1.5s or remaining time; device watchdog unchanged")
    parser.add_argument("--observation-report", type=Path,
                        help="new private JSON report path; defaults below ~/.coffee-ota/observations")
    parser.add_argument("--capture-port",
                        help="passively capture USB console bytes during installation")
    parser.add_argument("--diagnostic-timeout",
                        type=_positive_observation_timeout, metavar="SECONDS",
                        help="separate post-settlement host diagnostic collection budget (default 30s)")
    parser.add_argument("--startup-namespace-exists", action="store_true",
                        help="attest coffee_startup exists before optional NVS diagnostic reads")
    args = parser.parse_args(argv)
    if args.observe_boot and args.upload:
        parser.error("--observe-boot applies to HTTP --status, --activate, or --update")
    if args.capture_port and not args.observe_boot:
        parser.error("--capture-port requires HTTP --observe-boot")
    if args.observation_report and not args.observe_boot:
        parser.error("--observation-report requires --observe-boot")
    if args.observation_timeout is not None and not args.observe_boot:
        parser.error("--observation-timeout requires --observe-boot")
    if args.diagnostic_timeout is not None and not args.observe_boot:
        parser.error("--diagnostic-timeout requires --observe-boot")
    if args.startup_namespace_exists and not args.observe_boot:
        parser.error("--startup-namespace-exists requires --observe-boot")
    if args.observe_boot and args.observation_timeout is None:
        args.observation_timeout = 900
    if args.observe_boot and args.diagnostic_timeout is None:
        args.diagnostic_timeout = 30
    if args.update and not args.machine_off:
        parser.error("--machine-off is required before combined upload and activation")
    if args.url is None or args.token_file is None:
        parser.error("--url and --token-file are required for HTTP")
    try:
        if (args.upload or args.update) and args.bundle is None:
            raise OtaCliError("--bundle is required with --upload or --update")
        if args.transaction_id is not None and not _valid_transaction_id(args.transaction_id):
            raise OtaCliError("transaction id must be 64 lowercase hex digits")
        if args.update and args.transaction_id is not None and \
                _activation_attempt_path(args.transaction_id).exists():
            raise OtaCliError(
                "activation was already attempted for this transaction; query status instead of repeating --update")
        if args.status or args.activate:
            if args.transaction_id is None:
                raise OtaCliError("--transaction-id is required with --status or --activate")

        token = read_token(args.token_file)
        client = OtaClient(args.url, token)
        if args.upload or args.update:
            _, image, entry, release_id = load_bundle(args.bundle)
            requested_transaction_id = args.transaction_id or secrets.token_hex(32)
            print("Uploading release %s" % release_id)
            upload_result = upload(
                client, image, entry, release_id, requested_transaction_id,
                batch_bytes=args.batch_bytes,
                machine_off=args.machine_off, include_backend=True)
            if isinstance(upload_result, tuple) and len(upload_result) == 3:
                staged_transaction, upload_backend, staged_status = upload_result
            else:
                staged_transaction, upload_backend, staged_status = \
                    upload_result, None, None
            if args.update and \
                    staged_transaction != requested_transaction_id and \
                    upload_backend != "dual_slot":
                raise OtaCliError(
                    "HTTP upload did not confirm staging; activation was not attempted")
            if upload_backend == "dual_slot" and \
                    staged_transaction != entry["sha256"]:
                raise OtaCliError(
                    "dual-slot upload returned an unexpected image identity")
            if staged_transaction != requested_transaction_id:
                print("Controller transaction ID: %s" % staged_transaction)
            if args.update:
                if args.observe_boot and upload_backend != "dual_slot":
                    raise OtaCliError(
                        "--observe-boot requires the dual-slot OTA backend")
                report_path, capture = _prepare_observation(
                    args, staged_transaction)
                activation_attempted = False
                if upload_backend == "dual_slot" and \
                        staged_status.get("state") == "confirmed":
                    staged_status = _reconcile_dual_slot_activation(
                        staged_status, staged_transaction)
                    activation_error = None
                elif upload_backend == "dual_slot" and \
                        staged_status.get("state") == "activating":
                    result = staged_status
                    activation_error = staged_status.get("error")
                    activation_attempted = True
                else:
                    activation_error = None
                    activation_attempted = True
                    try:
                        result = activate(
                            client, staged_transaction, args.machine_off)
                    except OtaCliError as exc:
                        if not args.observe_boot or not str(exc).startswith(
                                "activation outcome is unknown"):
                            _abort_observation(report_path,
                                              staged_transaction, capture, exc,
                                              args.observation_timeout,
                                              args.diagnostic_timeout,
                                              args.startup_namespace_exists)
                            raise
                        activation_error = str(exc)
                    except Exception as exc:
                        _abort_observation(report_path, staged_transaction,
                                           capture, exc,
                                           args.observation_timeout,
                                           args.diagnostic_timeout,
                                           args.startup_namespace_exists)
                        raise
                if args.observe_boot:
                    return _finish_observation(
                        client, args, staged_transaction, report_path,
                        capture, activation_error=activation_error,
                        activation_attempted=activation_attempted)
                if upload_backend == "dual_slot" and \
                        staged_status.get("state") == "confirmed":
                    result = _reconcile_dual_slot_activation(
                        staged_status, staged_transaction)
                print(json.dumps(result, indent=2, sort_keys=True))
                print("If the device reboots or this request times out, query status; do not resend activation.")
        elif args.status:
            if args.observe_boot:
                report_path, capture = _prepare_observation(
                    args, args.transaction_id)
                return _finish_observation(
                    client, args, args.transaction_id, report_path, capture)
            status = client.status(args.transaction_id)
            status = _reconcile_dual_slot_activation(status, args.transaction_id)
            print(json.dumps(status, indent=2, sort_keys=True))
        else:
            if args.observe_boot and \
                    client.status(args.transaction_id).get("backend") != "dual_slot":
                raise OtaCliError(
                    "--observe-boot requires the dual-slot OTA backend")
            report_path, capture = _prepare_observation(
                args, args.transaction_id)
            activation_error = None
            activation_attempted = True
            try:
                result = activate(client, args.transaction_id, args.machine_off)
            except OtaCliError as exc:
                if not args.observe_boot or not str(exc).startswith(
                        "activation outcome is unknown"):
                    _abort_observation(report_path, args.transaction_id,
                                      capture, exc,
                                      args.observation_timeout,
                                      args.diagnostic_timeout,
                                      args.startup_namespace_exists)
                    raise
                activation_error = str(exc)
            except Exception as exc:
                _abort_observation(report_path, args.transaction_id,
                                  capture, exc, args.observation_timeout,
                                  args.diagnostic_timeout,
                                  args.startup_namespace_exists)
                raise
            if args.observe_boot:
                return _finish_observation(
                    client, args, args.transaction_id, report_path, capture,
                    activation_error=activation_error,
                    activation_attempted=activation_attempted)
            print(json.dumps(result, indent=2, sort_keys=True))
            print("If the device reboots or this request times out, query status; do not resend activation.")
    except (OSError, ValueError, KeyError, OtaCliError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    raise SystemExit(main())
