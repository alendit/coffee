#!/usr/bin/env python3
"""Generic code-mode client over bounded HTTP submission and job receipts."""
import time
import uuid
from urllib.parse import quote

try:
    from .workspace_connection import (ControllerResponseError,
                                       WorkspaceConnection,
                                       WorkspaceConnectionError)
except ImportError:
    from workspace_connection import (ControllerResponseError,
                                      WorkspaceConnection,
                                      WorkspaceConnectionError)


MAX_CODE_BYTES = 4096
MAX_INSPECT_CHARS = 512


class WorkspaceClient:
    def __init__(self, config, timeout=8, execution_timeout=60):
        self.connection = WorkspaceConnection(config, timeout=timeout)
        self.hello = None
        self.sequence = 0
        self.host_session_id = "host-" + uuid.uuid4().hex
        self.execution_timeout = max(1, min(float(execution_timeout), 300))

    def __enter__(self):
        self.connection.__enter__()
        self.hello = self.connection.hello
        return self

    def __exit__(self, exc_type, exc, traceback):
        self.connection.__exit__(exc_type, exc, traceback)

    def execute(self, code, context_id="default", on_request_id=None):
        if not isinstance(code, str) or not code:
            raise WorkspaceConnectionError("code must be a nonempty string",
                                           code="invalid_code")
        if len(code.encode("utf-8")) > MAX_CODE_BYTES:
            raise WorkspaceConnectionError("code exceeds the configured limit",
                                           code="code_limit")
        if not isinstance(context_id, str) or context_id != "default":
            raise WorkspaceConnectionError("only the shared default context is available",
                                           code="context_missing")
        self.sequence += 1
        request_id = "%s:%d" % (self.host_session_id, self.sequence)
        if on_request_id is not None:
            on_request_id(request_id)
        body = {"request_id": request_id, "context_id": context_id,
                "expected_runtime": self.hello["runtime_id"], "code": code}
        try:
            queued = self.connection.request("POST", "/v1/workspace/requests", body)
        except ControllerResponseError as exc:
            return {"status": "error", "completion": "complete",
                    "request_id": request_id, "context_id": context_id,
                    "error": {"code": exc.code, "message": str(exc)}}
        except WorkspaceConnectionError as exc:
            if exc.code in ("connection_failed", "invalid_response", "response_limit"):
                raise WorkspaceConnectionError(
                    "workspace submission outcome is unknown; reconcile before retrying",
                    code="unknown_outcome", request_id=request_id) from exc
            raise
        job_id = queued.get("job_id")
        if not isinstance(job_id, int) or isinstance(job_id, bool):
            raise WorkspaceConnectionError(
                "controller did not return a workspace job id",
                code="invalid_response", request_id=request_id)
        deadline = time.monotonic() + self.execution_timeout
        while time.monotonic() < deadline:
            try:
                job = self.connection.request(
                    "GET", "/v1/workspace/jobs/%d" % job_id)
            except WorkspaceConnectionError as exc:
                if isinstance(exc, ControllerResponseError) and exc.code == "busy":
                    # A busy read leaves admission intact; poll the same job.
                    time.sleep(0.05)
                    continue
                raise WorkspaceConnectionError(
                    "execution was admitted but its outcome is not yet known",
                    code="unknown_outcome", request_id=request_id) from exc
            if job.get("request_id") not in (None, request_id):
                raise WorkspaceConnectionError(
                    "workspace job identity did not match the request",
                    code="invalid_response", request_id=request_id)
            state = job.get("state")
            if state == "completed":
                result = job.get("result")
                if not isinstance(result, dict):
                    raise WorkspaceConnectionError(
                        "workspace job completed without a result",
                        code="invalid_response", request_id=request_id)
                result = dict(result)
                result.update({"request_id": request_id,
                               "context_id": context_id,
                               "runtime_id": self.hello["runtime_id"]})
                return result
            if state not in ("queued", "running"):
                raise WorkspaceConnectionError(
                    "workspace job outcome is unavailable",
                    code="unknown_outcome", request_id=request_id)
            time.sleep(0.05)
        raise WorkspaceConnectionError(
            "execution is still pending; reconcile before acting again",
            code="unknown_outcome", request_id=request_id)

    def inspect(self, handle, context_id="default", max_chars=MAX_INSPECT_CHARS,
                on_request_id=None):
        if not isinstance(handle, str) or not handle:
            raise WorkspaceConnectionError("result handle is invalid", code="invalid_handle")
        if not isinstance(max_chars, int) or isinstance(max_chars, bool):
            raise WorkspaceConnectionError("max_chars must be an integer", code="invalid_limit")
        bounded = max(1, min(max_chars, MAX_INSPECT_CHARS))
        path = "/v1/workspace/results/%s?max_chars=%d" % (quote(handle, safe=""), bounded)
        result = self.connection.request("GET", path)
        result.setdefault("context_id", context_id)
        result.setdefault("runtime_id", self.hello["runtime_id"])
        return result

    def reconcile(self, request_id):
        path = "/v1/workspace/requests/%s?runtime_id=%s" % (
            quote(request_id, safe=":"), quote(self.hello["runtime_id"], safe=""))
        result = self.connection.request("GET", path)
        if result.get("status") == "recorded":
            job = result.get("job") or {}
            result["result"] = job.get("result")
            result["job_id"] = job.get("job_id")
        return result

    def controller_area(self, name, *args):
        if name == "state":
            return self.connection.request("GET", "/v1/state")
        if name == "health":
            return self.connection.request("GET", "/v1/health")
        if name == "config":
            return self.connection.request("GET", "/v1/config")
        if name == "logs":
            return self.connection.request("GET", "/v1/logs")
        raise WorkspaceConnectionError("controller area is unknown", code="area_missing")
