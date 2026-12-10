"""Board-hosted dashboard and authenticated workspace control API."""
try:
    import uasyncio as asyncio
except ImportError:
    import asyncio
import json
import time
try:
    from . import release_assets as _release_assets
    from .browser_source_refs import APP_SOURCE_REFS
    from .source_catalog import BROWSER_ASSETS, browser_storage_name
except ImportError:
    import release_assets as _release_assets
    from browser_source_refs import APP_SOURCE_REFS
    from source_catalog import BROWSER_ASSETS, browser_storage_name
try:
    import ota_upload
except ImportError:
    from . import ota_upload
try:
    import ubinascii
except ImportError:
    import binascii as ubinascii

try:
    from http_server import (HTTPServer, send_response, send_stream_response,
                             wait_for)
except ImportError:
    from .http_server import (HTTPServer, send_response, send_stream_response,
                              wait_for)


try:
    from .connection_core import (
        BODY_TIMEOUT_MS,
        CLOSE_TIMEOUT_MS,
        JSON_RESPONSE_CHUNK_BYTES,
        MAX_BODY_BYTES,
        MAX_CONNECTIONS,
        MAX_CONTROL_BODY_BYTES,
        MAX_RECIPE_BODY_BYTES,
        MAX_SCALE_ACTION_BODY_BYTES,
        MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS,
        MAX_SHOT_PAGE_ITEMS,
        MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS,
        MAX_SHOT_QUERY_OFFSET,
        MAX_SHOT_RECORDING_CHUNK_BYTES,
        MAX_SHOT_RECORDING_COLUMNS_PAGE_ITEMS,
        MAX_SHOT_RECORDING_PAGE_BYTES,
        MAX_SHOT_RECORDING_PAGE_ITEMS,
        MAX_SHOT_SAMPLE_PAGE_ITEMS,
        MAX_SHOT_SCALE_EVENT_PAGE_ITEMS,
        MAX_TASK_VIEW_BODY_BYTES,
        MAX_WAKE_CONFIG_BODY_BYTES,
        MAX_WORKSPACE_BODY_BYTES,
        ProtocolError,
        REQUEST_TIMEOUT_MS,
        SHOT_QUERY_TIMEOUT_MS,
        SHOT_RECORDING_BUFFER_BYTES,
        SHOT_RECORDING_GZIP_BATCH_BYTES,
        SHOT_RECORDING_GZIP_BATCH_MAX_BYTES,
        SHOT_RECORDING_PRESSURE_COLUMNS,
        SHOT_RECORDING_SAMPLE_COLUMNS,
        SHOT_RECORDING_SCALE_COLUMNS,
        SHOT_RECORDING_THERMAL_COLUMNS,
        SHOT_RECORDING_TIMEOUT_MS,
        ShotQueryError,
        WRITE_TIMEOUT_MS,
        _CORS,
        _accepts_gzip,
        _error,
        _is_shot_read_path,
        _json_body,
        _query,
        _reply,
        token_matches
    )
    from .connection_state import (
        _LIVE_DATA_PLANE_FIELDS,
        _LIVE_MACHINE_FIELDS,
        _LIVE_SCALE_BREW_TIMER_FIELDS,
        _LIVE_SCALE_CANDIDATE_FIELDS,
        _LIVE_SCALE_DEVICE_FIELDS,
        _LIVE_SCALE_FIELDS,
        _browser_chart_trace,
        _browser_pump_strength,
        _browser_task_view,
        _graph_cursor_parse,
        _graph_payload,
        _live_scale_json_value,
        _live_state_json_value,
        _pump_percent,
        _trace_byte
    )
    from .connection_shots import (
        _record_shot_job_timing,
        _require_shot_store,
        _shot_page_args,
        _shot_query_response,
        _shot_recording_response,
        _valid_pump_strength_scope,
        _valid_shot_id,
        _wait_recording_job,
        _wait_shot_job
    )
    from .connection_waits import (
        _configuration_error_status,
        _elapsed_ms,
        _monotonic_ms,
        _new_threadsafe_flag,
        _sleep_ms,
        _wait_config_job,
        _wait_control_owner_request,
        _wait_for_flag
    )
    from .connection_routes_machine import (
        _handle_public_machine_routes
    )
    from .connection_routes_shots import (
        _handle_public_shot_routes
    )
    from .connection_routes_control import (
        _handle_public_control_routes
    )
    from .connection_routes_workspace import (
        _handle_authenticated_workspace_routes
    )
    from .connection_routes_config import (
        _handle_public_config_routes, _handle_authenticated_config_routes
    )
    from .connection_routes_ops import (
        _handle_public_ops_routes, _handle_authenticated_ota_routes
    )
    from .coffee_control_flow_settings import normalize_target_flow_settings
