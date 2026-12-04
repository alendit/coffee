"""Route limits, protocol errors, authentication, and HTTP helpers."""

import json

try:
    from .http_server import (
        send_response,
        wait_for
    )
except ImportError:
    from http_server import (
        send_response,
        wait_for
    )

MAX_BODY_BYTES = 512
MAX_CONTROL_BODY_BYTES = 1024
MAX_SCALE_ACTION_BODY_BYTES = 512
MAX_TASK_VIEW_BODY_BYTES = 512
MAX_RECIPE_BODY_BYTES = 32768
MAX_WAKE_CONFIG_BODY_BYTES = 640
MAX_WORKSPACE_BODY_BYTES = 32768
# Drain socket writes in chunks without limiting the complete JSON response.
JSON_RESPONSE_CHUNK_BYTES = 16384
MAX_SHOT_PAGE_ITEMS = 8
MAX_SHOT_SAMPLE_PAGE_ITEMS = 16
MAX_SHOT_SCALE_EVENT_PAGE_ITEMS = 16
MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS = 16
MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS = 4
MAX_SHOT_RECORDING_PAGE_ITEMS = 80
MAX_SHOT_RECORDING_COLUMNS_PAGE_ITEMS = 256
MAX_SHOT_RECORDING_PAGE_BYTES = 32 * 1024
MAX_SHOT_RECORDING_CHUNK_BYTES = 4096
SHOT_RECORDING_GZIP_BATCH_BYTES = 8 * 1024
# Threshold plus one full raw page and a small DEFLATE framing allowance.
SHOT_RECORDING_GZIP_BATCH_MAX_BYTES = \
    SHOT_RECORDING_GZIP_BATCH_BYTES + MAX_SHOT_RECORDING_PAGE_BYTES + 1024
SHOT_RECORDING_SAMPLE_COLUMNS = (
    "sample_index", "interval_start_us", "interval_end_us", "cycle_count",
    "temperature_mean_c", "display_offset_c", "temperature_observations",
    "heat_percent", "heater_observations", "pump_strength_percent",
    "quality_flags",
)
SHOT_RECORDING_THERMAL_COLUMNS = (
    "trace_index", "at_us", "phase", "close_reason", "lost_before",
    "sensor_temperature_milli_c", "display_offset_milli_c",
    "heater_request_permille", "heater_actual_permille", "heater_owner_id",
    "pump_on", "valve_on", "path_owner_id", "reported_output_flow_cg_s",
    "reported_output_flow_at_us", "reported_output_flow_source",
    "pump_inlet_estimate_milli_g_s", "pump_inlet_estimate_at_us",
    "pump_inlet_estimate_source", "water_load_milli_g_s", "water_load_source",
)
SHOT_RECORDING_SCALE_COLUMNS = {
    "sample": (
        "event_sequence", "received_us", "connection_generation",
        "scale_sequence", "address_type", "address", "quality_flags",
        "loss_first_received_us", "loss_last_received_us", "weight_cg",
        "filtered_weight_cg", "reported_flow_cg_s", "scale_timer_ms",
        "display_unit_code", "battery_percent", "smoothing", "raw_byte_18",
    ),
    "quality": (
        "event_sequence", "received_us", "connection_generation",
        "scale_sequence", "address_type", "address", "quality_flags",
        "loss_first_received_us", "loss_last_received_us", "reason", "count",
        "request_id", "detail_status",
    ),
}
SHOT_RECORDING_PRESSURE_COLUMNS = {
    "sample": (
        "event_sequence", "received_us", "generation", "sequence",
        "quality_flags", "pressure_valid", "adc_code", "sensor_voltage_uv",
        "raw_pressure_millibar", "filtered_pressure_millibar",
        "calibration_version", "has_filtered_pressure",
    ),
    "quality": (
        "event_sequence", "received_us", "generation", "sequence",
        "quality_flags", "reason", "count", "loss_first_received_us",
        "loss_last_received_us", "calibration_version",
    ),
}
MAX_SHOT_QUERY_OFFSET = 100000
SHOT_QUERY_TIMEOUT_MS = 5000
SHOT_RECORDING_TIMEOUT_MS = 10000
SHOT_RECORDING_BUFFER_BYTES = MAX_SHOT_RECORDING_PAGE_BYTES + 4096
BODY_TIMEOUT_MS = 5000
REQUEST_TIMEOUT_MS = 10000
WRITE_TIMEOUT_MS = 5000
CLOSE_TIMEOUT_MS = 1000
MAX_CONNECTIONS = 8

_CORS = (
    "Access-Control-Allow-Origin: *",
    "Access-Control-Allow-Headers: Authorization, Content-Type, X-OTA-Offset",
    "Access-Control-Allow-Methods: GET, POST, PUT, OPTIONS",
    "Access-Control-Max-Age: 600",
)

class ProtocolError(Exception):
    pass

class ShotQueryError(Exception):
    def __init__(self, code, message, status=503):
        self.code, self.status = code, status
        self.message = message
        self.args = (message,)

    def __str__(self):
        return self.message

