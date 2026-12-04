"""Allowlisted, credential-free JSONL traces for generic MCP interactions."""
import datetime
import json
import os
from pathlib import Path
import threading
import time
import uuid


MAX_TRACE_FILE_BYTES = 2 * 1024 * 1024


class TraceWriteError(RuntimeError):
    pass


class TraceSpan:
    __slots__ = ("trace_id", "path", "started", "workspace_id", "operation",
                 "session_id", "runtime_id", "context_id", "request_id",
                 "request_bytes", "remote_workspace_id", "ui_id", "target_id")

    def __init__(self, trace_id, path, workspace_id, operation, metadata):
        self.trace_id = trace_id
        self.path = path
        self.started = time.monotonic()
        self.workspace_id = workspace_id
        self.operation = operation
        self.session_id = metadata.get("session_id")
        self.runtime_id = metadata.get("runtime_id")
        self.context_id = metadata.get("context_id")
        self.request_id = None
        self.request_bytes = metadata.get("request_bytes")
        self.remote_workspace_id = metadata.get("remote_workspace_id")
        self.ui_id = metadata.get("ui_id")
        self.target_id = metadata.get("target_id")


class TraceWriter:
    """Append only protocol metadata; payload strings are never accepted."""

    def __init__(self, directory, max_file_bytes=MAX_TRACE_FILE_BYTES):
        self.directory = Path(directory)
        self.max_file_bytes = max_file_bytes
        self.lock = threading.Lock()
        try:
            self.directory.mkdir(mode=0o700, parents=True, exist_ok=True)
            os.chmod(self.directory, 0o700)
        except OSError as exc:
            raise TraceWriteError("trace directory is unavailable") from exc

    def _path(self):
        try:
            date = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d")
            base = self.directory / ("workspace-mcp-" + date + ".jsonl")
            if not base.exists() or base.stat().st_size < self.max_file_bytes:
                return base
            suffix = 1
            while True:
                candidate = self.directory / ("workspace-mcp-%s-%d.jsonl" %
                                              (date, suffix))
                if not candidate.exists() or candidate.stat().st_size < self.max_file_bytes:
                    return candidate
                suffix += 1
        except OSError as exc:
            raise TraceWriteError("trace file location could not be inspected") from exc

    def _append(self, path, event):
        data = (json.dumps(event, separators=(",", ":"), sort_keys=True) +
                "\n").encode("utf-8")
        with self.lock:
            descriptor = None
            try:
                flags = os.O_APPEND | os.O_CREAT | os.O_WRONLY
                descriptor = os.open(str(path), flags, 0o600)
                os.chmod(path, 0o600)
                offset = 0
                while offset < len(data):
                    offset += os.write(descriptor, data[offset:])
                os.fsync(descriptor)
            except OSError as exc:
                raise TraceWriteError("trace event could not be persisted") from exc
            finally:
                if descriptor is not None:
                    try:
                        os.close(descriptor)
                    except OSError as exc:
                        raise TraceWriteError("trace file could not be closed") from exc

    def begin(self, operation, workspace_id, metadata=None):
        metadata = metadata or {}
        trace_id = uuid.uuid4().hex
        path = self._path()
        span = TraceSpan(trace_id, path, workspace_id, operation, metadata)
        event = {
            "event": "begin",
            "trace_id": trace_id,
            "timestamp_utc": datetime.datetime.now(
                datetime.timezone.utc).isoformat(),
            "operation": operation,
            "workspace_id": workspace_id,
            "status": "started",
        }
        for key in ("session_id", "runtime_id", "context_id",
                    "remote_workspace_id", "ui_id", "target_id"):
            value = metadata.get(key)
            if isinstance(value, str) and value:
                event[key] = value[:160]
        request_bytes = metadata.get("request_bytes")
        if isinstance(request_bytes, int) and request_bytes >= 0:
            event["request_bytes"] = request_bytes
        self._append(path, event)
        return span

    def admit(self, span, request_id, request_bytes=None):
        if not isinstance(request_id, str) or not request_id or len(request_id) > 128:
            raise TraceWriteError("request identity is invalid")
        event = {
            "event": "request_admitted",
            "trace_id": span.trace_id,
            "timestamp_utc": datetime.datetime.now(
                datetime.timezone.utc).isoformat(),
            "workspace_id": span.workspace_id,
            "operation": span.operation,
            "request_id": request_id,
            "status": "pending",
        }
        if span.session_id:
            event["session_id"] = span.session_id
        if span.runtime_id:
            event["runtime_id"] = span.runtime_id
        if span.context_id:
            event["context_id"] = span.context_id
        if isinstance(request_bytes, int) and request_bytes >= 0:
            event["request_bytes"] = request_bytes
        self._append(span.path, event)
        span.request_id = request_id
        if isinstance(request_bytes, int) and request_bytes >= 0:
            span.request_bytes = request_bytes

    def reference(self, span, request_id):
        if not isinstance(request_id, str) or not request_id or len(request_id) > 128:
            raise TraceWriteError("request identity is invalid")
        self._append(span.path, {
            "event": "request_reference",
            "trace_id": span.trace_id,
            "timestamp_utc": datetime.datetime.now(
                datetime.timezone.utc).isoformat(),
            "workspace_id": span.workspace_id,
            "operation": span.operation,
            "request_id": request_id,
        })
        span.request_id = request_id

    def annotate(self, span, **metadata):
        allowed = ("session_id", "runtime_id", "context_id", "request_id",
                   "remote_workspace_id", "ui_id", "target_id")
        event = {"event": "identity", "trace_id": span.trace_id,
                 "timestamp_utc": datetime.datetime.now(
                     datetime.timezone.utc).isoformat(),
                 "workspace_id": span.workspace_id,
                 "operation": span.operation}
        for key in allowed:
            value = metadata.get(key)
            if not isinstance(value, str) or not value:
                continue
            value = value[:160]
            event[key] = value
            setattr(span, key, value)
        self._append(span.path, event)

    def finish(self, span, status, response_bytes=None, output_bytes=None,
               truncated=None, error_code=None):
        event = {
            "event": "finish",
            "trace_id": span.trace_id,
            "timestamp_utc": datetime.datetime.now(
                datetime.timezone.utc).isoformat(),
            "operation": span.operation,
            "workspace_id": span.workspace_id,
            "status": str(status)[:32],
            "duration_ms": max(0, int((time.monotonic() - span.started) * 1000)),
        }
        for key, value in (("session_id", span.session_id),
                           ("runtime_id", span.runtime_id),
                           ("context_id", span.context_id),
                           ("request_id", span.request_id),
                           ("remote_workspace_id", span.remote_workspace_id),
                           ("ui_id", span.ui_id),
                           ("target_id", span.target_id)):
            if isinstance(value, str) and value:
                event[key] = value[:160]
        for key, value in (("response_bytes", response_bytes),
                           ("output_bytes", output_bytes)):
            if isinstance(value, int) and value >= 0:
                event[key] = value
        if truncated is not None:
            event["truncated"] = bool(truncated)
        if isinstance(error_code, str) and error_code:
            event["error_code"] = error_code[:64]
        self._append(span.path, event)