except ImportError:
    from connection_core import (
        BODY_TIMEOUT_MS,
        CLOSE_TIMEOUT_MS,
        JSON_RESPONSE_CHUNK_BYTES,
        MAX_BODY_BYTES,
        MAX_CONNECTIONS,
        MAX_CONTROL_BODY_BYTES,
        MAX_RECIPE_BODY_BYTES,
        MAX_SCALE_ACTION_BODY_BYTES,
        MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS,
        MAX_SHOT_PAGE_ITEMS,
        MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS,
        MAX_SHOT_QUERY_OFFSET,
        MAX_SHOT_RECORDING_CHUNK_BYTES,
        MAX_SHOT_RECORDING_COLUMNS_PAGE_ITEMS,
        MAX_SHOT_RECORDING_PAGE_BYTES,
        MAX_SHOT_RECORDING_PAGE_ITEMS,
        MAX_SHOT_SAMPLE_PAGE_ITEMS,
        MAX_SHOT_SCALE_EVENT_PAGE_ITEMS,
        MAX_TASK_VIEW_BODY_BYTES,
        MAX_WAKE_CONFIG_BODY_BYTES,
        MAX_WORKSPACE_BODY_BYTES,
        ProtocolError,
        REQUEST_TIMEOUT_MS,
        SHOT_QUERY_TIMEOUT_MS,
        SHOT_RECORDING_BUFFER_BYTES,
        SHOT_RECORDING_GZIP_BATCH_BYTES,
        SHOT_RECORDING_GZIP_BATCH_MAX_BYTES,
        SHOT_RECORDING_PRESSURE_COLUMNS,
        SHOT_RECORDING_SAMPLE_COLUMNS,
        SHOT_RECORDING_SCALE_COLUMNS,
        SHOT_RECORDING_THERMAL_COLUMNS,
        SHOT_RECORDING_TIMEOUT_MS,
        ShotQueryError,
        WRITE_TIMEOUT_MS,
        _CORS,
        _accepts_gzip,
        _error,
        _is_shot_read_path,
        _json_body,
        _query,
        _reply,
        token_matches
    )
    from connection_state import (
        _LIVE_DATA_PLANE_FIELDS,
        _LIVE_MACHINE_FIELDS,
        _LIVE_SCALE_BREW_TIMER_FIELDS,
        _LIVE_SCALE_CANDIDATE_FIELDS,
        _LIVE_SCALE_DEVICE_FIELDS,
        _LIVE_SCALE_FIELDS,
        _browser_chart_trace,
        _browser_pump_strength,
        _browser_task_view,
        _graph_cursor_parse,
        _graph_payload,
        _live_scale_json_value,
        _live_state_json_value,
        _pump_percent,
        _trace_byte
    )
    from connection_shots import (
        _record_shot_job_timing,
        _require_shot_store,
        _shot_page_args,
        _shot_query_response,
        _shot_recording_response,
        _valid_pump_strength_scope,
        _valid_shot_id,
        _wait_recording_job,
        _wait_shot_job
    )
    from connection_waits import (
        _configuration_error_status,
        _elapsed_ms,
        _monotonic_ms,
        _new_threadsafe_flag,
        _sleep_ms,
        _wait_config_job,
        _wait_control_owner_request,
        _wait_for_flag
    )
    from connection_routes_machine import (
        _handle_public_machine_routes
    )
    from connection_routes_shots import (
        _handle_public_shot_routes
    )
    from connection_routes_control import (
        _handle_public_control_routes
    )
    from connection_routes_workspace import (
        _handle_authenticated_workspace_routes
    )
    from connection_routes_config import (
        _handle_public_config_routes, _handle_authenticated_config_routes
    )
    from connection_routes_ops import (
        _handle_public_ops_routes, _handle_authenticated_ota_routes
    )
    from coffee_control_flow_settings import normalize_target_flow_settings

_SERVER = None
_SERVER_STATE = None
UI_ROOT = None
_UI_ASSETS = {"/" + asset[0]: asset for asset in BROWSER_ASSETS}
_UI_ASSETS["/"] = _UI_ASSETS["/index.html"]
for _source_file in APP_SOURCE_REFS:
    _UI_ASSETS["/" + _source_file] = (
        _source_file, "application/javascript; charset=utf-8", "deflate")

