#!/usr/bin/env python3
"""Collect bounded controller CPU, HTTP, and display-render profiles."""
import argparse
import ast
import gzip
import http.client
import io
import json
import math
import os
from pathlib import Path
import re
import shlex
import statistics
import sys
import tempfile
import time
import textwrap
import uuid
from urllib.parse import urlsplit

try:
    from .workspace import DEFAULT_CONFIG, load_config
    from .workspace_client import WorkspaceClient
    from .workspace_connection import WorkspaceConnectionError
except ImportError:
    from workspace import DEFAULT_CONFIG, load_config
    from workspace_client import WorkspaceClient
    from workspace_connection import WorkspaceConnectionError


ROOT = Path(__file__).resolve().parents[1]
MAX_CODE_BYTES = 4096
PROFILE_CHUNK_CHARS = 700
MAX_RESPONSE_BYTES = 16384
RENDER_STATE_GLOBAL = "_coffee_perf_render_probe_state"
DEFAULT_RENDER_STATE = ROOT / ".local/profile-runtime-render-state.json"
DISPLAY_STATUS_FIELDS = (
    "display_awake", "display_power_reason", "display_renders",
    "display_skipped", "display_stale_skipped", "display_manual_wakes",
    "display_sleep_transitions", "display_wake_transitions",
    "display_last_sleep_us", "display_last_wake_us", "display_errors",
    "display_ui_errors", "display_ui_generation", "display_ui_command_count",
    "display_ui_last_publish_us", "display_render_last_us",
    "display_push_last_us", "display_render_max_us", "display_push_max_us",
)


class ProbeError(RuntimeError):
    pass


def _ensure_code_size(code):
    size = len(code.encode("utf-8"))
    if size > MAX_CODE_BYTES:
        raise ProbeError("generated workspace request is %d bytes; limit is %d" %
                         (size, MAX_CODE_BYTES))
    return code


def _workspace_function(name, body):
    """Keep helper names local; only explicit probe state enters globals()."""
    if not name.isidentifier():
        raise ProbeError("invalid private workspace helper name")
    body = textwrap.dedent(body).strip("\n")
    code = "if %r in globals(): raise RuntimeError('probe helper collision')\n" % name
    code += "def %s():\n" % name
    code += "\n".join("    " + line if line else "" for line in body.splitlines())
    code += "\ntry:\n    %s()\nfinally:\n    del %s" % (name, name)
    return _ensure_code_size(code)


def _safe_text(value, token=None):
    rendered = str(value)
    if token:
        rendered = rendered.replace(token, "[redacted]")
        rendered = rendered.replace("Bearer " + token, "Bearer [redacted]")
    return rendered[:240]


def _completed_reconciled_job(client, request_id, deadline):
    receipt = client.reconcile(request_id)
    if not isinstance(receipt, dict) or receipt.get("status") != "recorded":
        raise ProbeError("workspace outcome is unknown; request %s was not reconciled" %
                         request_id)
    job = receipt.get("job") or {}
    job_id = job.get("job_id") or receipt.get("job_id")
    if job.get("state") == "completed":
        result = job.get("result")
    elif isinstance(job_id, int) and not isinstance(job_id, bool):
        result = None
        while time.monotonic() < deadline:
            try:
                current = client.connection.request(
                    "GET", "/v1/workspace/jobs/%d" % job_id)
            except WorkspaceConnectionError as exc:
                if getattr(exc, "code", None) == "busy":
                    time.sleep(0.05)
                    continue
                raise ProbeError("admitted request %s is still unknown: %s" %
                                 (request_id, _safe_text(exc)))
            if current.get("request_id") not in (None, request_id):
                raise ProbeError("reconciled job identity does not match %s" % request_id)
            if current.get("state") == "completed":
                result = current.get("result")
                break
            if current.get("state") not in ("queued", "running"):
                raise ProbeError("reconciled request %s has state %s" %
                                 (request_id, current.get("state")))
            time.sleep(0.05)
    else:
        raise ProbeError("request %s was recorded without a usable job" % request_id)
    if not isinstance(result, dict):
        raise ProbeError("request %s completed without a result" % request_id)
    result = dict(result)
    result.update({"request_id": request_id,
                   "runtime_id": client.hello.get("runtime_id")})
    return result


def execute_code(client, code):
    """Submit once, reconcile the same request after ambiguity, never replay."""
    _ensure_code_size(code)
    request_ids = []
    try:
        result = client.execute(code, on_request_id=request_ids.append)
    except WorkspaceConnectionError as exc:
        if getattr(exc, "code", None) != "unknown_outcome":
            raise
        request_id = getattr(exc, "request_id", None) or (
            request_ids[-1] if request_ids else None)
        if not request_id:
            raise ProbeError("workspace execution outcome is unknown without a request id")
        result = _completed_reconciled_job(
            client, request_id, time.monotonic() +
            min(15, max(5, client.execution_timeout)))
    if not isinstance(result, dict):
        raise ProbeError("workspace returned an invalid job result")
    if result.get("output_truncated") is True:
        raise ProbeError("workspace response was truncated; no partial probe data accepted")
    if result.get("status") == "error":
        error = result.get("error") or {}
        raise ProbeError(_safe_text(error.get("message") or error.get("code") or
                                    "workspace probe failed"))
    if not isinstance(result.get("output"), str):
        raise ProbeError("workspace response did not include probe output")
    return result


def _target_profile_capture_code(variable, append=False, display=False):
    if not variable.isidentifier():
        raise ProbeError("invalid private workspace probe name")
    owner = variable.replace("_coffee_perf_cpu_", "")
    if append:
        body = """
        _p = globals().get(%r)
        if not isinstance(_p, dict) or _p.get("owner") != %r:
            raise RuntimeError("profile probe state mismatch")
        """ % (variable, owner)
    else:
        body = """
        if %r in globals():
            raise RuntimeError("profile probe name collision")
        globals()[%r] = {"owner": %r, "profiles": []}
        _p = globals()[%r]
        """ % (variable, variable, owner, variable)
    body = textwrap.dedent(body).strip("\n")
    capture = "    _sample=workspace.area(\"health\").runtime_profile()\n"
    if display:
        capture += ("    import coffee_uart\n"
                    "    _sample['display']=coffee_uart.display_profile()\n"
                    "    _sample['display_identity']=workspace.area('display').ui_status()\n")
    body += (
        "\ntry:\n"
        + capture +
        "except Exception as _exc:\n"
        "    _sample={\"ok\":False,\"error\":type(_exc).__name__}\n"
        "_encoded=repr(_sample)\n"
        "_index=len(_p[\"profiles\"])\n"
        "_meta={\"status\":\"captured\",\"index\":_index,"
        "\"runtime_id\":_sample.get(\"runtime_id\"),\"chars\":len(_encoded),"
        "\"complete\":_sample.get(\"complete\"),"
        "\"baseline_only\":_sample.get(\"baseline_only\"),"
        "\"interval_us\":_sample.get(\"interval_us\"),"
        "\"sampled_at_us\":_sample.get(\"sampled_at_us\")}\n"
        "_p[\"profiles\"].append(_encoded)\n"
        "print(repr(_meta))")
    helper_name = "_coffee_perf_capture_" + owner
    return _workspace_function(helper_name, body)


