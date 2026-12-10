"""Control, auto-stop, and target-flow routes."""

try:
    from .coffee_control_flow_settings import (
        normalize_target_flow_settings
    )
except ImportError:
    from coffee_control_flow_settings import (
        normalize_target_flow_settings
    )

try:
    from .connection_core import (
        MAX_CONTROL_BODY_BYTES,
        _error,
        _json_body,
        _reply
    )
except ImportError:
    from connection_core import (
        MAX_CONTROL_BODY_BYTES,
        _error,
        _json_body,
        _reply
    )

try:
    from .connection_waits import (
        _wait_control_owner_request
    )
except ImportError:
    from connection_waits import (
        _wait_control_owner_request
    )

async def _handle_public_control_routes(request, stream, writer, path, control_service,
                                 machine_power_service):
    if request.method == "GET" and path == "/v1/control":
        if control_service is None:
            await _reply(writer, 503, _error(
                "control_service_unavailable",
                "manual control service is unavailable"))
            return True
        try:
            submit = getattr(control_service, "submit_manual_snapshot", None)
            if callable(submit):
                pending = submit()
                result = await _wait_control_owner_request(
                    control_service, pending)
            else:
                result = control_service.manual_snapshot()
        except Exception as exc:
            await _reply(writer, 503, _error(
                getattr(exc, "code", "control_service_unavailable"), exc))
            return True
        await _reply(writer, 200, result)
        return True

    if request.method == "POST" and path == "/v1/control":
        if control_service is None:
            await _reply(writer, 503, _error(
                "control_service_unavailable",
                "manual control service is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        action = {"action": body.get("action"),
                  "signal": body.get("signal"),
                  "value": body.get("value")}
        try:
            submit = getattr(control_service, "submit_manual_command", None)
            if callable(submit):
                pending = submit(body.get("runtime_id"),
                    body.get("client_id"), body.get("request_id"), action)
                result = await _wait_control_owner_request(
                    control_service, pending)
            else:
                result = control_service.manual_command(
                    body.get("runtime_id"), body.get("client_id"),
                    body.get("request_id"), action)
        except Exception as exc:
            code = getattr(exc, "code", "manual_control_failed")
            status = 409 if code in ("stale_runtime", "request_id_conflict",
                                     "manual_signal_conflict",
                                     "override_conflict", "descriptor_conflict",
                                     "service_capacity") else \
                503 if code in ("native_control_unavailable",
                                "service_busy",
                                "service_request_failed", "open_failed",
                                "renew_failed", "close_failed",
                                "manual_control_unknown") else 400
            await _reply(writer, status, _error(code, exc))
            return True
        if machine_power_service is not None:
            try:
                machine_power_service.note_interaction(
                    body.get("runtime_id"), "manual-control")
            except Exception:
                pass
        await _reply(writer, 200, result)
        return True

    if request.method == "GET" and path == "/v1/auto-stop":
        status = getattr(control_service, "output_stop_snapshot", None)
        if not callable(status):
            await _reply(writer, 503, _error(
                "output_stop_unavailable",
                "stop-at-output policy is unavailable"))
            return True
        await _reply(writer, 200, status())
        return True

    if request.method == "POST" and path == "/v1/auto-stop":
        if control_service is None:
            await _reply(writer, 503, _error(
                "output_stop_unavailable",
                "stop-at-output policy is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        expected = {"runtime_id", "client_id", "request_id",
                    "expected_revision", "enabled"}
        allowed = expected | {"runout_g", "delay_ms", "reset_learning"}
        if not isinstance(body, dict) or not expected.issubset(body) or \
                not set(body).issubset(allowed):
            await _reply(writer, 400, _error(
                "invalid_output_stop_request",
                "request must contain runtime, client, revision and enabled"))
            return True
        if "reset_learning" in body and type(body["reset_learning"]) is not bool:
            await _reply(writer, 400, _error(
                "invalid_reset_learning", "reset_learning must be a boolean"))
            return True
        if ("runout_g" in body and body["runout_g"] is None) or \
                ("delay_ms" in body and body["delay_ms"] is None):
            await _reply(writer, 400, _error(
                "invalid_output_stop_settings",
                "runout and delay must be numeric settings"))
            return True
        try:
            submit = getattr(control_service,
                             "submit_output_stop_update", None)
            if callable(submit):
                pending = submit(body.get("runtime_id"),
                    body.get("client_id"), body.get("request_id"),
                    body.get("expected_revision"), body.get("enabled"),
                    body.get("runout_g"), body.get("delay_ms"),
                    body.get("reset_learning", False))
                result = await _wait_control_owner_request(
                    control_service, pending)
            else:
                result = control_service.output_stop_update(
                    body.get("runtime_id"), body.get("client_id"),
                    body.get("request_id"), body.get("expected_revision"),
                    body.get("enabled"), body.get("runout_g"),
                    body.get("delay_ms"), body.get("reset_learning", False))
        except Exception as exc:
            code = getattr(exc, "code", "output_stop_update_failed")
            status = 409 if code in ("stale_runtime", "stale_revision",
                "request_id_conflict", "service_capacity",
                "output_stop_revision_exhausted",
                "output_stop_update_pending",
                "output_stop_settings_unknown") else \
                503 if code in ("output_stop_unavailable", "service_busy",
                                "control_request_pending",
                                "control_worker_unavailable",
                                "output_stop_update_unknown",
                                "output_stop_storage_unavailable",
                                "output_stop_storage_busy") else 400
            await _reply(writer, status, _error(code, exc))
            return True
        response_state = result.get("result", {}).get("state") \
            if isinstance(result, dict) and isinstance(
                result.get("result"), dict) else None
        await _reply(writer, 202 if response_state == "pending" else 200,
                     result)
        return True

    if request.method == "GET" and path == "/v1/auto-flow":
        status = getattr(control_service, "pump_flow_snapshot", None)
        if not callable(status):
            await _reply(writer, 503, _error(
                "pump_flow_unavailable",
                "automatic target-flow settings are unavailable"))
            return True
        try:
            result = status()
        except Exception as exc:
            code = getattr(exc, "code", "pump_flow_unavailable")
            await _reply(writer, 503, _error(code, exc))
            return True
        await _reply(writer, 200, result)
        return True

    if request.method == "POST" and path == "/v1/auto-flow":
        if control_service is None:
            await _reply(writer, 503, _error(
                "pump_flow_unavailable",
                "automatic target-flow settings are unavailable"))
            return True
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        expected = {"runtime_id", "client_id", "request_id",
                    "expected_revision", "settings"}
        if not isinstance(body, dict) or set(body) != expected:
            await _reply(writer, 400, _error(
                "invalid_target_flow_request",
                "request must contain runtime, client, revision and settings"))
            return True
        try:
            submit = getattr(control_service,
                             "submit_pump_flow_update", None)
            if callable(submit):
                pending = submit(body["runtime_id"], body["client_id"],
                    body["request_id"], body["expected_revision"],
                    body["settings"])
                result = await _wait_control_owner_request(
                    control_service, pending)
            else:
                # Older synchronous services have no queue admission step.
                try:
                    settings = normalize_target_flow_settings(body["settings"])
                except (TypeError, ValueError) as exc:
                    await _reply(writer, 400, _error("invalid_target_flow_settings", exc))
                    return True
                result = control_service.pump_flow_update(
                    body["runtime_id"], body["client_id"],
                    body["request_id"], body["expected_revision"],
                    settings)
        except Exception as exc:
            code = getattr(exc, "code", "pump_flow_update_failed")
            status = 409 if code in ("stale_runtime", "stale_revision",
                "request_id_conflict", "service_capacity",
                "pump_flow_revision_exhausted") else \
                503 if code in ("pump_flow_unavailable", "service_busy",
                                "control_request_pending",
                                "control_worker_unavailable",
                                "pump_flow_update_unknown") else 400
            await _reply(writer, status, _error(code, exc))
            return True
        result_state = result.get("result", {}).get("state") \
            if isinstance(result, dict) and isinstance(
                result.get("result"), dict) else None
        await _reply(writer, 202 if result_state == "pending" else 200,
                     result)
        return True

    if request.method == "POST" and \
            path == "/v1/auto-flow/calibration":
        submit = getattr(control_service,
                         "submit_pump_flow_calibration", None)
        if not callable(submit):
            await _reply(writer, 503, _error(
                "calibration_unavailable",
                "pump calibration owner is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        expected = {"runtime_id", "client_id", "request_id", "kind"}
        if not isinstance(body, dict) or set(body) != expected or \
                body.get("kind") not in ("flow", "pressure"):
            await _reply(writer, 400, _error(
                "invalid_calibration_request",
                "request requires runtime, client, request id and kind"))
            return True
        try:
            pending = submit(body["runtime_id"], body["client_id"],
                             body["request_id"], body["kind"])
            result = await _wait_control_owner_request(
                control_service, pending)
        except Exception as exc:
            code = getattr(exc, "code", "calibration_start_failed")
            status = 409 if code in ("stale_runtime", "request_id_conflict",
                "calibration_busy", "manual_signal_conflict",
                "override_conflict") else \
                503 if code in ("service_busy", "control_worker_unavailable",
                                "native_control_unavailable",
                                "calibration_unavailable") else 400
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 202, result)
        return True
    return False