async def _serve_ui_asset(writer, path, ui_root):
    asset = _UI_ASSETS.get(path)
    if asset is None:
        return False
    filename, content_type = asset[:2]
    encoding = asset[2] if len(asset) > 2 and ui_root is None else None
    source = None
    try:
        source = (_release_assets.open_asset("browser/" + browser_storage_name(asset))
                  if ui_root is None else open(ui_root + "/" + filename, "rb"))
        source.seek(0, 2)
        size = source.tell()
        source.seek(0)
    except OSError:
        try:
            if source is not None:
                source.close()
        except Exception:
            pass
        await _reply(writer, 503, _error("ui_unavailable",
                                         "dashboard asset is unavailable"))
        return True
    try:
        extra_headers = ("Cache-Control: no-store",)
        if encoding:
            extra_headers += ("Content-Encoding: " + encoding,)
        await send_stream_response(
            writer, 200, source, size, content_type=content_type,
            extra_headers=extra_headers,
            timeout_ms=WRITE_TIMEOUT_MS, chunk_bytes=1024)
    finally:
        source.close()
    return True

async def _application(request, stream, writer, token, native, state_provider,
                       workspace=None, ui_root=UI_ROOT, brew_temperature=None,
                       live_state_provider=None, task_view=None,
                       wake_service=None, machine_power_service=None,
                       control_service=None, scale_service=None,
                       display_ui=None, preferences_service=None):
    path, query = _query(request.path)
    if request.method == "OPTIONS":
        await _reply(writer, 200, {"ok": True})
        return
    if request.method == "GET" and await _serve_ui_asset(writer, path, ui_root):
        return
    try:
        if await _handle_public_machine_routes(
                request, stream, writer, path, query, native, state_provider,
                live_state_provider, task_view, wake_service,
                machine_power_service, control_service, preferences_service):
            return
        if await _handle_public_shot_routes(
                request, stream, writer, path, query, native, scale_service,
                _SERVER):
            return
        if await _handle_public_control_routes(
                request, stream, writer, path, control_service,
                machine_power_service):
            return
        if await _handle_public_config_routes(
                request, stream, writer, path, native, state_provider,
                workspace, brew_temperature, _SERVER_STATE):
            return
        if await _handle_public_ops_routes(request, stream, writer, path, native):
            return

        authorization = request.headers.get("authorization", "")
        provided = authorization[7:] if authorization.startswith("Bearer ") else ""
        if not token_matches(token, provided):
            await _reply(writer, 401, _error("unauthorized", "authentication required"))
            return
        if await _handle_authenticated_workspace_routes(
                request, stream, writer, path, query, workspace):
            return
        if await _handle_authenticated_config_routes(
                request, stream, writer, path, query, native, brew_temperature):
            return
        if await _handle_authenticated_ota_routes(
                request, stream, writer, path, query, native):
            return
        if request.method not in ("GET", "PUT", "POST"):
            await _reply(writer, 405, _error("method_not_allowed", "unsupported method"))
            return
        await _reply(writer, 404, _error("not_found", "unknown typed controller route"))
    except ProtocolError as exc:
        await _reply(writer, 400, _error("invalid_request", exc))
    except (ValueError, TypeError) as exc:
        await _reply(writer, 400, _error("invalid_request", exc))
    except Exception as exc:
        code = getattr(exc, "code", "controller_error")
        status = 400 if code in ("invalid_display_capture_id",
                                 "invalid_display_capture_range",
                                 "invalid_client_id", "invalid_request_id",
                                 "invalid_runtime", "invalid_revision",
                                 "invalid_enabled", "invalid_target",
                                 "invalid_setting", "invalid_settings") else \
            409 if code in ("stale_runtime", "stale_revision", "settings_busy",
                            "display_capture_busy",
                            "display_capture_not_ready",
                            "display_capture_not_found",
                            "display_capture_id_mismatch",
                            "request_id_conflict", "manual_signal_conflict",
                            "override_conflict", "descriptor_conflict",
                            "service_capacity") else 503
        await _reply(writer, status, _error(code, exc))

async def serve(token, native, state_provider, workspace=None,
                host="0.0.0.0", port=80, ui_root=UI_ROOT,
                brew_temperature=None, live_state_provider=None,
                task_view=None, wake_service=None,
                machine_power_service=None, control_service=None,
                scale_service=None, display_ui=None,
                preferences_service=None):
    global _SERVER, _SERVER_STATE

    async def application(request, stream, writer):
        await _application(request, stream, writer, token, native, state_provider,
                           workspace, ui_root, brew_temperature,
                           live_state_provider, task_view, wake_service,
                           machine_power_service,
                           control_service=control_service,
                           scale_service=scale_service,
                           display_ui=display_ui,
                           preferences_service=preferences_service)

    _SERVER_STATE = HTTPServer(
        application, max_connections=MAX_CONNECTIONS,
        handshake_timeout_ms=REQUEST_TIMEOUT_MS,
        write_timeout_ms=WRITE_TIMEOUT_MS,
        close_timeout_ms=CLOSE_TIMEOUT_MS,
        max_line=1024, max_headers=24, max_header_bytes=4096)
    _SERVER = await _SERVER_STATE.start(host, port)
    return _SERVER

def server_ready():
    return _SERVER is not None and _SERVER_STATE is not None