def _target_profile_chunk_code(variable, owner, index, offset, size):
    if not variable.isidentifier() or index not in (0, 1) or \
            offset < 0 or not 1 <= size <= PROFILE_CHUNK_CHARS:
        raise ProbeError("invalid bounded profile chunk request")
    body = """
    _p=globals().get(%r)
    if not isinstance(_p,dict) or _p.get("owner")!=%r:
        raise RuntimeError("profile probe state mismatch")
    print(_p["profiles"][%d][%d:%d])
    """ % (variable, owner, index, offset, offset + size)
    return _workspace_function("_coffee_perf_chunk_" + owner, body)


def _target_profile_cleanup_code(variable, owner):
    body = """
    _p=globals().get(%r)
    if _p is None:
        print(repr({"status":"already_clean"}))
    elif not isinstance(_p,dict) or _p.get("owner")!=%r:
        print(repr({"status":"collision"}))
    else:
        del globals()[%r]
        print(repr({"status":"cleaned"}))
    """ % (variable, owner, variable)
    return _workspace_function("_coffee_perf_clean_" + owner, body)


def _read_profile(client, variable, owner, index, character_count):
    pieces = []
    for offset in range(0, character_count, PROFILE_CHUNK_CHARS):
        size = min(PROFILE_CHUNK_CHARS, character_count - offset)
        result = execute_code(client, _target_profile_chunk_code(
            variable, owner, index, offset, size))
        piece = result["output"]
        if piece.endswith("\n"):
            piece = piece[:-1]
        if len(piece) != size:
            raise ProbeError("workspace returned a short profile evidence chunk")
        pieces.append(piece)
    try:
        value = ast.literal_eval("".join(pieces))
    except (SyntaxError, ValueError) as exc:
        raise ProbeError("stored profile evidence could not be decoded") from exc
    if not isinstance(value, dict):
        raise ProbeError("stored profile evidence is not an object")
    return value


def validate_profile_pair(baseline, sample, runtime_id):
    """Validate the published sampler's interval; do not recompute its deltas."""
    if not isinstance(baseline, dict) or not isinstance(sample, dict):
        return False, "profile sample is not an object"
    if baseline.get("ok") is not True or baseline.get("busy") is True:
        return False, "profile baseline is unavailable"
    if sample.get("ok") is not True or sample.get("busy") is True:
        return False, sample.get("error") or "native profile sample is unavailable"
    if sample.get("runtime_id") != runtime_id or \
            baseline.get("runtime_id") != runtime_id:
        return False, "profile boot identity changed during the sample pair"
    if sample.get("baseline_only") is True or sample.get("complete") is not True:
        return False, "profile interval is baseline-only or incomplete"
    if sample.get("counter_valid") is not True:
        return False, "profile interval has invalid counters"
    if sample.get("counter_wrap_detected") is True or \
            sample.get("task_set_changed") is True or \
            sample.get("transient_task_churn") is True or \
            sample.get("task_identity_ambiguous") is True:
        return False, "profile task identity or counter generation changed"
    interval = sample.get("interval_us")
    earlier = baseline.get("sampled_at_us")
    later = sample.get("sampled_at_us")
    if any(isinstance(value, bool) or not isinstance(value, int) or value <= 0
           for value in (interval, earlier, later)) or later <= earlier:
        return False, "profile interval timestamps are invalid"
    if later - earlier != interval:
        return False, "another profile sample changed the interval baseline"
    if isinstance(sample.get("core_count"), bool) or \
            not isinstance(sample.get("core_count"), int) or \
            sample["core_count"] <= 0:
        return False, "profile core count is invalid"
    rows = sample.get("tasks")
    if not isinstance(rows, list) or not rows:
        return False, "profile sample has no task rows"
    for row in rows:
        if not isinstance(row, dict) or row.get("delta_valid") is not True or \
                isinstance(row.get("delta_us"), bool) or \
                not isinstance(row.get("delta_us"), int) or row["delta_us"] < 0:
            return False, "profile task delta is invalid"
        share = row.get("cpu_share_percent")
        if isinstance(share, bool) or not isinstance(share, (int, float)) or \
                not math.isfinite(float(share)):
            return False, "profile task core-share percentage is invalid"
    return True, None


def _cpu_summary(baseline, sample, runtime_id, host_wait_s):
    valid, reason = validate_profile_pair(baseline, sample, runtime_id)
    rows = []
    if valid:
        interval = sample["interval_us"]
        for task in sample["tasks"]:
            rows.append({
                "id": task.get("id"), "name": task.get("name"),
                "role": task.get("role"), "state": task.get("state"),
                "delta_us": task["delta_us"],
                "one_core_percent": task["delta_us"] * 100.0 / interval,
                "two_core_share_percent": task.get("cpu_share_percent"),
            })
    return {"status": "ok" if valid else "incomplete",
            "runtime_id": runtime_id, "host_wait_seconds": host_wait_s,
            "interval_us": sample.get("interval_us") if isinstance(sample, dict) else None,
            "core_count": sample.get("core_count") if isinstance(sample, dict) else None,
            "error": reason, "tasks": rows,
            "baseline": baseline, "sample": sample}


