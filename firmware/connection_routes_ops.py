"""OTA, log, job, and generated-command routes."""

try:
    import ubinascii
except ImportError:
    import binascii as ubinascii

try:
    import ota_upload
except ImportError:
    from . import ota_upload

try:
    from .connection_core import (
        ProtocolError,
        _error,
        _json_body,
        _reply
    )
except ImportError:
    from connection_core import (
        ProtocolError,
        _error,
        _json_body,
        _reply
    )

async def _handle_authenticated_ota_routes(request, stream, writer, path, query, native):
    if request.method == "GET" and path == "/v1/ota/status":
        status = native.ota_status(query.get("transaction_id"))
        if status.get("backend") == "dual_slot":
            status["usb_ota_poc"] = native.usb_ota_poc_status()
        await _reply(writer, 200, status)
        return True

    if request.method == "POST" and path == "/v1/ota/uploads":
        if ota_upload.busy():
            await _reply(writer, 503, _error(
                "ota_upload_busy", "an OTA batch is being written"))
            return True
        body = await _json_body(request, stream)
        if ota_upload.busy():
            await _reply(writer, 503, _error(
                "ota_upload_busy", "an OTA batch is being written"))
            return True
        poc = native.usb_ota_poc_status()
        if poc.get("lookup") == "present":
            if body.get("machine_off") is not True:
                await _reply(writer, 400, _error(
                    "machine_off_required",
                    "confirm the machine is off before a dual-slot upload"))
                return True
            receipt = native.usb_ota_poc_http_receive_begin(
                True, body.get("size"), body.get("sha256"),
                body.get("release_id"))
        elif poc.get("lookup") == "absent":
            receipt = native.ota_upload_begin(
                body.get("transaction_id"), body.get("size"),
                body.get("sha256"), body.get("release_id"))
        else:
            await _reply(writer, 503, _error(
                "ota_authority_unavailable",
                "dual-slot OTA authority is corrupt or unavailable"))
            return True
        await _reply(writer, 202, receipt)
        return True

    if request.method == "PUT" and path.startswith("/v1/ota/uploads/") and \
            path.endswith("/chunk"):
        transaction_id = path[len("/v1/ota/uploads/"):-len("/chunk")].strip("/")
        offset = request.headers.get("x-ota-offset")
        if not isinstance(offset, str) or not offset.isdigit():
            raise ProtocolError("X-OTA-Offset must be a nonnegative integer")
        receipt = await ota_upload.receive(
            transaction_id, int(offset), request, stream, native)
        await _reply(writer, 202, receipt)
        return True

    if request.method == "POST" and path.startswith("/v1/ota/uploads/") and \
            path.endswith("/complete"):
        if ota_upload.busy():
            await _reply(writer, 503, _error(
                "ota_upload_busy", "an OTA batch is being written"))
            return True
        transaction_id = path[len("/v1/ota/uploads/"):-len("/complete")].strip("/")
        status = native.ota_status(transaction_id)
        if status.get("backend") == "dual_slot":
            receipt = native.usb_ota_poc_http_receive_complete(
                transaction_id)
            native.usb_ota_poc_activate_expected(
                True, receipt["generation"], receipt["slot"],
                receipt["size"], receipt["sha256"], receipt["release_id"])
            receipt["state"] = "activating"
        else:
            receipt = native.ota_upload_complete(transaction_id)
        await _reply(writer, 202, receipt)
        return True

    if request.method == "POST" and path == "/v1/ota/activate":
        body = await _json_body(request, stream)
        transaction_id = body.get("transaction_id")
        status = native.ota_status(transaction_id)
        if status.get("backend") == "dual_slot":
            if body.get("machine_off") is not True:
                await _reply(writer, 400, _error(
                    "machine_off_required",
                    "confirm the machine is off before dual-slot activation"))
                return True
            expected_generation = body.get("expected_generation")
            expected_slot = body.get("expected_slot")
            expected_size = body.get("size")
            expected_sha256 = body.get("sha256")
            expected_release = body.get("release_id")
            if expected_generation != status.get("generation") or \
                    expected_slot != status.get("slot") or \
                    expected_size != status.get("size") or \
                    expected_sha256 != status.get("sha256") or \
                    expected_release != status.get("release_id") or \
                    status.get("state") != "staged":
                await _reply(writer, 409, _error(
                    "ota_candidate_changed",
                    "dual-slot candidate identity or generation changed"))
                return True
            receipt = native.usb_ota_poc_activate_expected(
                True, expected_generation, expected_slot, expected_size,
                expected_sha256, expected_release)
        else:
            receipt = native.ota_activate(
                transaction_id, body.get("machine_off"))
        await _reply(writer, 202, receipt)
        return True

    return False


async def _handle_public_ops_routes(request, stream, writer, path, native):
    if request.method == "GET" and path == "/v1/logs":
        await _reply(writer, 200, {"files": native.log_files()})
        return True

    if request.method == "POST" and path == "/v1/logs/range":
        body = await _json_body(request, stream)
        receipt = native.request_log_range(
            body.get("filename"), body.get("offset"), body.get("length"))
        await _reply(writer, 202, receipt)
        return True

    if request.method == "GET" and path.startswith("/v1/jobs/"):
        job_id = int(path[len("/v1/jobs/"):])
        job = native.job(job_id)
        payload = job.pop("bytes", b"")
        job["data_base64"] = ubinascii.b2a_base64(payload).strip().decode("ascii")
        await _reply(writer, 200, job)
        return True

    if request.method == "POST" and path == "/v1/commands":
        body = await _json_body(request, stream)
        encoded = body.get("payload_hex")
        if not isinstance(encoded, str) or not 2 <= len(encoded) <= 128 or \
                len(encoded) % 2 != 0:
            raise ProtocolError("payload_hex must encode 1..64 bytes")
        try:
            payload = ubinascii.unhexlify(encoded)
        except Exception:
            raise ProtocolError("payload_hex must contain hexadecimal digits")
        receipt = native.enqueue_command(body.get("direction"), payload)
        await _reply(writer, 202, receipt)
        return True

    if request.method == "GET" and path.startswith("/v1/commands/"):
        command_id = int(path[len("/v1/commands/"):])
        await _reply(writer, 200, native.command_status(command_id))
        return True
    return False
