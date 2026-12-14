"""Shot and scale query routes."""

try:
    from .connection_core import (
        MAX_SCALE_ACTION_BODY_BYTES,
        MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS,
        MAX_SHOT_PAGE_ITEMS,
        MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS,
        MAX_SHOT_SAMPLE_PAGE_ITEMS,
        MAX_SHOT_SCALE_EVENT_PAGE_ITEMS,
        ProtocolError,
        _error,
        _is_shot_read_path,
        _is_shot_review_path,
        _json_body,
        _reply
    )
except ImportError:
    from connection_core import (
        MAX_SCALE_ACTION_BODY_BYTES,
        MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS,
        MAX_SHOT_PAGE_ITEMS,
        MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS,
        MAX_SHOT_SAMPLE_PAGE_ITEMS,
        MAX_SHOT_SCALE_EVENT_PAGE_ITEMS,
        ProtocolError,
        _error,
        _is_shot_read_path,
        _is_shot_review_path,
        _json_body,
        _reply
    )

try:
    from .connection_shots import (
        _shot_page_args,
        _shot_query_response,
        _shot_recording_response,
        _shot_statistics_page_args,
        _valid_shot_id
    )
except ImportError:
    from connection_shots import (
        _shot_page_args,
        _shot_query_response,
        _shot_recording_response,
        _shot_statistics_page_args,
        _valid_shot_id
    )

def _review_fields(body):
    scores = ("overall", "sweetness", "smoothness", "acidity")
    required = set(scores + ("revision", "notes"))
    if set(body) - {"modifier"} != required:
        raise ProtocolError("a complete shot review is required")
    revision, notes = body["revision"], body["notes"]
    if type(revision) is not int or not 0 <= revision < 0x7fffffff:
        raise ProtocolError("invalid review revision")
    if not isinstance(notes, str) or "\x00" in notes or len(notes.encode()) > 384:
        raise ProtocolError("notes must fit in 384 UTF-8 bytes and contain no NUL")
    half_points = []
    for key in scores:
        score = body[key]
        if score is not None:
            if (type(score) not in (int, float) or not 0 <= score <= 5 or
                    score * 2 != int(score * 2)):
                raise ProtocolError("ratings must be 0 to 5 in half-point steps")
            score = int(score * 2)
        half_points.append(score)
    fields = (revision,) + tuple(half_points) + (notes,)
    if "modifier" not in body:
        return fields
    modifier = body["modifier"]
    if modifier not in (None, "cappuccino", "americano", "milk", "sugar"):
        raise ProtocolError("unknown shot review modifier")
    return fields + (modifier,)

async def _handle_public_shot_routes(request, stream, writer, path, query, native,
                              scale_service, server):
    if (request.method == "GET" and _is_shot_read_path(path) or
            request.method == "PUT" and _is_shot_review_path(path)):
        if path == "/v1/shots":
            offset, limit = _shot_page_args(
                query, MAX_SHOT_PAGE_ITEMS, MAX_SHOT_PAGE_ITEMS)
            await _shot_query_response(writer, native, "shot_page",
                                       (offset, limit))
            return True
        if path == "/v1/shots/statistics":
            args = _shot_statistics_page_args(
                query, MAX_SHOT_PAGE_ITEMS, MAX_SHOT_PAGE_ITEMS)
            await _shot_query_response(writer, native,
                "shot_statistics_page", args)
            return True
        parts = path[len("/v1/shots/"):].split("/")
        shot_id = parts[0]
        if not _valid_shot_id(shot_id):
            raise ProtocolError("shot id must use lowercase letters, digits, - or _")
        if len(parts) == 1:
            await _shot_query_response(writer, native, "shot_detail", (shot_id,))
            return True
        if parts[1] == "review":
            args = (shot_id,)
            if request.method == "PUT":
                body = await _json_body(request, stream, 2560)
                args += _review_fields(body)
            await _shot_query_response(writer, native, "shot_review", args)
            return True
        if parts[1] == "recording":
            profile_value = query.get("profile")
            if profile_value not in (None, "0", "1"):
                raise ProtocolError("recording profile flag must be 0 or 1")
            format_value = query.get("format")
            if format_value not in (None, "columns"):
                raise ProtocolError("recording format must be columns")
            history = query.get("view") == "history"
            if history and format_value != "columns":
                raise ProtocolError("history requires columnar recordings")
            await _shot_recording_response(writer, native, shot_id,
                profile_value == "1",
                request.headers.get("accept-encoding", ""),
                format_value == "columns", server, history)
            return True
        if parts[1] == "scale-events":
            offset, limit = _shot_page_args(
                query, MAX_SHOT_SCALE_EVENT_PAGE_ITEMS,
                MAX_SHOT_SCALE_EVENT_PAGE_ITEMS)
            await _shot_query_response(writer, native,
                "shot_scale_events", (shot_id, offset, limit))
            return True
        if parts[1] == "pressure-events":
            offset, limit = _shot_page_args(
                query, MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS,
                MAX_SHOT_PRESSURE_EVENT_PAGE_ITEMS)
            await _shot_query_response(writer, native,
                "shot_pressure_events", (shot_id, offset, limit))
            return True
        if parts[1] == "flow-debug":
            offset, limit = _shot_page_args(query,
                MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS,
                MAX_SHOT_FLOW_DEBUG_PAGE_ITEMS)
            await _shot_query_response(writer, native,
                "shot_flow_debug_page", (shot_id, offset, limit), query.get("batch") == "1")
            return True
        offset, limit = _shot_page_args(
            query, MAX_SHOT_SAMPLE_PAGE_ITEMS,
            MAX_SHOT_SAMPLE_PAGE_ITEMS)
        await _shot_query_response(writer, native, "shot_samples",
                                   (shot_id, offset, limit))
        return True

    scale_request_prefix = "/v1/scale/requests/"

    if request.method == "GET" and path.startswith(scale_request_prefix):
        request_id = path[len(scale_request_prefix):]
        if "/" in request_id or set(query) != {"client_id", "runtime_id"}:
            raise ProtocolError("scale request identity is invalid")
        if scale_service is None:
            await _reply(writer, 503, _error("scale_unavailable",
                                              "scale service is unavailable"))
            return True
        try:
            receipt = scale_service.reconcile_action(
                query.get("runtime_id"), query.get("client_id"), request_id)
        except Exception as exc:
            code = getattr(exc, "code", "scale_reconcile_failed")
            status = 409 if code == "stale_runtime" else 400
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 200, receipt)
        return True

    if request.method == "POST" and path == "/v1/scale/actions":
        if scale_service is None:
            await _reply(writer, 503, _error("scale_unavailable",
                                              "scale service is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_SCALE_ACTION_BODY_BYTES)
        action = body.get("action")
        expected = {"runtime_id", "client_id", "request_id", "action"}
        if action == "select":
            expected.update(("candidate_id", "scan_generation"))
        if set(body) != expected:
            raise ProtocolError("scale action fields do not match the operation")
        try:
            receipt = scale_service.action(
                body.get("runtime_id"), body.get("client_id"),
                body.get("request_id"), action,
                body.get("candidate_id"), body.get("scan_generation"))
        except Exception as exc:
            code = getattr(exc, "code", "scale_action_failed")
            status = 409 if code in ("stale_runtime", "stale_candidate",
                                     "request_id_conflict", "service_capacity") \
                else 400 if code.startswith("invalid_") else 503
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 200, receipt)
        return True
    return False