def run_cpu(client, wait_seconds, display=False):
    if isinstance(wait_seconds, bool) or not isinstance(wait_seconds, (int, float)) or \
            not math.isfinite(float(wait_seconds)) or not 0.1 <= wait_seconds <= 60:
        raise ProbeError("CPU host wait must be between 0.1 and 60 seconds")
    owner = uuid.uuid4().hex
    variable = "_coffee_perf_cpu_" + owner
    host_wait_s = 0.0
    try:
        first = execute_code(client, _target_profile_capture_code(variable, display=display))
        first_meta = ast.literal_eval(first["output"].strip())
        if first_meta.get("status") != "captured":
            raise ProbeError("first profile snapshot was not captured")
        if first_meta.get("chars", 0) < 1:
            raise ProbeError("first profile snapshot was empty")
        first_finished = time.monotonic()
        time.sleep(wait_seconds)
        host_wait_s = time.monotonic() - first_finished
        second = execute_code(client, _target_profile_capture_code(variable, append=True, display=display))
        second_meta = ast.literal_eval(second["output"].strip())
        if second_meta.get("status") != "captured" or second_meta.get("index") != 1:
            raise ProbeError("second profile snapshot was not captured")
        baseline = _read_profile(client, variable, owner, 0, first_meta["chars"])
        sample = _read_profile(client, variable, owner, 1, second_meta["chars"])
        result = _cpu_summary(baseline, sample, client.hello["runtime_id"],
                              host_wait_s)
        result["mode"] = "cpu"
        if display:
            result["mode"] = "display"
            before, after = baseline["display"], sample["display"]
            seconds = (after["at_us"] - before["at_us"]) / 1000000
            cycles = after["cycles"] - before["cycles"]
            presentations = after["presentations"] - before["presentations"]
            histograms = {}
            for name in ("cycle_intervals", "present_intervals", "prepare_times", "push_times"):
                counts = [b - a for a, b in zip(before[name], after[name])]
                total = sum(counts)
                quantiles = {}
                for label, fraction in (("p50", .5), ("p95", .95), ("p99", .99)):
                    cumulative = 0
                    for bucket, count in enumerate(counts):
                        cumulative += count
                        if total and cumulative >= math.ceil(total * fraction):
                            quantiles[label] = {"lower_ms": bucket * 5,
                                               "upper_ms": (bucket + 1) * 5 if bucket < 63 else None}
                            break
                histograms[name] = {"samples": total, "counts": counts, **quantiles}
            result["display"] = {"seconds": seconds, "cycles": cycles,
                "presentations": presentations, "cycle_hz": cycles / seconds,
                "present_hz": presentations / seconds,
                "prepare_mean_ms": (after["prepare_us"] - before["prepare_us"]) / presentations / 1000 if presentations else None,
                "push_mean_ms": (after["push_us"] - before["push_us"]) / presentations / 1000 if presentations else None,
                "histograms": histograms, "identity": sample["display_identity"]}
        return result
    finally:
        try:
            cleanup = execute_code(client, _target_profile_cleanup_code(variable, owner))
            status = ast.literal_eval(cleanup["output"].strip()).get("status")
            if status not in ("cleaned", "already_clean"):
                raise ProbeError("profile scratch cleanup returned %s" % status)
        except Exception as exc:
            raise ProbeError("profile scratch cleanup failed: %s" % _safe_text(exc))


def _percentile(values, fraction):
    if not values:
        return None
    ordered = sorted(values)
    index = max(0, min(len(ordered) - 1,
                       int(math.ceil(fraction * len(ordered))) - 1))
    return ordered[index]


def _summary(values):
    return {"count": len(values),
            "min_ms": min(values) if values else None,
            "median_ms": statistics.median(values) if values else None,
            "p95_ms": _percentile(values, 0.95),
            "max_ms": max(values) if values else None}


def _http_sample(connection, path, timeout, connection_factory=None,
                 clock=time.perf_counter, max_body_bytes=MAX_RESPONSE_BYTES,
                 inspect_recording=False, accept_gzip=False,
                 recording_format="objects"):
    parsed = urlsplit(connection.base_url)
    if parsed.scheme != "http" or not parsed.hostname:
        raise ProbeError("runtime HTTP probe requires the configured HTTP endpoint")
    factory = connection_factory or http.client.HTTPConnection
    http_conn = factory(parsed.hostname, parsed.port, timeout=timeout)
    started = clock()
    connected_at = first_byte_at = done_at = None
    status = body_bytes = wire_body_bytes = None
    content_encoding = None
    body_truncated = False
    error = None
    recording_summary = None
    try:
        http_conn.connect()
        connected_at = clock()
        headers = {
            "Authorization": "Bearer " + connection.token,
            "Accept": "application/json",
            "Connection": "close",
        }
        if accept_gzip:
            headers["Accept-Encoding"] = "gzip"
        http_conn.request("GET", path, headers=headers)
        response = http_conn.getresponse()
        first_byte_at = clock()  # first response headers received
        getheader = getattr(response, "getheader", lambda _name: None)
        expected = getheader("Content-Length")
        try:
            declared_length = int(expected) if expected is not None else None
        except (TypeError, ValueError):
            declared_length = None
        wire_body = response.read(max_body_bytes + 1)
        wire_truncated = len(wire_body) > max_body_bytes or \
            (declared_length is not None and declared_length > max_body_bytes)
        wire_body_bytes = len(wire_body)
        content_encoding = (getheader("Content-Encoding") or "").strip().lower()
        if content_encoding == "gzip":
            if wire_truncated:
                body = b""
                error = "compressed HTTP body exceeds the configured wire bound"
            else:
                try:
                    with gzip.GzipFile(fileobj=io.BytesIO(wire_body), mode="rb") as stream:
                        body = stream.read(max_body_bytes + 1)
                except Exception as exc:
                    body = b""
                    error = "gzip HTTP body could not be decoded: %s" % \
                        _safe_text(exc, connection.token)
        elif content_encoding in ("", "identity"):
            body = wire_body
        else:
            body = b""
            error = "unsupported HTTP content encoding: %s" % content_encoding[:32]
        body_truncated = wire_truncated or len(body) > max_body_bytes
        if body_truncated and error is None:
            error = "decoded HTTP body exceeds the configured body bound"
        body = body[:max_body_bytes + 1]
        body_bytes = min(len(body), max_body_bytes)
        status = response.status
        if inspect_recording and not body_truncated and error is None and status == 200:
            try:
                payload = json.loads(body)
                samples = payload.get("samples") or {}
                scale_events = payload.get("scale_events") or {}
                recording_summary = {
                    "format": payload.get("format") or "objects",
                    "sample_count": len(samples.get("items", ())),
                    "sample_eof": samples.get("eof"),
                    "scale_event_count": len(scale_events.get("items", ())),
                    "scale_events_eof": scale_events.get("eof"),
                    "error": payload.get("error"),
                    "diagnostics": payload.get("diagnostics"),
                }
                if recording_format == "columns" and \
                        payload.get("format") != "columns-v1":
                    error = "recording response did not use columns-v1"
            except Exception as exc:
                error = "recording response could not be summarized: %s" % \
                    _safe_text(exc, connection.token)
        done_at = clock()
    except Exception as exc:
        done_at = clock()
        error = _safe_text(exc, connection.token)
    finally:
        try:
            http_conn.close()
        except Exception:
            pass
    return {
        "path": path, "status": status,
        "connect_ms": None if connected_at is None else
            round((connected_at - started) * 1000.0, 3),
        "first_byte_ms": None if first_byte_at is None else
            round((first_byte_at - started) * 1000.0, 3),
        "total_ms": round(((done_at if done_at is not None else clock()) -
                            started) * 1000.0, 3),
        "body_bytes": body_bytes, "body_truncated": body_truncated,
        "wire_body_bytes": wire_body_bytes,
        "content_encoding": content_encoding or "identity",
        "error": error, "recording": recording_summary,
    }


