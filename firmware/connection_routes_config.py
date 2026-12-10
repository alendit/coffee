"""Configuration, health, and display-capture routes."""

try:
    import ubinascii
except ImportError:
    import binascii as ubinascii

try:
    from .connection_core import (
        MAX_CONTROL_BODY_BYTES,
        ProtocolError,
        _error,
        _json_body,
        _reply
    )
except ImportError:
    from connection_core import (
        MAX_CONTROL_BODY_BYTES,
        ProtocolError,
        _error,
        _json_body,
        _reply
    )

try:
    from .connection_waits import (
        _configuration_error_status,
        _wait_config_job
    )
except ImportError:
    from connection_waits import (
        _configuration_error_status,
        _wait_config_job
    )

async def _handle_public_config_routes(
        request, stream, writer, path, native, state_provider,
        workspace, brew_temperature, server_state):
    if request.method == "GET" and path == "/v1/config":
        if brew_temperature is None:
            await _reply(writer, 503, _error(
                "configuration_unavailable",
                "shared brew-temperature settings are unavailable"))
            return True
        value = brew_temperature.current()
        value["runtime_id"] = brew_temperature.runtime_id
        value["minimum_temperature_c"] = 0
        value["maximum_temperature_c"] = 150
        await _reply(writer, 200, value)
        return True

    if request.method == "GET" and path.startswith("/v1/config/jobs/"):
        if brew_temperature is None:
            await _reply(writer, 503, _error(
                "configuration_unavailable",
                "shared brew-temperature settings are unavailable"))
            return True
        raw_id = path[len("/v1/config/jobs/"):]
        if not raw_id.isdigit():
            raise ProtocolError("configuration job id must be an integer")
        await _reply(writer, 200, brew_temperature.job(int(raw_id)))
        return True

    if request.method == "PUT" and path == "/v1/config":
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        if brew_temperature is None:
            await _reply(writer, 503, _error(
                "configuration_unavailable",
                "shared brew-temperature settings are unavailable"))
            return True
        if set(body.keys()) == {"target_temperature_c"}:
            receipt = brew_temperature.update_target_compat(
                body.get("target_temperature_c"), wait=False)
            config_job_id = receipt.get("config_job_id")
            if config_job_id is not None:
                job = await _wait_config_job(brew_temperature, config_job_id)
                if job.get("state") == "pending":
                    await _reply(writer, 503, {
                        "error": {"code": "settings_pending",
                                  "message": job["error"]},
                        "config_job_id": config_job_id,
                    })
                    return True
                if job.get("state") != "completed" or \
                        job.get("target_mirror_error"):
                    code = job.get("target_mirror_error") or \
                        job.get("error", "settings_write_failed")
                    await _reply(writer, 503, _error(code, code))
                    return True
                target_job_id = job.get("target_job_id")
                if target_job_id is None:
                    await _reply(writer, 503, _error(
                        "target_mirror_failed",
                        "target update did not produce its native receipt"))
                    return True
                receipt = {"job_id": target_job_id, "state": "queued",
                           "config_job_id": config_job_id,
                           "revision": job.get("revision")}
            await _reply(writer, 202, receipt)
            return True
        settings = body.get("settings")
        if not isinstance(settings, dict):
            raise ProtocolError("settings must be an object")
        if not isinstance(body.get("runtime_id"), str) or \
                not body.get("runtime_id"):
            await _reply(writer, 400, _error(
                "invalid_runtime", "runtime id is required"))
            return True
        try:
            receipt = brew_temperature.apply_config_request(
                settings, body.get("expected_revision"),
                body.get("request_id"), body.get("runtime_id"),
                body.get("enabled"), body.get("steam_enabled"),
                body.get("preheat_enabled"))
        except Exception as exc:
            code = getattr(exc, "code", "configuration_update_failed")
            await _reply(writer, _configuration_error_status(code),
                         _error(code, exc))
            return True
        status = 200 if receipt.get("state") == "completed" else 202
        await _reply(writer, status, receipt)
        return True

    if request.method == "GET" and path == "/v1/health":
        transport = native.status()
        data = native.data_status()
        failure_reader = getattr(native, "storage_failure_diagnostics", None)
        try:
            failure_diagnostics = failure_reader() \
                if callable(failure_reader) else {}
        except Exception:
            failure_diagnostics = {}
        if not isinstance(failure_diagnostics, dict):
            failure_diagnostics = {}
        data["first_capture_failure"] = failure_diagnostics.get(
            "first_capture_failure")
        data["first_shot_store_failure"] = failure_diagnostics.get(
            "first_shot_store_failure")
        server = server_state.status() if server_state is not None else {}
        state = state_provider()
        await _reply(writer, 200, {
            "runtime_id": state.get("runtime_id"),
            "release_id": state.get("release_id"),
            "firmware_version": state.get("firmware_version"),
            "usb_ota_poc": state.get("usb_ota_poc", {}),
            "supervision": state.get("supervision", {}),
            "transport": transport,
            "data_plane": data,
            "workspace": workspace.status() if workspace is not None else {},
            "http": server,
            "network": state.get("network", {}),
            "control_worker": state.get("control_worker", {}),
            "async_loop": state.get("async_loop", {}),
            "scale": state.get("scale", {}),
        })
        return True

    return False