def token_matches(expected, provided):
    if not isinstance(expected, str) or not isinstance(provided, str) or \
            not expected or len(expected) != len(provided):
        return False
    difference = 0
    for left, right in zip(expected, provided):
        difference |= ord(left) ^ ord(right)
    return difference == 0

def _query(path):
    if "?" not in path:
        return path, {}
    path, raw = path.split("?", 1)
    values = {}
    for item in raw.split("&"):
        if "=" not in item:
            continue
        key, value = item.split("=", 1)
        values[key] = value
    return path, values

async def _json_body(request, stream, max_bytes=MAX_BODY_BYTES):
    raw_length = request.headers.get("content-length")
    if raw_length is None:
        raise ProtocolError("Content-Length is required")
    try:
        length = int(raw_length)
    except ValueError:
        raise ProtocolError("invalid Content-Length")
    if length < 1 or length > max_bytes:
        raise ProtocolError("request body exceeds the configured limit")
    try:
        payload = await wait_for(stream.readexactly(length), BODY_TIMEOUT_MS)
    except Exception:
        raise ProtocolError("request body was incomplete or timed out")
    try:
        value = json.loads(payload.decode("utf-8"))
    except Exception:
        raise ProtocolError("request body must be valid JSON")
    if not isinstance(value, dict):
        raise ProtocolError("request body must be a JSON object")
    return value

async def _reply(writer, status, value):
    body = json.dumps(value).encode("utf-8")
    await send_response(writer, status, body,
                        content_type="application/json; charset=utf-8",
                        extra_headers=_CORS, timeout_ms=WRITE_TIMEOUT_MS,
                        chunk_bytes=JSON_RESPONSE_CHUNK_BYTES)

def _error(code, message):
    return {"error": {"code": code, "message": str(message)[:160]}}

def _accepts_gzip(value):
    if not isinstance(value, str):
        return False
    gzip_quality = None
    wildcard_quality = None
    for item in value.split(","):
        parts = item.split(";")
        coding = parts[0].strip().lower()
        if not coding:
            continue
        quality = 1.0
        for parameter in parts[1:]:
            name, separator, parameter_value = parameter.partition("=")
            if separator and name.strip().lower() == "q":
                try:
                    quality = float(parameter_value.strip())
                except (TypeError, ValueError):
                    quality = 0.0
                if quality < 0.0 or quality > 1.0:
                    quality = 0.0
                break
        if coding == "gzip":
            gzip_quality = quality
        elif coding == "*":
            wildcard_quality = quality
    if gzip_quality is not None:
        return gzip_quality > 0.0
    return wildcard_quality is not None and wildcard_quality > 0.0

def _public_typed_route(method, path):
    # Ordinary dashboard controls are available without a workspace credential.
    if method == "GET" and (path in ("/v1/state", "/v1/config", "/v1/logs",
                                     "/v1/health", "/v1/task-view",
                                     "/v1/graph-settings", "/v1/recipes",
                                     "/v1/pump-interface",
                                     "/v1/display/settings", "/v1/uart-capture",
                                     "/v1/flow-debug-capture") or
                            _is_shot_read_path(path) or
                            path.startswith("/v1/jobs/") or
                            path.startswith("/v1/config/jobs/") or
                            path.startswith("/v1/commands/")):
        return True
    return (method == "GET" and path.startswith("/v1/scale/requests/")) or \
        (method == "PUT" and _is_shot_review_path(path)) or \
        (method == "GET" and path.startswith("/v1/recipes/jobs/")) or \
        (method == "POST" and path == "/v1/recipes") or \
        (method == "POST" and path == "/v1/scale/actions") or \
        (method == "PUT" and path in ("/v1/config", "/v1/wake", "/v1/power",
                                       "/v1/graph-settings",
                                       "/v1/pump-interface",
                                       "/v1/display/settings", "/v1/uart-capture",
                                       "/v1/flow-debug-capture")) or \
        (method == "GET" and path in ("/v1/control", "/v1/auto-stop",
                                       "/v1/auto-flow", "/v1/wake",
                                       "/v1/power")) or \
        (method == "POST" and path in ("/v1/logs/range", "/v1/commands",
                                        "/v1/control", "/v1/auto-stop",
                                        "/v1/auto-flow",
                                        "/v1/auto-flow/calibration",
                                        "/v1/task-view/actions", "/v1/wake",
                                        "/v1/power/activity"))

def _is_shot_review_path(path):
    return path.startswith("/v1/shots/") and path.endswith("/review") and path.count("/") == 4

def _is_shot_read_path(path):
    prefix = "/v1/shots/"
    if path == "/v1/shots":
        return True
    if not path.startswith(prefix):
        return False
    parts = path[len(prefix):].split("/")
    return len(parts) == 1 or len(parts) == 2 and parts[1] in (
        "samples", "recording", "scale-events", "flow-debug", "review")