def run_http(client, endpoint, count, interval_s, timeout_s,
             shot_id=None, max_body_bytes=None, accept_gzip=False,
             recording_format="objects"):
    if endpoint not in ("state", "config", "recording"):
        raise ProbeError("HTTP probe path must be state, config, or recording")
    if recording_format not in ("objects", "columns"):
        raise ProbeError("recording format must be objects or columns")
    if endpoint == "recording":
        if not isinstance(shot_id, str) or \
                re.fullmatch(r"[a-z0-9_-]{1,32}", shot_id) is None:
            raise ProbeError("recording HTTP probe requires a valid shot id")
        path = "/v1/shots/%s/recording?profile=1" % shot_id
        if recording_format == "columns":
            path += "&format=columns"
        body_limit = 1024 * 1024 if max_body_bytes is None else max_body_bytes
        inspect_recording = True
    else:
        if recording_format != "objects":
            raise ProbeError("recording format is only valid for recording probes")
        if accept_gzip:
            raise ProbeError("gzip is only supported for recording HTTP probes")
        if shot_id is not None:
            raise ProbeError("--shot-id is only valid for recording HTTP probes")
        path = "/v1/%s" % endpoint
        body_limit = MAX_RESPONSE_BYTES if max_body_bytes is None else max_body_bytes
        inspect_recording = False
    if isinstance(body_limit, bool) or not isinstance(body_limit, int) or \
            not 1 <= body_limit <= 4 * 1024 * 1024:
        raise ProbeError("HTTP response bound must be from 1 byte to 4 MiB")
    if isinstance(count, bool) or not isinstance(count, int) or not 1 <= count <= 100:
        raise ProbeError("HTTP count must be from 1 to 100")
    if isinstance(interval_s, bool) or not isinstance(interval_s, (int, float)) or \
            not math.isfinite(float(interval_s)) or not 0 <= interval_s <= 10:
        raise ProbeError("HTTP interval must be from 0 to 10 seconds")
    if isinstance(timeout_s, bool) or not isinstance(timeout_s, (int, float)) or \
            not math.isfinite(float(timeout_s)) or not 0.2 <= timeout_s <= 30:
        raise ProbeError("HTTP timeout must be between 0.2 and 30 seconds")
    if endpoint == "recording" and count > 5:
        raise ProbeError("recording HTTP probe count must be from 1 to 5")
    samples = []
    for index in range(count):
        samples.append(_http_sample(client.connection, path, timeout_s,
            max_body_bytes=body_limit, inspect_recording=inspect_recording,
            accept_gzip=accept_gzip, recording_format=recording_format))
        if index + 1 < count and interval_s:
            time.sleep(interval_s)
    result = {
        "mode": "http", "runtime_id": client.hello["runtime_id"],
        "path": path, "timeout_seconds": timeout_s,
        "accept_gzip": bool(accept_gzip),
        "recording_format": recording_format,
        "samples": samples,
        "summary": {
            "connect": _summary([s["connect_ms"] for s in samples
                                 if s["connect_ms"] is not None]),
            "first_byte": _summary([s["first_byte_ms"] for s in samples
                                    if s["first_byte_ms"] is not None]),
            "total": _summary([s["total_ms"] for s in samples]),
            "body_bytes": _summary([s["body_bytes"] for s in samples
                                     if isinstance(s.get("body_bytes"), int)]),
            "wire_body_bytes": _summary([s["wire_body_bytes"] for s in samples
                                         if isinstance(s.get("wire_body_bytes"), int)]),
            "status_counts": {str(code): sum(1 for s in samples
                                               if s["status"] == code)
                              for code in sorted(set(s["status"] for s in samples
                                                    if s["status"] is not None))},
            "errors": sum(1 for s in samples if s["error"] is not None),
        },
    }
    recording_complete = endpoint != "recording" or all(
        isinstance(sample.get("recording"), dict) and
        sample["recording"].get("sample_eof") is True and
        sample["recording"].get("scale_events_eof") is True and
        sample["recording"].get("error") is None
        for sample in samples)
    result["status"] = "ok" if recording_complete and all(
        sample.get("status") == 200 and sample.get("error") is None and
        not sample.get("body_truncated")
        for sample in samples) else "error"
    return result


def _render_install_code(owner, runtime_id):
    code = r'''import time as _pt
import display_ui_runtime as _ui
import native_transport as _transport
import coffee_uart as _uart
_name = "__STATE__"
if _name in globals(): raise RuntimeError("render probe state already exists")
_dc=_ui.DisplayUIRuntime
_nc=_transport.NativeTransport
_state={"owner":"__OWNER__","runtime_id":__RUNTIME__,
        "uart":_uart,"display":None,"time":_pt,
        "patches":[],"snapshot":None,"bind_error":None,"metrics":{},
        "frame":{"n":0,"first":None,"last":None,"k":0,"sum":0,
                 "min":None,"max":None}}
globals()[_name]=_state
def _record(_key,_start):
    _duration=_pt.ticks_diff(_pt.ticks_us(),_start)
    _row=_state["metrics"].get(_key)
    if _row is None: _row=[0,0,0]; _state["metrics"][_key]=_row
    _row[0]+=1; _row[1]+=_duration
    if _duration>_row[2]: _row[2]=_duration
def _restore():
    _errors=[]
    _binding=_state.get("snapshot")
    if _binding is not None:
        _obj,_old,_wrapped=_binding
        _current=getattr(_obj,"snapshot_provider",None)
        if _current is _wrapped: _obj.snapshot_provider=_old
        elif _current is not _old: _errors.append("snapshot_provider changed")
    for _obj,_attr,_old,_wrapped in reversed(_state["patches"]):
        _current=getattr(_obj,_attr,None)
        if _current is _wrapped: setattr(_obj,_attr,_old)
        elif _current is not _old: _errors.append(_attr+" changed")
    if _errors: raise RuntimeError(",".join(_errors))
    _state["restored"]=True
_state["restore"]=_restore
def _bind_snapshot(_display):
    if _state["display"] is not None: return
    _old=_display.snapshot_provider
    def _wrapped(*args,**kwargs):
        _start=_pt.ticks_us()
        try: return _old(*args,**kwargs)
        finally: _record("snapshot",_start)
    _state["snapshot"] = (_display,_old,_wrapped)
    _display.snapshot_provider=_wrapped
    _state["display"]=_display
def _wrap(_cls,_attr,_label):
    _old=getattr(_cls,_attr)
    def _wrapped(self,*args,**kwargs):
        _start=_pt.ticks_us()
        if _label=="frame":
            if _state["display"] is None:
                try: _bind_snapshot(self)
                except Exception as _exc:
                    _state["bind_error"]=type(_exc).__name__
            _f=_state["frame"]
            if _f["first"] is None: _f["first"]=_start
            if _f["last"] is not None:
                _gap=_pt.ticks_diff(_start,_f["last"])
                if _gap>=0:
                    _f["k"]+=1; _f["sum"]+=_gap
                    if _f["min"] is None or _gap<_f["min"]: _f["min"]=_gap
                    if _f["max"] is None or _gap>_f["max"]: _f["max"]=_gap
            _f["last"]=_start; _f["n"]+=1
        try: return _old(self,*args,**kwargs)
        finally: _record(_label,_start)
    _state["patches"].append((_cls,_attr,_old,_wrapped))
    setattr(_cls,_attr,_wrapped)
try:
    _wrap(_dc,"_render_once","frame")
    _wrap(_dc,"_compose_routed","compose")
    _wrap(_nc,"display_ui_publish","publish")
    _wrap(_ui,"_sleep_ms","sleep")
    _state["installed"]=True
    print(repr({"status":"installed","owner":_state["owner"],"runtime_id":_state["runtime_id"]}))
except BaseException as _exc:
    try: _restore(); del globals()[_name]
    except BaseException: pass
    print(repr({"status":"install_failed","error":type(_exc).__name__}))
'''
    body = code.replace("__STATE__", RENDER_STATE_GLOBAL).replace(
        "__OWNER__", owner).replace("__RUNTIME__", repr(runtime_id))
    return _workspace_function("_coffee_perf_install_" + owner, body)