async def _handle_authenticated_config_routes(
        request, stream, writer, path, query, native, brew_temperature):
    if request.method == "POST" and \
            path == "/v1/config/temperature-learning/reset":
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        if not isinstance(body, dict) or set(body) != {"runtime_id"} or \
                not isinstance(body.get("runtime_id"), str) or \
                not body.get("runtime_id"):
            await _reply(writer, 400, _error(
                "invalid_temperature_learning_reset",
                "reset requires the current runtime_id"))
            return True
        if brew_temperature is None:
            await _reply(writer, 503, _error(
                "temperature_learning_unavailable",
                "native temperature learning is unavailable"))
            return True
        try:
            receipt = brew_temperature.reset_learning(
                expected_runtime=body.get("runtime_id"))
        except Exception as exc:
            code = getattr(exc, "code", "temperature_learning_reset_failed")
            await _reply(writer, 409 if code == "stale_runtime" else 503,
                         _error(code, exc))
            return True
        await _reply(writer, 202, receipt)
        return True

    if request.method == "POST" and path == "/v1/display/captures":
        body = await _json_body(request, stream)
        receipt = native.display_capture_request(
            body.get("capture_id"), body.get("expected_runtime"))
        await _reply(writer, 202, receipt)
        return True

    capture_prefix = "/v1/display/captures/"

    if path.startswith(capture_prefix):
        suffix = path[len(capture_prefix):]
        parts = suffix.split("/", 1)
        capture_id = parts[0]
        tail = parts[1] if len(parts) == 2 else ""
        if request.method == "GET" and tail == "":
            await _reply(writer, 200, native.display_capture_status(
                capture_id, query.get("expected_runtime")))
            return True
        if request.method == "GET" and tail == "range":
            raw_offset, raw_length = query.get("offset"), query.get("length")
            if not isinstance(raw_offset, str) or not raw_offset.isdigit() or \
                    not isinstance(raw_length, str) or not raw_length.isdigit():
                raise ProtocolError("display capture offset and length must be nonnegative integers")
            page = native.display_capture_read(
                capture_id, query.get("expected_runtime"),
                int(raw_offset), int(raw_length))
            payload = page.pop("bytes", b"")
            page["data_base64"] = ubinascii.b2a_base64(payload).strip().decode("ascii")
            await _reply(writer, 200, page)
            return True
        if request.method == "POST" and tail == "release":
            body = await _json_body(request, stream)
            await _reply(writer, 200, native.display_capture_release(
                capture_id, body.get("expected_runtime")))
            return True
    return False
