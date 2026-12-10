"""Workspace request and handle routes."""

try:
    from .connection_core import (
        MAX_WORKSPACE_BODY_BYTES,
        ProtocolError,
        _error,
        _json_body,
        _reply
    )
except ImportError:
    from connection_core import (
        MAX_WORKSPACE_BODY_BYTES,
        ProtocolError,
        _error,
        _json_body,
        _reply
    )

async def _handle_authenticated_workspace_routes(request, stream, writer, path, query,
                                   workspace):
    if request.method == "GET" and path == "/v1/discovery":
        if workspace is None:
            await _reply(writer, 503, _error("workspace_unavailable",
                                              "workspace runtime is unavailable"))
            return True
        await _reply(writer, 200, {
            "protocol": "coffee-controller-connection-v1",
            "workspace_id": workspace.workspace_id,
            "runtime_id": workspace.runtime_id,
            "language": {"name": "Python", "runtime": "MicroPython 1.27.0"},
            "capabilities": ["eval", "contexts", "bounded-inspect",
                             "request-journal", "workspace-framework",
                             "source-slices", "display-capture",
                             "stop-at-output", "target-flow-control",
                             "pump-interface-selection"],
            "pump_interface": {
                "status": "GET /v1/pump-interface",
                "select": "PUT /v1/pump-interface",
                "modes": ["uart", "i2c"],
                "request_fields": ["mode", "expected_idle_generation"],
                "persistence": "stored across controller restarts",
                "activation": "explicit while the machine is idle and no shot is active",
                "status_semantics": "selected_interface_mode is the saved preference; interface_mode is the last protocol-confirmed active interface",
            },
            "output_stop": {
                "status": "GET /v1/auto-stop",
                "update": "POST /v1/auto-stop",
                "target_unit": "g",
                "target_basis": "native baseline-relative shot weight delta",
                "enabled_default": True,
                "activation_timing": "next observed shot after idle",
                "disable_timing": "immediate after the settings save is applied",
                "settings_persistence":
                    "stored across restarts; defaults used when no record exists",
                "update_receipt":
                    "202 pending until settings are saved and applied; GET status includes request state",
                "request_fields": ["runtime_id", "client_id", "request_id",
                                   "expected_revision", "enabled", "runout_g",
                                   "delay_ms"],
            },
            "target_flow": {
                "status": "GET /v1/auto-flow",
                "update": "POST /v1/auto-flow",
                "calibration": "POST /v1/auto-flow/calibration",
                "target_unit": "g/s",
                "target_basis": "selected recipe target_output_g / target_time_s",
                "enabled_default": True,
                "delay_default_ms": 2750,
                "calibration_drive_percent": [10, 20, 30, 40, 50, 60, 70, 80, 90, 100],
                "activation_timing": "after bloom, handoff starts at the configured pressure or when fresh reported scale flow reaches the recipe target; pressure handoff does not wait for cup onset",
                "disable_timing": "immediate; manual override retains priority",
                "settings_persistence":
                    "stored across restarts; defaults used when no record exists",
                "update_receipt":
                    "result.native_state=accepted means the native settings changed. 202/result.state=pending means the NVS save is queued; requests end as saved, failed or unknown, and unknown outcomes are not replayed.",
                "request_fields": ["runtime_id", "client_id", "request_id",
                                   "expected_revision", "enabled", "delay_ms",
                                   "drive_exponent",
                                   "pressure_coefficient_per_bar",
                                   "delay_learning_rate",
                                   "log_flow_observation_noise_sd",
                                   "learning_window_shots",
                                   "max_pressure_mbar",
                                   "handoff_pressure_mbar",
                                   "flow_curve_cg_s",
                                   "pressure_curve_mbar"],
                "calibration_request_fields": ["runtime_id", "client_id",
                                               "request_id", "kind"],
            },
            "limits": dict(workspace.limits),
            "code_mode": {
                "protocol": "coffee-workspace-code-v1",
                "submit": "/v1/workspace/requests",
                "jobs": "/v1/workspace/jobs/<job_id>",
                "requests": "/v1/workspace/requests/<request_id>",
                "results": "/v1/workspace/results/<handle>",
                "max_code_bytes": 4096,
                "asynchronous": True,
                "cancellation": False,
            },
            "framework": workspace.framework.describe(),
            "display_capture": {
                "request": "POST /v1/display/captures",
                "status": "GET /v1/display/captures/<capture_id>?expected_runtime=...",
                "read": "GET /v1/display/captures/<capture_id>/range?expected_runtime=...&offset=...&length=...",
                "release": "POST /v1/display/captures/<capture_id>/release",
                "pixel_format": "rgb888",
                "default_rotation": 1,
                "width": 320,
                "height": 240,
                "orientations": [
                    {"rotation": 0, "width": 240, "height": 320},
                    {"rotation": 1, "width": 320, "height": 240},
                    {"rotation": 2, "width": 240, "height": 320},
                    {"rotation": 3, "width": 320, "height": 240}],
                "maximum_frame_bytes": 230400,
                "maximum_read_bytes": 4096,
                "authenticated": True,
            },
            "ui_entrypoints": [{"id": "browser", "title": "Coffee dashboard",
                                "provider": "browser"}],
            "workspace_health": workspace.status(),
        })
        return True

    if request.method == "POST" and path == "/v1/workspace/requests":
        if workspace is None:
            await _reply(writer, 503, _error("workspace_unavailable",
                                              "workspace runtime is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_WORKSPACE_BODY_BYTES)
        try:
            receipt = workspace.submit(
                body.get("request_id"), body.get("code"),
                body.get("context_id", "default"), body.get("expected_runtime"))
        except Exception as exc:
            code = getattr(exc, "code", "invalid_workspace_request")
            status = 429 if code in ("queue_full", "busy", "job_limit") else \
                (409 if code == "stale_runtime" else 400)
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 202, receipt)
        return True

    if request.method == "GET" and path.startswith("/v1/workspace/jobs/"):
        if workspace is None:
            await _reply(writer, 503, _error("workspace_unavailable",
                                              "workspace runtime is unavailable"))
            return True
        raw_id = path[len("/v1/workspace/jobs/"):]
        if not raw_id.isdigit():
            raise ProtocolError("workspace job id must be an integer")
        await _reply(writer, 200, workspace.job(int(raw_id)))
        return True

    if request.method == "GET" and path.startswith("/v1/workspace/requests/"):
        if workspace is None:
            await _reply(writer, 503, _error("workspace_unavailable",
                                              "workspace runtime is unavailable"))
            return True
        expected_runtime = query.get("runtime_id")
        await _reply(writer, 200, workspace.reconcile(
            path[len("/v1/workspace/requests/"):], expected_runtime))
        return True

    if request.method == "GET" and path.startswith("/v1/workspace/results/"):
        if workspace is None:
            await _reply(writer, 503, _error("workspace_unavailable",
                                              "workspace runtime is unavailable"))
            return True
        handle = path[len("/v1/workspace/results/"):]
        await _reply(writer, 200, workspace.inspect(
            handle, int(query.get("max_chars", 512))))
        return True
    return False