def _render_baseline_code(owner):
    code = r'''_s=globals().get("__STATE__")
if not isinstance(_s,dict) or _s.get("owner")!="__OWNER__" or \
        not _s.get("installed"):
    print(repr({"status":"missing"}))
else:
    _uart=_s["uart"]
    _native_error=None
    try: _before=_uart.data_status()
    except Exception as _exc:
        _before={}
        _native_error=type(_exc).__name__
    try: _profile=workspace.area("health").runtime_profile()
    except Exception as _exc: _profile={"ok":False,"error":type(_exc).__name__}
    _s["native_before"]={_k:_before.get(_k) for _k in __FIELDS__}
    _s["native_status_error"]=_native_error
    _s["profile_baseline"]=repr(_profile)
    _s["metrics"]={}
    _s["frame"]={"n":0,"first":None,"last":None,"k":0,"sum":0,
                 "min":None,"max":None}
    print(repr({"status":"baseline","runtime_id":_s["runtime_id"],
                "sampled_at_us":_profile.get("sampled_at_us"),
                "native_status_error":_native_error,
                "chars":len(_s["profile_baseline"])}))
'''
    fields = repr(DISPLAY_STATUS_FIELDS)
    body = code.replace("__STATE__", RENDER_STATE_GLOBAL).replace(
        "__OWNER__", owner).replace("__FIELDS__", fields)
    return _workspace_function("_coffee_perf_baseline_" + owner, body)


def _render_finish_code(owner):
    code = r'''_s=globals().get("__STATE__")
if not isinstance(_s,dict) or _s.get("owner")!="__OWNER__" or \
        not _s.get("installed"):
    print(repr({"status":"missing"}))
else:
    _native_error=_s.get("native_status_error")
    try: _after=_s["uart"].data_status()
    except Exception as _exc:
        _after={}
        _native_error=type(_exc).__name__
    try: _profile=workspace.area("health").runtime_profile()
    except Exception as _exc: _profile={"ok":False,"error":type(_exc).__name__}
    _s["profile_sample"]=repr(_profile)
    _s["native_after"]={_k:_after.get(_k) for _k in __FIELDS__}
    _s["native_delta"]={}
    for _k in ("display_renders","display_skipped","display_stale_skipped",
               "display_manual_wakes","display_sleep_transitions",
               "display_wake_transitions","display_errors","display_ui_errors"):
        _current=_after.get(_k)
        _previous=_s["native_before"].get(_k)
        _s["native_delta"][_k]=_current-_previous if \
            isinstance(_current,int) and isinstance(_previous,int) else None
    _frame=dict(_s["frame"])
    _elapsed=0 if _frame["first"] is None or _frame["last"] is None else \
        _s["time"].ticks_diff(_frame["last"],_frame["first"])
    _fps=None if _elapsed<=0 else max(0,_frame["n"]-1)*1000000.0/_elapsed
    _metrics={_k:{"n":_v[0],"total_us":_v[1],"max_us":_v[2]}
              for _k,_v in _s["metrics"].items()}
    _measurement={"runtime_id":_s["runtime_id"],
        "metrics":_metrics,"frame_attempts":_frame["n"],
        "bind_error":_s.get("bind_error"),
        "frame_interval":{"n":_frame["k"],
            "mean_us":None if _frame["k"]==0 else _frame["sum"]/_frame["k"],
            "min_us":_frame["min"],"max_us":_frame["max"]},
        "frame_span_us":_elapsed,"python_frame_attempt_fps":_fps,
        "native_before":_s["native_before"],
        "native_after":_s["native_after"],"native_delta":_s["native_delta"],
        "native_status_error":_native_error,
        "native_baseline_error":_s.get("native_status_error"),
        "profile_chars":len(_s["profile_sample"]),
        "baseline_chars":len(_s["profile_baseline"]),
        "profile_sampled_at_us":_profile.get("sampled_at_us"),
        "profile_interval_us":_profile.get("interval_us"),
        "profile_complete":_profile.get("complete")}
    _s["measurement"]=repr(_measurement)
    print(repr({"status":"measured",
        "measurement_chars":len(_s["measurement"]),
        "profile_chars":len(_s["profile_sample"]),
        "baseline_chars":len(_s["profile_baseline"])}))
'''
    body = code.replace("__STATE__", RENDER_STATE_GLOBAL).replace(
        "__OWNER__", owner).replace("__FIELDS__", repr(DISPLAY_STATUS_FIELDS))
    return _workspace_function("_coffee_perf_finish_" + owner, body)


