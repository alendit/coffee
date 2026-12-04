"""High-level staged source editing through the generic workspace execute API."""
import hashlib
import json
from pathlib import Path
import time
import uuid

try:
    from .workspace_connection import WorkspaceConnectionError
except ImportError:
    from workspace_connection import WorkspaceConnectionError


MAX_SOURCE_BYTES = 20 * 1024
SOURCE_SLICE_CHARS = 128
WRITE_CHUNK_BYTES = 1024
READ_RETRY_OPERATIONS = ("ui_status", "ui_source")
READ_BUSY_RETRY_SECONDS = 1.0
READ_BUSY_RETRY_INTERVAL_SECONDS = 0.05


class DisplayUIEditor:
    def __init__(self, client):
        self.client = client

    @staticmethod
    def _literal(value):
        return repr(value)

    @staticmethod
    def _output_json(result):
        output = result.get("output", "")
        if not isinstance(output, str):
            raise ValueError("workspace output is not text")
        for line in reversed(output.splitlines()):
            try:
                return json.loads(line)
            except ValueError:
                continue
        raise ValueError("workspace did not print a JSON result")

    @staticmethod
    def _known_busy(value):
        if not isinstance(value, dict):
            return False
        if value.get("status") == "busy":
            return True
        error = value.get("error")
        return value.get("status") == "error" and isinstance(error, dict) and \
            error.get("code") == "busy"

    def _call(self, operation, arguments=()):
        args = ", ".join(self._literal(value) for value in arguments)
        call = "workspace.area('display').%s(%s)" % (operation, args)
        code = ("import json\n"
                "try:\n"
                "    _coffee_display_result = %s\n"
                "except Exception as _coffee_display_error:\n"
                "    _coffee_display_result = {'status':'error','error':{"
                "'code':getattr(_coffee_display_error,'code',"
                "type(_coffee_display_error).__name__),"
                "'message':str(_coffee_display_error)}}\n"
                "print(json.dumps(_coffee_display_result))\n"
                "del _coffee_display_result") % call
        if len(code.encode("utf-8")) > 4096:
            raise WorkspaceConnectionError("display workspace call exceeded the code limit",
                                           code="code_limit")
        retry_deadline = time.monotonic() + READ_BUSY_RETRY_SECONDS \
            if operation in READ_RETRY_OPERATIONS else None
        while True:
            request_ids = []
            try:
                result = self.client.execute(code, on_request_id=request_ids.append)
            except WorkspaceConnectionError as exc:
                if exc.code != "unknown_outcome":
                    raise
                request_id = exc.request_id or (request_ids[-1] if request_ids else None)
                reconciled_result = None
                reconcile = getattr(self.client, "reconcile", None)
                if request_id is not None and callable(reconcile):
                    try:
                        observed = reconcile(request_id)
                    except WorkspaceConnectionError:
                        observed = None
                    if isinstance(observed, dict) and \
                            observed.get("status") == "recorded" and \
                            observed.get("request_id") == request_id:
                        job = observed.get("job")
                        candidate = observed.get("result")
                        if isinstance(job, dict) and \
                                job.get("request_id") == request_id and \
                                job.get("state") == "completed" and \
                                isinstance(candidate, dict) and \
                                candidate == job.get("result"):
                            reconciled_result = dict(candidate)
                if reconciled_result is None:
                    return {"status": "unknown", "operation": operation,
                            "request_id": request_id}
                reconciled_result.setdefault("request_id", request_id)
                reconciled_result.setdefault("context_id", "default")
                runtime_id = self.client.hello.get("runtime_id")
                if runtime_id is not None:
                    reconciled_result.setdefault("runtime_id", runtime_id)
                result = reconciled_result
            if result.get("status") != "ok":
                failed = {"status": "error", "operation": operation,
                          "error": result.get("error"),
                          "request_id": result.get("request_id")}
                if retry_deadline is not None and self._known_busy(failed):
                    remaining = retry_deadline - time.monotonic()
                    if remaining > 0:
                        time.sleep(min(READ_BUSY_RETRY_INTERVAL_SECONDS, remaining))
                        continue
                return failed
            if result.get("output_truncated") is True:
                return {"status": "error", "operation": operation,
                        "error": {"code": "response_truncated",
                                  "message": "workspace display result exceeded its output limit"},
                        "request_id": result.get("request_id")}
            try:
                value = self._output_json(result)
            except (TypeError, ValueError):
                return {"status": "error", "operation": operation,
                        "error": {"code": "invalid_result",
                                  "message": "display operation returned invalid JSON"}}
            if retry_deadline is not None and self._known_busy(value):
                remaining = retry_deadline - time.monotonic()
                if remaining > 0:
                    time.sleep(min(READ_BUSY_RETRY_INTERVAL_SECONDS, remaining))
                    continue
            if isinstance(value, dict) and value.get("status") in ("busy", "error"):
                value.setdefault("operation", operation)
                if result.get("request_id") is not None:
                    value.setdefault("request_id", result["request_id"])
            return value

    def status(self):
        return self._call("ui_status")

    def wake(self, seconds=10):
        if isinstance(seconds, bool) or not isinstance(seconds, int) or \
                not 1 <= seconds <= 30:
            return {"status": "error", "error": {
                "code": "invalid_display_wake_seconds",
                "message": "display wake duration must be an integer from 1 to 30 seconds"}}
        return self._call("ui_wake", (self.client.hello["runtime_id"], seconds))

    def edit_status(self, transfer_id):
        return self._call("edit_status", (transfer_id, self.client.hello["runtime_id"]))

    def source(self, source_name, offset=0, limit=SOURCE_SLICE_CHARS):
        limit = min(limit, SOURCE_SLICE_CHARS)
        return self._call("ui_source", (source_name, offset, limit))

    def read_source(self, source_name):
        offset = 0
        revision = None
        chunks = []
        total_chars = None
        while True:
            page = self.source(source_name, offset, SOURCE_SLICE_CHARS)
            if page.get("status") in ("unknown", "error", "busy"):
                return page
            if revision is None:
                revision = page.get("revision")
                total_chars = page.get("length")
                if revision is None and total_chars == 0 and page.get("text") == "":
                    return {"status": "ok", "source": source_name,
                            "revision": None, "byte_count": 0,
                            "source_bytes": b""}
            if page.get("revision") != revision or page.get("offset") != offset or \
                    page.get("length") != total_chars:
                return {"status": "error", "error": {
                    "code": "source_changed",
                    "message": "display source changed during ranged read"}}
            text = page.get("text")
            next_offset = page.get("next_offset")
            if not isinstance(text, str) or not isinstance(next_offset, int) or \
                    next_offset <= offset and page.get("has_more"):
                return {"status": "error", "error": {
                    "code": "invalid_source_page",
                    "message": "display source page did not advance"}}
            chunks.append(text)
            offset = next_offset
            if not page.get("has_more"):
                break
        source = "".join(chunks).encode("utf-8")
        digest = hashlib.sha256(source).hexdigest()
        if digest != revision:
            return {"status": "error", "error": {
                "code": "source_hash_mismatch",
                "message": "ranged source bytes do not match the reported SHA-256"}}
        return {"status": "ok", "source": source_name, "revision": revision,
                "byte_count": len(source), "source_bytes": source}

    def replace(self, source_path, transfer_id=None):
        source = Path(source_path).read_bytes()
        if not 1 <= len(source) <= MAX_SOURCE_BYTES:
            return {"status": "error", "error": {
                "code": "source_limit", "message": "source must be 1..20480 bytes"}}
        digest = hashlib.sha256(source).hexdigest()
        runtime_id = self.client.hello["runtime_id"]
        status = self.status()
        if status.get("status") in ("unknown", "error", "busy"):
            return status
        edit = status.get("edit", {})
        if transfer_id is None and edit.get("state") in ("receiving", "complete") and \
                edit.get("sha256") == digest:
            transfer_id = edit.get("transfer_id")
        if transfer_id is None:
            transfer_id = uuid.uuid4().hex
        active_revision = status.get("active_revision")
        begun = self._call("edit_begin", (transfer_id, runtime_id, active_revision,
                                           len(source), digest))
        if begun.get("status") == "unknown":
            return dict(begun, transfer_id=transfer_id,
                        reconcile="run display-ui status and inspect its edit offset before continuing")
        if begun.get("status") == "error":
            return begun

        acknowledged = begun.get("received_bytes", 0)
        if isinstance(acknowledged, bool) or not isinstance(acknowledged, int) or \
                not 0 <= acknowledged <= len(source):
            return {"status": "error", "transfer_id": transfer_id,
                    "error": {"code": "invalid_transfer_status",
                              "message": "server acknowledged an invalid source offset"}}
        while acknowledged < len(source):
            chunk = source[acknowledged:acknowledged + WRITE_CHUNK_BYTES]
            encoded = chunk.hex()
            code = ("import json,ubinascii\nprint(json.dumps(workspace.area('display')."
                    "edit_write(%s,%s,%d,ubinascii.unhexlify(%s))))") % (
                        self._literal(transfer_id), self._literal(runtime_id),
                        acknowledged, self._literal(encoded))
            if len(code.encode("utf-8")) > 4096:
                return {"status": "error", "transfer_id": transfer_id,
                        "error": {"code": "code_limit",
                                  "message": "source chunk exceeds workspace code limit"}}
            request_ids = []
            try:
                result = self.client.execute(code, on_request_id=request_ids.append)
                if result.get("status") != "ok":
                    return {"status": "error", "transfer_id": transfer_id,
                            "error": result.get("error")}
                written = self._output_json(result)
            except WorkspaceConnectionError as exc:
                if exc.code != "unknown_outcome":
                    raise
                written = {"status": "unknown",
                           "request_id": exc.request_id or
                               (request_ids[-1] if request_ids else None)}
            except (TypeError, ValueError):
                written = {"status": "error", "error": {
                    "code": "invalid_result",
                    "message": "source chunk returned invalid status"}}
            expected = acknowledged + len(chunk)
            if written.get("status") == "unknown":
                reconciled = self.edit_status(transfer_id)
                if reconciled.get("status") in ("unknown", "error"):
                    return dict(written, transfer_id=transfer_id,
                                acknowledged_offset=acknowledged,
                                reconcile_status=reconciled)
                observed = reconciled.get("received_bytes")
                if observed != expected:
                    return {"status": "unknown", "transfer_id": transfer_id,
                            "request_id": written.get("request_id"),
                            "acknowledged_offset": observed,
                            "replay": False}
                written = reconciled
            if written.get("status") == "error":
                return dict(written, transfer_id=transfer_id,
                            acknowledged_offset=acknowledged)
            if written.get("received_bytes") != expected:
                return {"status": "error", "transfer_id": transfer_id,
                        "acknowledged_offset": written.get("received_bytes"),
                        "error": {"code": "invalid_transfer_status",
                                  "message": "source offset did not advance by the written chunk"}}
            acknowledged = expected

        preview = self._call("edit_preview", (transfer_id, runtime_id, active_revision))
        if preview.get("status") == "unknown":
            return dict(preview, transfer_id=transfer_id, acknowledged_offset=acknowledged,
                        replay=False)
        if preview.get("status") == "error" or preview.get("valid") is not True:
            return dict(preview, status="error", transfer_id=transfer_id)
        committed = self._call("edit_commit", (transfer_id, runtime_id,
                                                active_revision))
        if committed.get("status") == "unknown":
            active = self.status()
            if active.get("active_revision") == digest and \
                    active.get("active_source") == "override":
                return {"status": "ok", "committed": True,
                        "transfer_id": transfer_id, "active_revision": digest,
                        "reconciled": True}
            return dict(committed, transfer_id=transfer_id,
                        acknowledged_offset=acknowledged,
                        active_revision=active.get("active_revision"), replay=False)
        if committed.get("status") == "error" or committed.get("committed") is not True:
            return dict(committed, status="error", transfer_id=transfer_id)
        return {"status": "ok", "committed": True,
                "transfer_id": transfer_id,
                "active_revision": committed.get("active_revision"),
                "bytes": len(source), "sha256": digest}

    def reset(self):
        current = self.status()
        if current.get("status") in ("unknown", "error", "busy"):
            return current
        runtime_id = self.client.hello["runtime_id"]
        result = self._call("ui_reset", (runtime_id, current.get("active_revision")))
        if result.get("status") == "unknown":
            after = self.status()
            if after.get("active_source") == "baseline":
                return {"status": "ok", "reset": True, "reconciled": True,
                        "active_revision": after.get("active_revision")}
            return dict(result, replay=False,
                        active_revision=after.get("active_revision"))
        if result.get("status") == "error" or result.get("reset") is not True:
            return dict(result, status="error")
        return {"status": "ok", "reset": True,
                "active_revision": result.get("active_revision"),
                "cleanup_error": result.get("cleanup_error")}

    def abort(self, transfer_id):
        result = self._call("edit_abort", (transfer_id,
                                           self.client.hello["runtime_id"]))
        if result.get("status") in ("unknown", "error"):
            return dict(result, transfer_id=transfer_id)
        if result.get("aborted") is not True:
            return dict(result, status="error")
        return {"status": "ok", "aborted": True,
                "transfer_id": transfer_id,
                "active_revision": result.get("active_revision")}