def _render_chunk_code(owner, key, offset, size):
    if key not in ("measurement", "profile_baseline", "profile_sample") or \
            offset < 0 or not 1 <= size <= PROFILE_CHUNK_CHARS:
        raise ProbeError("invalid render evidence chunk request")
    code = ("_s=globals().get(%r)\n"
            "if not isinstance(_s,dict) or _s.get('owner')!=%r: "
            "raise RuntimeError('render probe state mismatch')\n"
            "print(_s[%r][%d:%d])" %
            (RENDER_STATE_GLOBAL, owner, key, offset, offset + size))
    return _workspace_function("_coffee_perf_render_chunk_" + owner, code)


def _render_restore_only_code(owner):
    code = r'''_name="__STATE__"
_s=globals().get(_name)
if _s is None:
    print(repr({"status":"already_clean"}))
elif not isinstance(_s,dict) or _s.get("owner")!="__OWNER__":
    print(repr({"status":"collision"}))
else:
    try:
        _restore=_s.get("restore")
        if callable(_restore): _restore()
        elif _s.get("patches") or _s.get("snapshot"):
            raise RuntimeError("restore closure is missing for installed wrappers")
        print(repr({"status":"restored"}))
    except BaseException as _exc:
        print(repr({"status":"restore_failed","error":type(_exc).__name__,
                    "message":str(_exc)[:120]}))
'''
    body = code.replace("__STATE__", RENDER_STATE_GLOBAL).replace("__OWNER__", owner)
    return _workspace_function("_coffee_perf_restore_only_" + owner, body)


def _render_cleanup_code(owner):
    code = r'''_name="__STATE__"
_s=globals().get(_name)
if _s is None:
    print(repr({"status":"already_clean"}))
elif not isinstance(_s,dict) or _s.get("owner")!="__OWNER__":
    print(repr({"status":"collision"}))
else:
    try:
        _restore=_s.get("restore")
        if callable(_restore): _restore()
        elif _s.get("patches") or _s.get("snapshot"):
            raise RuntimeError("restore closure is missing for installed wrappers")
        del globals()[_name]
        print(repr({"status":"restored"}))
    except BaseException as _exc:
        print(repr({"status":"cleanup_failed","error":type(_exc).__name__,
                    "message":str(_exc)[:120]}))
'''
    body = code.replace("__STATE__", RENDER_STATE_GLOBAL).replace("__OWNER__", owner)
    return _workspace_function("_coffee_perf_restore_" + owner, body)


def _render_state_probe_code():
    body = ("_s=globals().get(%r)\n"
            "print(repr({'active':isinstance(_s,dict),"
            "'owner':_s.get('owner') if isinstance(_s,dict) else None,"
            "'runtime_id':_s.get('runtime_id') if isinstance(_s,dict) else None}))" %
            RENDER_STATE_GLOBAL)
    return _workspace_function("_coffee_perf_state_probe", body)


def _read_remote_repr(client, code_builder, owner, key, chars):
    pieces = []
    for offset in range(0, chars, PROFILE_CHUNK_CHARS):
        size = min(PROFILE_CHUNK_CHARS, chars - offset)
        result = execute_code(client, code_builder(owner, key, offset, size))
        piece = result["output"]
        if piece.endswith("\n"):
            piece = piece[:-1]
        if len(piece) != size:
            raise ProbeError("workspace returned a short render evidence chunk")
        pieces.append(piece)
    try:
        value = ast.literal_eval("".join(pieces))
    except (SyntaxError, ValueError) as exc:
        raise ProbeError("render profile evidence could not be decoded") from exc
    if not isinstance(value, dict):
        raise ProbeError("render profile evidence is not an object")
    return value


def _write_json(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(json.dumps(value, indent=2, sort_keys=True),
                          encoding="utf-8")
    os.replace(temporary, path)


def _create_render_state(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps(value, sort_keys=True).encode("utf-8")
    descriptor, temporary = tempfile.mkstemp(
        prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(descriptor, "wb") as state_file:
            state_file.write(payload)
            state_file.flush()
            os.fsync(state_file.fileno())
        try:
            os.link(temporary, path)
        except FileExistsError:
            raise ProbeError("render probe state already exists; clean it before starting another")
    except Exception:
        raise
    finally:
        Path(temporary).unlink(missing_ok=True)


def _read_state(path):
    try:
        value = json.loads(Path(path).read_text(encoding="utf-8"))
    except FileNotFoundError:
        return None
    except (OSError, ValueError) as exc:
        raise ProbeError("render cleanup state file is unreadable: %s" %
                         _safe_text(exc))
    owner = value.get("owner") if isinstance(value, dict) else None
    if not isinstance(value, dict) or value.get("kind") != "render" or \
            not isinstance(owner, str) or len(owner) != 32 or \
            any(char not in "0123456789abcdef" for char in owner) or \
            not isinstance(value.get("runtime_id"), str) or \
            not isinstance(value.get("endpoint"), str):
        raise ProbeError("render cleanup state file is invalid")
    return value


def _cleanup_on_client(client, state, state_path):
    if client.connection.base_url != state.get("endpoint"):
        raise ProbeError("cleanup config points to a different controller endpoint")
    if client.hello.get("runtime_id") != state.get("runtime_id"):
        # Target globals and class monkeypatches are RAM-only and were reset
        # with the interpreter. A different boot cannot retain these wrappers.
        Path(state_path).unlink(missing_ok=True)
        return {"status": "already_clean_after_boot_change"}
    result = execute_code(client, _render_cleanup_code(state["owner"]))
    try:
        cleanup = ast.literal_eval(result["output"].strip())
    except (SyntaxError, ValueError) as exc:
        raise ProbeError("render cleanup response was invalid") from exc
    if cleanup.get("status") == "collision":
        raise ProbeError("another render probe owns the target state; it was not changed")
    if cleanup.get("status") not in ("restored", "already_clean"):
        raise ProbeError("render cleanup not confirmed: %s" % cleanup.get("status"))
    Path(state_path).unlink(missing_ok=True)
    return cleanup


def _cleanup_command(config_path, state_path):
    script = Path(__file__).resolve()
    config = Path(config_path).resolve()
    state = Path(state_path).resolve()
    return "%s %s --config %s render-cleanup --state %s" % tuple(
        shlex.quote(value) for value in
        (sys.executable, str(script), str(config), str(state)))


def run_render(client, duration_s, wake=False, wake_seconds=10,
               state_path=DEFAULT_RENDER_STATE, config_path=DEFAULT_CONFIG):
    if isinstance(duration_s, bool) or not isinstance(duration_s, (int, float)) or \
            not math.isfinite(float(duration_s)) or not 1 <= duration_s <= 30:
        raise ProbeError("render duration must be from 1 to 30 seconds")
    if type(wake) is not bool:
        raise ProbeError("wake must be boolean")
    if isinstance(wake_seconds, bool) or not isinstance(wake_seconds, int) or \
            not 1 <= wake_seconds <= 30 or (wake and wake_seconds < duration_s):
        raise ProbeError("wake duration must be 1..30 seconds and cover the sample")
    state_path = Path(state_path)
    if state_path.exists():
        raise ProbeError("render probe state already exists; run render-cleanup first")
    owner = uuid.uuid4().hex
    local_state = {"kind": "render", "owner": owner,
                   "runtime_id": client.hello["runtime_id"],
                   "endpoint": client.connection.base_url}
    _create_render_state(state_path, local_state)
    result = {"mode": "render", "runtime_id": client.hello["runtime_id"],
              "duration_seconds": duration_s, "wake_requested": bool(wake)}
    cleanup_error = None
    installed = False
    unowned_collision = False
    try:
        install = execute_code(client, _render_install_code(
            owner, client.hello["runtime_id"]))
        install_status = ast.literal_eval(install["output"].strip())
        if install_status.get("status") != "installed" or \
                install_status.get("runtime_id") != client.hello["runtime_id"]:
            raise ProbeError("render instrumentation install failed: %s" %
                             install_status.get("message") or install_status.get("status"))
        installed = True
        result["installation"] = {"status": "installed", "owner": owner}
        if wake:
            wake_code = ("print(repr(workspace.area('display').ui_wake(%r,%d)))" %
                         (client.hello["runtime_id"], wake_seconds))
            result["wake"] = ast.literal_eval(execute_code(client, wake_code)
                                                ["output"].strip())
        baseline_response = ast.literal_eval(execute_code(
            client, _render_baseline_code(owner))["output"].strip())
        if baseline_response.get("status") != "baseline":
            raise ProbeError("render CPU baseline failed")
        time.sleep(duration_s)
        measured = ast.literal_eval(execute_code(
            client, _render_finish_code(owner))["output"].strip())
        if measured.get("status") != "measured":
            raise ProbeError("render measurement did not complete")
        restore = ast.literal_eval(execute_code(
            client, _render_restore_only_code(owner))["output"].strip())
        if restore.get("status") != "restored":
            raise ProbeError("render wrappers were not restored before evidence transfer")
        measurement = _read_remote_repr(client, _render_chunk_code, owner,
                                        "measurement",
                                        measured["measurement_chars"])
        measured.update(measurement)
        result.update(measurement)
        baseline = _read_remote_repr(client, _render_chunk_code, owner,
                                     "profile_baseline",
                                     baseline_response["chars"])
        sample = _read_remote_repr(client, _render_chunk_code, owner,
                                   "profile_sample", measured["profile_chars"])
        cpu_valid, cpu_error = validate_profile_pair(
            baseline, sample, client.hello["runtime_id"])
        result["cpu_profile"] = {
            "status": "ok" if cpu_valid else "incomplete",
            "error": cpu_error, "baseline": baseline, "sample": sample,
            "tasks": _cpu_summary(baseline, sample,
                client.hello["runtime_id"], duration_s)["tasks"] if cpu_valid else [],
        }
        result["status"] = "ok" if cpu_valid and \
            measured.get("frame_attempts", 0) >= 2 and \
            measured.get("bind_error") is None and \
            measured.get("native_status_error") is None and \
            measured.get("native_baseline_error") is None else "incomplete"
        if not cpu_valid:
            result["error"] = cpu_error
        elif measured.get("bind_error") is not None:
            result["error"] = "display snapshot instrumentation could not bind: %s" % \
                measured.get("bind_error")
        elif measured.get("frame_attempts", 0) < 2:
            result["error"] = "fewer than two compositor frames were sampled"
        elif measured.get("native_status_error") is not None:
            result["error"] = "native display counters were unavailable"
        elif measured.get("native_baseline_error") is not None:
            result["error"] = "baseline native display counters were unavailable"
    except KeyboardInterrupt:
        result["status"] = "interrupted"
        result["error"] = "host interrupted during render sampling; cleanup was attempted"
    except Exception as exc:
        result["status"] = "error"
        result["error"] = _safe_text(exc)
        unowned_collision = (not installed and
                             "render probe state already exists" in result["error"])
    finally:
        if unowned_collision:
            # Install refused before replacing any wrapper; don't target the
            # unrelated owner's state with our token.
            state_path.unlink(missing_ok=True)
            result["cleanup"] = {"status": "not_owner"}
        else:
            try:
                cleanup = _cleanup_on_client(client, local_state, state_path)
                result["cleanup"] = cleanup
            except KeyboardInterrupt:
                cleanup_error = "host interrupted before cleanup acknowledgement"
                result["cleanup"] = {
                    "status": "unconfirmed", "error": cleanup_error,
                    "command": _cleanup_command(config_path, state_path)}
            except Exception as exc:
                cleanup_error = _safe_text(exc)
                result["cleanup"] = {"status": "unconfirmed", "error": cleanup_error,
                                      "command": _cleanup_command(config_path, state_path)}
            if cleanup_error is not None:
                if result.get("status") != "interrupted":
                    result["status"] = "error"
                if not result.get("error"):
                    result["error"] = "render cleanup was not confirmed"
    if cleanup_error is None:
        # _cleanup_on_client removes the state file only on confirmed restore.
        result["cleanup_state_file"] = str(state_path)
    return result


def run_render_cleanup(client, state_path=DEFAULT_RENDER_STATE):
    state = _read_state(state_path)
    if state is None:
        check = execute_code(client, _render_state_probe_code())
        status = ast.literal_eval(check["output"].strip())
        if status.get("active"):
            return {"status": "error", "state_path": str(state_path),
                    "error": "target render probe is active without a matching local cleanup record"}
        return {"status": "already_clean", "state_path": str(state_path)}
    cleanup = _cleanup_on_client(client, state, state_path)
    return {"status": cleanup.get("status"), "state_path": str(state_path),
            "runtime_id": state.get("runtime_id")}


def _parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG,
                        help="private controller config used by tools/workspace.py")
    sub = parser.add_subparsers(dest="command", required=True)
    cpu = sub.add_parser("cpu", help="sample valid per-task CPU deltas with a host wait")
    cpu.add_argument("--wait", type=float, default=5.0,
                     help="host-side seconds between profile samples (0.1..60)")
    cpu.add_argument("--output", type=Path, required=True)
    display = sub.add_parser("display", help="profile native refresh cadence, presentation timing, and CPU together")
    display.add_argument("--wait", type=float, default=30.0)
    display.add_argument("--output", type=Path, required=True)
    http = sub.add_parser("http", help="time bounded read-only HTTP GET requests")
    http.add_argument("--path", choices=("state", "config", "recording"),
                      default="state")
    http.add_argument("--shot-id",
                       help="shot id for one complete recording response")
    http.add_argument("--max-body-bytes", type=int,
                      help="bounded HTTP body read (recording defaults to 1 MiB)")
    http.add_argument("--gzip", action="store_true",
                      help="request and decode gzip for a recording probe")
    http.add_argument("--recording-format", choices=("objects", "columns"),
                      default="objects",
                      help="recording wire format to request and verify")
    http.add_argument("--count", type=int)
    http.add_argument("--interval", type=float, default=0.1)
    http.add_argument("--timeout", type=float, default=5.0)
    http.add_argument("--output", type=Path, required=True)
    render = sub.add_parser("render", help="profile the live RAM-only display compositor")
    render.add_argument("--duration", type=float, default=5.0)
    render.add_argument("--wake", action="store_true",
                        help="explicitly request a temporary display wake")
    render.add_argument("--wake-seconds", type=int, default=10)
    render.add_argument("--state", type=Path, default=DEFAULT_RENDER_STATE,
                        help="persistent local cleanup record")
    render.add_argument("--output", type=Path, required=True)
    cleanup = sub.add_parser("render-cleanup",
                             help="restore a render probe left by host interruption")
    cleanup.add_argument("--state", type=Path, default=DEFAULT_RENDER_STATE)
    return parser


def _validate_args(args, parser):
    if args.command in ("cpu", "display") and not 0.1 <= args.wait <= 60:
        parser.error("cpu --wait must be between 0.1 and 60 seconds")
    if args.command == "http":
        if args.count is None:
            args.count = 1 if args.path == "recording" else 10
        if isinstance(args.count, bool) or not 1 <= args.count <= 100:
            parser.error("http --count must be from 1 to 100")
        if not 0 <= args.interval <= 10:
            parser.error("http --interval must be from 0 to 10 seconds")
        if not 0.2 <= args.timeout <= 30:
            parser.error("http --timeout must be between 0.2 and 30 seconds")
        if args.path == "recording":
            if re.fullmatch(r"[a-z0-9_-]{1,32}", args.shot_id or "") is None:
                parser.error("http --path recording requires a valid --shot-id")
            if args.count > 5:
                parser.error("recording HTTP probe count must be from 1 to 5")
        elif args.shot_id is not None:
            parser.error("--shot-id is only valid with --path recording")
        if args.gzip and args.path != "recording":
            parser.error("--gzip is only supported with --path recording")
        if args.recording_format != "objects" and args.path != "recording":
            parser.error("--recording-format is only valid with --path recording")
    if args.command == "render":
        if not 1 <= args.duration <= 30:
            parser.error("render --duration must be from 1 to 30 seconds")
        if isinstance(args.wake_seconds, bool) or not 1 <= args.wake_seconds <= 30:
            parser.error("render --wake-seconds must be from 1 to 30")
        if args.wake and args.wake_seconds < args.duration:
            parser.error("--wake-seconds must cover render --duration")


def _write_and_report(args, result):
    output = getattr(args, "output", None)
    cleanup = result.get("cleanup") or {}
    if args.command == "render" and cleanup.get("status") == "unconfirmed" and \
            cleanup.get("command"):
        print("cleanup command: " + cleanup["command"], file=sys.stderr)
    if output is not None:
        _write_json(output, result)
    if args.command in ("cpu", "display"):
        print("status=%s interval_us=%s cores=%s tasks=%d output=%s" % (
            result.get("status"), result.get("interval_us"),
            result.get("core_count"), len(result.get("tasks", ())), output))
        if args.command == "display":
            display = result.get("display", {})
            print("cycle_hz=%s present_hz=%s prepare_mean_ms=%s push_mean_ms=%s" % (
                display.get("cycle_hz"), display.get("present_hz"),
                display.get("prepare_mean_ms"), display.get("push_mean_ms")))
    elif args.command == "http":
        summary = result.get("summary", {})
        print("status=%s path=%s count=%d accept_gzip=%s total_median_ms=%s first_byte_median_ms=%s wire_body_median_bytes=%s output=%s" % (
            result.get("status"), result.get("path"), len(result.get("samples", ())),
            result.get("accept_gzip"),
            (summary.get("total") or {}).get("median_ms"),
            (summary.get("first_byte") or {}).get("median_ms"),
            (summary.get("wire_body_bytes") or {}).get("median_ms"), output))
        for sample in result.get("samples", ()):
            recording = sample.get("recording")
            if recording is not None:
                print("recording_samples=%s sample_eof=%s scale_events=%s scale_eof=%s diagnostics=%s" % (
                    recording.get("sample_count"), recording.get("sample_eof"),
                    recording.get("scale_event_count"),
                    recording.get("scale_events_eof"),
                    json.dumps(recording.get("diagnostics"), separators=(",", ":"))))
            print("http_body_bytes=%s wire_body_bytes=%s content_encoding=%s" % (
                sample.get("body_bytes"), sample.get("wire_body_bytes"),
                sample.get("content_encoding")))
    elif args.command == "render":
        print("status=%s python_attempts=%s python_attempt_fps=%s native_renders=%s cleanup=%s output=%s" % (
            result.get("status"), result.get("frame_attempts"),
            result.get("python_frame_attempt_fps"),
            (result.get("native_delta") or {}).get("display_renders"),
            (result.get("cleanup") or {}).get("status"), output))
    else:
        print("status=%s state=%s" % (result.get("status"), result.get("state_path")))
    if result.get("error"):
        print("error=" + _safe_text(result["error"]), file=sys.stderr)


def main(argv=None):
    parser = _parser()
    args = parser.parse_args(argv)
    _validate_args(args, parser)
    try:
        config = load_config(args.config)
        with WorkspaceClient(config, timeout=getattr(args, "timeout", 8),
                             execution_timeout=30) as client:
            if args.command in ("cpu", "display"):
                result = run_cpu(client, args.wait, display=args.command == "display")
            elif args.command == "http":
                result = run_http(client, args.path, args.count,
                                  args.interval, args.timeout, args.shot_id,
                                  args.max_body_bytes, args.gzip,
                                  args.recording_format)
            elif args.command == "render":
                result = run_render(client, args.duration, args.wake,
                                    args.wake_seconds, args.state, args.config)
            else:
                result = run_render_cleanup(client, args.state)
        _write_and_report(args, result)
        return 0 if result.get("status") == "ok" or \
            (args.command == "render-cleanup" and result.get("status") in
             ("restored", "already_clean", "already_clean_after_boot_change")) else 2
    except Exception as exc:
        print("profile_runtime: " + _safe_text(exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
