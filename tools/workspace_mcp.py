#!/usr/bin/env python3
"""Generic local stdio MCP adapter for the Coffee controller and browser."""
import atexit
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import time
import uuid
from urllib.parse import urlsplit
from urllib.request import urlopen
from typing import Any

from mcp.server import MCPServer
from websockets.sync.client import connect

try:
    from .browser_workspace import (BrowserWorkspaceError, CDP, browser_identity,
                                    matching_targets)
    from .workspace_client import WorkspaceClient
    from .workspace_connection import (AuthenticationError, WorkspaceConnectionError,
                                       load_private_token)
    from .workspace_trace import TraceWriteError, TraceWriter
except ImportError:
    from browser_workspace import (BrowserWorkspaceError, CDP, browser_identity,
                                   matching_targets)
    from workspace_client import WorkspaceClient
    from workspace_connection import (AuthenticationError, WorkspaceConnectionError,
                                      load_private_token)
    from workspace_trace import TraceWriteError, TraceWriter


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_REGISTRY = ROOT / "tools/workspaces.json"
DEFAULT_TRACE_DIR = ROOT / ".local/mcp-traces"
MAX_CODE_BYTES = 4096
MAX_INSPECT_CHARS = 512
GENERIC_CAPABILITIES = frozenset(("eval", "contexts", "bounded-inspect",
                                  "request-journal", "workspace-framework",
                                  "source-slices"))
GENERIC_LIMITS = frozenset(("request_bytes", "code_bytes", "output_characters",
                            "value_repr_characters", "contexts",
                            "retained_handles", "request_journal",
                            "active_sessions", "inspect_characters",
                            "source_slice_characters"))


class MCPAdapterError(RuntimeError):
    def __init__(self, code, message, details=None):
        self.code = code
        self.message = message
        self.details = details or {}
        RuntimeError.__init__(self, message)


def _json_bytes(value):
    try:
        return len(json.dumps(value, ensure_ascii=False).encode("utf-8"))
    except BaseException:
        return 0


def _resolve_config_path(value):
    path = Path(value)
    if not path.is_absolute():
        path = ROOT / path
    return path.resolve()


class WorkspaceRegistry:
    """Local metadata only; secrets remain in referenced private config files."""

    def __init__(self, path=DEFAULT_REGISTRY):
        self.path = Path(path).resolve()
        try:
            data = json.loads(self.path.read_text())
        except BaseException as exc:
            raise MCPAdapterError("registry_unavailable",
                                  "local workspace registry is unavailable") from exc
        if not isinstance(data, dict) or data.get("schema_version") != 1 or \
                not isinstance(data.get("workspaces"), list):
            raise MCPAdapterError("registry_invalid", "local workspace registry is invalid")
        self.entries = {}
        for item in data["workspaces"]:
            if not isinstance(item, dict):
                raise MCPAdapterError("registry_invalid", "workspace entry is invalid")
            workspace_id = item.get("id")
            adapter = item.get("adapter")
            config_path = item.get("config_path")
            if not isinstance(workspace_id, str) or not workspace_id or \
                    len(workspace_id) > 64 or workspace_id in self.entries:
                raise MCPAdapterError("registry_invalid", "workspace identity is invalid or duplicated")
            if adapter not in ("controller", "browser") or \
                    not isinstance(config_path, str) or not config_path:
                raise MCPAdapterError("registry_invalid", "workspace adapter or config reference is invalid")
            entry = {
                "id": workspace_id,
                "title": str(item.get("title", workspace_id))[:120],
                "adapter": adapter,
                "config_path": config_path,
                "ui_entrypoints": [],
            }
            ui_items = item.get("ui_entrypoints", [])
            ui_reference = item.get("ui_entrypoint_ref")
            if not isinstance(ui_items, list) or (ui_reference is not None and
                                                   (not isinstance(ui_reference, str) or
                                                    not ui_reference or ui_items)):
                raise MCPAdapterError("registry_invalid",
                                      "UI entry points or reference are invalid")
            for ui in ui_items:
                if not isinstance(ui, dict):
                    raise MCPAdapterError("registry_invalid", "UI entry is invalid")
                target_id = ui.get("target_id")
                if target_id is not None and (not isinstance(target_id, str) or
                                               not target_id or len(target_id) > 160):
                    raise MCPAdapterError("registry_invalid",
                                          "configured UI target id is invalid")
                entry["ui_entrypoints"].append(dict(ui))
            if ui_reference is not None:
                entry["_ui_entrypoint_ref"] = ui_reference
            self.entries[workspace_id] = entry
        for entry in self.entries.values():
            reference = entry.pop("_ui_entrypoint_ref", None)
            if reference is None:
                continue
            source = self.entries.get(reference)
            if source is None or source is entry or \
                    source.get("_ui_entrypoint_ref") is not None or \
                    not source.get("ui_entrypoints"):
                raise MCPAdapterError("registry_invalid",
                                      "UI entry point reference must name a workspace with explicit UI configuration")
            entry["ui_entrypoints"] = [dict(ui) for ui in source["ui_entrypoints"]]

    def get(self, workspace_id):
        entry = self.entries.get(workspace_id)
        if entry is None:
            raise MCPAdapterError("workspace_missing", "configured workspace does not exist")
        return entry

    def config_path(self, entry):
        return _resolve_config_path(entry["config_path"])

    def load_endpoint_config(self, entry):
        path = self.config_path(entry)
        try:
            config = json.loads(path.read_text())
        except BaseException as exc:
            raise MCPAdapterError("workspace_config_unavailable",
                                  "private endpoint configuration is unavailable") from exc
        host = config.get("host") if isinstance(config, dict) else None
        port = config.get("port", 80) if isinstance(config, dict) else None
        if not isinstance(host, str) or not host or any(char in host for char in "/@?#") or \
                not isinstance(port, int) or isinstance(port, bool) or not 1 <= port <= 65535:
            raise MCPAdapterError("workspace_config_invalid",
                                  "private endpoint configuration is invalid")
        try:
            token = load_private_token(
                path.parent / "atomic-bigbang" / "workspace_secrets.board.py")
        except WorkspaceConnectionError as exc:
            raise MCPAdapterError("workspace_credentials_unavailable",
                                  "private controller token is unavailable") from exc
        return {"host": host, "port": port, "token": token}

    def ui_entry(self, entry, ui_id):
        for ui in entry.get("ui_entrypoints", []):
            if ui.get("id") == ui_id:
                return ui
        raise MCPAdapterError("ui_missing", "configured UI entry point does not exist")

    def inventory(self):
        return [{"workspace_id": entry["id"],
                 "title": entry["title"],
                 "adapter": entry["adapter"],
                 "remote_workspace_id": None,
                 "availability": "not_probed",
                 "ui_entrypoints": [
                     {"ui_id": ui.get("id"), "title": str(ui.get("title", ""))[:120],
                      "provider": ui.get("provider")}
                     for ui in entry.get("ui_entrypoints", [])]}
                for entry in self.entries.values()]


class BrowserProtocol:
    """Browser-level CDP connection used only for Target.createTarget."""

    def __init__(self, port, timeout=8):
        try:
            with urlopen("http://127.0.0.1:%d/json/version" % port,
                         timeout=timeout) as response:
                version = json.loads(response.read().decode("utf-8"))
            websocket_url = version.get("webSocketDebuggerUrl")
            if not isinstance(websocket_url, str):
                raise ValueError("local browser DevTools endpoint is unavailable")
            self.manager = connect(websocket_url, open_timeout=timeout,
                                   max_size=4 * 1024 * 1024, proxy=None,
                                   ping_interval=None, close_timeout=1)
            self.socket = self.manager.__enter__()
        except BaseException as exc:
            raise MCPAdapterError("browser_unavailable",
                                  "dedicated browser debugging endpoint is unavailable") from exc
        self.timeout = timeout
        self.next_id = 0

    def call(self, method, params=None, timeout=None):
        self.next_id += 1
        request_id = self.next_id
        try:
            self.socket.send(json.dumps({"id": request_id, "method": method,
                                         "params": params or {}}))
            deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError()
                response = json.loads(self.socket.recv(timeout=remaining))
                if response.get("id") != request_id:
                    continue
                if "error" in response:
                    raise MCPAdapterError("browser_command_failed",
                                          "browser target command failed")
                return response.get("result", {})
        except MCPAdapterError:
            raise
        except BaseException as exc:
            raise MCPAdapterError("browser_command_unknown",
                                  "browser target command outcome is unknown") from exc

    def close(self):
        try:
            self.manager.__exit__(None, None, None)
        except BaseException:
            pass


class AdapterSession:
    def __init__(self, session_id, workspace_id, entry, runtime_id,
                 remote_workspace_id, context_id="default", controller=None,
                 cdp=None, browser_session_id=None, target=None):
        self.session_id = session_id
        self.workspace_id = workspace_id
        self.entry = entry
        self.adapter = entry["adapter"]
        self.runtime_id = runtime_id
        self.remote_workspace_id = remote_workspace_id
        self.context_id = context_id
        self.controller = controller
        self.cdp = cdp
        self.browser_session_id = browser_session_id
        self.target = target or {}
        self.sequence = 0
        self.invalidated = False
        self.lock = threading.RLock()

    def close(self):
        with self.lock:
            if self.adapter == "controller" and self.controller is not None:
                try:
                    self.controller.__exit__(None, None, None)
                except BaseException:
                    pass
                self.controller = None
            elif self.adapter == "browser" and self.cdp is not None:
                try:
                    self.cdp.close()
                except BaseException:
                    pass
                self.cdp = None
            self.invalidated = True


def _framework_bootstrap(framework):
    if not isinstance(framework, dict):
        return None
    result = {}
    identity = framework.get("framework")
    if isinstance(identity, dict):
        result["framework"] = {
            key: identity[key][:80]
            for key in ("id", "version")
            if isinstance(identity.get(key), str) and identity[key]
        }
    for key, limit in (("root_binding", 64), ("instructions", 512),
                       ("documentation_ref", 160), ("source_revision", 160)):
        value = framework.get(key)
        if isinstance(value, str) and value:
            result[key] = value[:limit]
    return result


def _controller_bootstrap(entry, hello, adapter_session_id):
    allowed_limits = {key: value for key, value in hello.get("limits", {}).items()
                      if key in GENERIC_LIMITS}
    allowed_capabilities = [value for value in hello.get("capabilities", [])
                            if value in GENERIC_CAPABILITIES]
    framework = _framework_bootstrap(hello.get("framework"))
    return {"status": "ok", "workspace_id": entry["id"],
            "remote_workspace_id": hello.get("workspace_id"),
            "runtime_id": hello.get("runtime_id"),
            "session_id": adapter_session_id,
            "remote_session_id": hello.get("session_id"),
            "context_id": "default",
            "language": hello.get("language"),
            "runtime": hello.get("runtime"),
            "protocol": hello.get("code_mode"),
            "capabilities": allowed_capabilities,
            "limits": allowed_limits,
            "framework": framework}


class WorkspaceMCPService:
    """Seven generic operations over configured controller/browser runtimes."""

    def __init__(self, registry_path=DEFAULT_REGISTRY, trace_dir=DEFAULT_TRACE_DIR,
                 timeout=15):
        self.registry = WorkspaceRegistry(registry_path)
        self.trace = TraceWriter(trace_dir)
        self.timeout = timeout
        self.sessions = {}
        self.sessions_lock = threading.RLock()
        self._launched_processes = []

    def _trace_begin(self, operation, workspace_id, metadata=None):
        try:
            return self.trace.begin(operation, workspace_id, metadata)
        except TraceWriteError:
            return None

    def _trace_finish(self, span, result, status=None, response_bytes=None,
                      output_bytes=None, truncated=None, error_code=None):
        if span is None:
            result.setdefault("trace_id", None)
            result.setdefault("trace_path", None)
            result.setdefault("trace_status", "write_failed")
            return result
        try:
            self.trace.finish(
                span,
                status or result.get("status", "error"),
                response_bytes=_json_bytes(result) if response_bytes is None else response_bytes,
                output_bytes=output_bytes,
                truncated=truncated,
                error_code=error_code)
            result["trace_status"] = "recorded"
        except TraceWriteError:
            result["trace_status"] = "write_failed_after_operation"
        result["trace_id"] = span.trace_id
        result["trace_path"] = str(span.path)
        return result

    def _trace_failure(self, operation, workspace_id):
        return {"status": "error",
                "error": {"code": "trace_write_failed",
                          "message": "interaction trace could not be persisted; operation was not started"},
                "workspace_id": workspace_id,
                "operation": operation,
                "trace_id": None,
                "trace_path": None,
                "trace_status": "write_failed"}

    def _error(self, span, workspace_id, operation, code, message,
               details=None):
        result = {"status": "error", "workspace_id": workspace_id,
                  "operation": operation,
                  "error": {"code": code, "message": message}}
        if details:
            result.update(details)
        return self._trace_finish(span, result, "error", error_code=code)

    def _entry(self, workspace_id):
        try:
            return self.registry.get(workspace_id)
        except MCPAdapterError:
            raise

    def _safe_bootstrap(self, entry, desc, session_id, remote_session_id=None):
        framework = _framework_bootstrap(desc.get("framework"))
        language = desc.get("language")
        runtime = desc.get("runtime")
        limits = {key: value for key, value in desc.get("limits", {}).items()
                  if key in GENERIC_LIMITS}
        capabilities = [value for value in desc.get("capabilities", [])
                        if value in GENERIC_CAPABILITIES]
        response = {
            "status": "ok",
            "workspace_id": entry["id"],
            "remote_workspace_id": desc.get("workspace_id") or
                (framework or {}).get("workspace_id"),
            "runtime_id": desc.get("runtime_id") or
                (framework or {}).get("runtime_id"),
            "session_id": session_id,
            "context_id": "default",
            "language": language,
            "runtime": runtime,
            "capabilities": capabilities,
            "limits": limits,
            "framework": framework,
        }
        if desc.get("code_mode"):
            response["protocol"] = desc.get("code_mode")
        if desc.get("remote_runtime_id"):
            response["remote_runtime_id"] = desc.get("remote_runtime_id")
        if "peer_workspace_id" in desc:
            response["peer_workspace_id"] = desc.get("peer_workspace_id")
        if remote_session_id:
            response["remote_session_id"] = remote_session_id
        return response

    def _invalidate_session(self, session):
        session.invalidated = True
        if session.adapter == "controller" and session.controller is not None:
            try:
                session.controller.__exit__(None, None, None)
            except BaseException:
                pass
            session.controller = None
        elif session.adapter == "browser" and session.cdp is not None:
            try:
                session.cdp.close()
            except BaseException:
                pass
            session.cdp = None

    def _close_browser_remote_session(self, session):
        """Release one known page session without touching its code or effects."""
        remote_id = session.browser_session_id
        target_id = session.target.get("id")
        if not isinstance(remote_id, str) or not remote_id:
            return {"status": "unconfirmed", "reason": "remote_session_id_missing"}
        if not isinstance(target_id, str) or not target_id:
            return {"status": "unconfirmed", "reason": "target_identity_missing"}

        cdp = None
        try:
            ui = self.registry.ui_entry(session.entry, "default")
            config = self._browser_target_config(self._browser_url(ui))
            port = self._debug_port(ui)
            targets = matching_targets(config, port)
            matches = [target for target in targets if target.get("id") == target_id]
            if len(matches) != 1:
                return {"status": "unconfirmed", "reason": "target_unavailable"}
            cdp = CDP(matches[0], timeout=min(self.timeout, 3))
            description = cdp.evaluate(
                "window.workspace && workspace.describe()",
                timeout=min(self.timeout, 2))
            if not isinstance(description, dict) or description.get("status") != "ok":
                return {"status": "unconfirmed", "reason": "runtime_unavailable"}
            current_runtime = description.get("runtime_id")
            if current_runtime != session.runtime_id:
                return {"status": "unconfirmed", "reason": "runtime_changed",
                        "expected_runtime": session.runtime_id,
                        "observed_runtime": current_runtime}
            closed = cdp.evaluate(
                "window.workspace.closeSession(%s)" % json.dumps(remote_id),
                timeout=min(self.timeout, 2))
            if isinstance(closed, dict) and closed.get("status") == "disconnected" and \
                    closed.get("session_id") == remote_id:
                return {"status": "confirmed"}
            return {"status": "unconfirmed", "reason": "close_not_confirmed"}
        except MCPAdapterError as exc:
            return {"status": "unconfirmed", "reason": exc.code}
        except BaseException as exc:
            return {"status": "unconfirmed", "reason": type(exc).__name__[:64]}
        finally:
            if cdp is not None:
                try:
                    cdp.close()
                except BaseException:
                    pass

    def list_workspaces(self):
        operation = "list_workspaces"
        span = self._trace_begin(operation, None)
        if span is None:
            return self._trace_failure(operation, None)
        result = {"status": "ok", "workspaces": self.registry.inventory()}
        return self._trace_finish(span, result, "ok")

    def connect(self, workspace_id):
        operation = "connect"
        span = self._trace_begin(operation, workspace_id)
        if span is None:
            return self._trace_failure(operation, workspace_id)
        try:
            entry = self._entry(workspace_id)
            if entry["adapter"] == "controller":
                config = self.registry.load_endpoint_config(entry)
                client = WorkspaceClient(config, timeout=self.timeout)
                client.__enter__()
                hello = client.hello
                adapter_session_id = "mcp-" + uuid.uuid4().hex
                session = AdapterSession(
                    adapter_session_id, workspace_id, entry,
                    hello.get("runtime_id"), hello.get("workspace_id"),
                    context_id="default", controller=client)
                with self.sessions_lock:
                    self.sessions[adapter_session_id] = session
                self.trace.annotate(
                    span, session_id=adapter_session_id,
                    runtime_id=session.runtime_id,
                    remote_workspace_id=session.remote_workspace_id,
                    context_id="default")
                result = _controller_bootstrap(entry, hello, adapter_session_id)
                return self._trace_finish(span, result, "ok")

            if entry["adapter"] == "browser":
                session, desc, ui_id = self._connect_browser(entry)
                with self.sessions_lock:
                    self.sessions[session.session_id] = session
                self.trace.annotate(
                    span, session_id=session.session_id,
                    runtime_id=session.runtime_id,
                    remote_workspace_id=session.remote_workspace_id,
                    context_id="default", ui_id=ui_id,
                    target_id=session.target.get("id"))
                result = self._safe_bootstrap(
                    entry, desc, session.session_id,
                    remote_session_id=session.browser_session_id)
                result["ui_id"] = ui_id
                result["target_id"] = session.target.get("id")
                return self._trace_finish(span, result, "ok")

            return self._error(span, workspace_id, operation,
                               "unsupported_adapter",
                               "configured workspace adapter is unsupported")
        except MCPAdapterError as exc:
            if exc.code == "ui_required":
                result = {"status": "ui_required", "workspace_id": workspace_id,
                          "error": {"code": exc.code, "message": exc.message},
                          "next_action": {"tool": "open_ui",
                                          "workspace_id": workspace_id,
                                          "ui_id": exc.details.get("ui_id", "default")}}
                if exc.details.get("target_ids") is not None:
                    result["target_ids"] = exc.details["target_ids"]
                return self._trace_finish(span, result, "ui_required",
                                          error_code=exc.code)
            return self._error(span, workspace_id, operation, exc.code,
                               exc.message, exc.details)
        except AuthenticationError:
            return self._error(span, workspace_id, operation,
                               "authentication_failed",
                               "workspace authentication was rejected")
        except (WorkspaceConnectionError, OSError, TimeoutError):
            return self._error(span, workspace_id, operation,
                               "connection_failed",
                               "workspace connection could not be established")
        except BaseException as exc:
            return self._error(span, workspace_id, operation,
                               "adapter_error",
                               "workspace connection failed",
                               {"error_type": type(exc).__name__[:64]})

    def _connect_browser(self, entry):
        ui_id = "default"
        ui, target, cdp = self._attach_browser(entry, ui_id)
        try:
            description = cdp.evaluate(
                "window.workspace && workspace.describe()",
                timeout=min(self.timeout, 8))
            if not isinstance(description, dict) or description.get("status") != "ok":
                raise MCPAdapterError("ui_required",
                                      "browser workspace runtime is not ready",
                                      {"ui_id": ui_id})
            opened = cdp.evaluate("window.workspace.openSession()",
                                  timeout=min(self.timeout, 8))
            if not isinstance(opened, dict) or opened.get("status") != "ok":
                raise MCPAdapterError("session_busy",
                                      "browser runtime could not open a session",
                                      {"ui_id": ui_id})
            session_id = "mcp-" + uuid.uuid4().hex
            session = AdapterSession(
                session_id, entry["id"], entry, description.get("runtime_id"),
                description.get("workspace_id") or
                    (description.get("framework") or {}).get("workspace_id"),
                context_id="default", cdp=cdp,
                browser_session_id=opened.get("session_id"), target=target)
            return session, description, ui_id
        except BaseException:
            try:
                cdp.close()
            except BaseException:
                pass
            raise

    def _attach_browser(self, entry, ui_id="default"):
        """Attach to one already-open configured page; never launch from here."""
        ui = self.registry.ui_entry(entry, ui_id)
        if ui.get("provider") != "browser":
            raise MCPAdapterError("unsupported_provider",
                                  "configured UI provider is unsupported",
                                  {"ui_id": ui_id})
        url = self._browser_url(ui)
        config = self._browser_target_config(url)
        port = self._debug_port(ui)
        try:
            browser_identity(port)
            pages = matching_targets(config, port)
        except BaseException as exc:
            raise MCPAdapterError("ui_required",
                                  "open the configured browser UI before connecting",
                                  {"ui_id": ui_id}) from exc
        target = self._select_browser_target(ui, pages)
        if target is None:
            raise MCPAdapterError("ui_required",
                                  "open the configured browser UI before connecting",
                                  {"ui_id": ui_id})
        try:
            cdp = CDP(target, timeout=self.timeout)
        except BaseException as exc:
            raise MCPAdapterError("browser_unavailable",
                                  "configured browser page could not be attached",
                                  {"ui_id": ui_id}) from exc
        return ui, target, cdp

    def _select_browser_target(self, ui, pages):
        target_id = ui.get("target_id")
        if target_id is not None:
            matches = [page for page in pages if page.get("id") == target_id]
            if len(matches) != 1:
                raise MCPAdapterError(
                    "configured_target_missing",
                    "configured browser target id is not an open workspace page",
                    {"ui_id": ui.get("id"), "target_id": target_id})
            return matches[0]
        if len(pages) > 1:
            raise MCPAdapterError(
                "ambiguous_target",
                "multiple matching browser pages are open; configure a target id",
                {"ui_id": ui.get("id"),
                 "target_ids": [item.get("id") for item in pages]})
        return pages[0] if pages else None

    def _debug_port(self, ui):
        address = ui.get("debug_address")
        port = ui.get("debug_port")
        if address != "127.0.0.1" or not isinstance(port, int) or \
                isinstance(port, bool) or not 1 <= port <= 65535:
            raise MCPAdapterError("ui_config_invalid",
                                  "browser debugging must use a valid loopback endpoint")
        return port

    def _browser_url(self, ui):
        url = ui.get("url")
        if not isinstance(url, str) or len(url) > 512:
            raise MCPAdapterError("ui_config_invalid",
                                  "static dashboard URL is missing or invalid")
        parsed = urlsplit(url)
        if parsed.scheme != "http" or not parsed.hostname or parsed.username or \
                parsed.password or parsed.query or parsed.fragment or \
                not parsed.path.startswith("/") or parsed.path.startswith("//"):
            raise MCPAdapterError("ui_config_invalid",
                                  "static dashboard URL must be a plain HTTP origin")
        return url

    def _browser_target_config(self, url):
        parsed = urlsplit(url)
        return {"host": parsed.hostname, "port": parsed.port or 80}

    def _ensure_dashboard(self, url):
        parsed = urlsplit(url)
        try:
            with urlopen(url, timeout=1) as response:
                if response.status == 200:
                    return
        except BaseException:
            pass
        if parsed.hostname not in ("127.0.0.1", "localhost", "::1"):
            raise MCPAdapterError("dashboard_unavailable",
                                  "configured off-board dashboard host is unavailable")
        port = parsed.port or 80
        command = [sys.executable, str(ROOT / "tools" / "serve_dashboard.py"),
                   "--host", parsed.hostname, "--port", str(port)]
        try:
            process = subprocess.Popen(
                command, cwd=str(ROOT), stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                close_fds=True, start_new_session=True)
            self._launched_processes.append(process)
        except BaseException as exc:
            raise MCPAdapterError("dashboard_start_failed",
                                  "off-board dashboard could not be started") from exc
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            try:
                with urlopen(url, timeout=1) as response:
                    if response.status == 200:
                        return
            except BaseException:
                time.sleep(0.1)
        raise MCPAdapterError("dashboard_start_failed",
                              "off-board dashboard did not become available")

    def _launch_browser(self, ui, url, port):
        profile_value = ui.get("profile_dir")
        binary_value = ui.get("chrome_binary")
        if not isinstance(profile_value, str) or not isinstance(binary_value, str):
            raise MCPAdapterError("ui_config_invalid",
                                  "browser binary or dedicated profile is not configured")
        profile = _resolve_config_path(profile_value)
        local_root = (ROOT / ".local").resolve()
        if local_root not in profile.parents:
            raise MCPAdapterError("ui_config_invalid",
                                  "browser profile must remain inside the private project directory")
        binary = Path(binary_value)
        if not binary.is_absolute() or not binary.is_file() or not os.access(binary, os.X_OK):
            raise MCPAdapterError("browser_unavailable",
                                  "configured headed browser binary is unavailable")
        try:
            profile.mkdir(mode=0o700, parents=True, exist_ok=True)
            os.chmod(profile, 0o700)
            command = [
                str(binary),
                "--user-data-dir=" + str(profile),
                "--remote-debugging-address=127.0.0.1",
                "--remote-debugging-port=" + str(port),
                "--no-first-run",
                "--no-default-browser-check",
                "--new-window",
                url,
            ]
            process = subprocess.Popen(
                command, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, close_fds=True, start_new_session=True)
            self._launched_processes.append(process)
        except BaseException as exc:
            raise MCPAdapterError("browser_launch_failed",
                                  "dedicated headed browser could not be started") from exc

    def _wait_for_browser(self, port, timeout=20):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                return browser_identity(port)
            except BaseException:
                time.sleep(0.2)
        raise MCPAdapterError("browser_unavailable",
                              "dedicated loopback browser endpoint did not start")

    def _wait_for_target(self, config, port, target_id, timeout=15):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                pages = matching_targets(config, port)
                matches = [page for page in pages
                           if page.get("id") == target_id]
                if matches:
                    return matches[0]
            except BaseException:
                pass
            time.sleep(0.2)
        raise MCPAdapterError("browser_target_timeout",
                              "workspace page did not become available")

    def open_ui(self, workspace_id, ui_id="default"):
        operation = "open_ui"
        span = self._trace_begin(operation, workspace_id, {"ui_id": ui_id})
        if span is None:
            return self._trace_failure(operation, workspace_id)
        try:
            entry = self._entry(workspace_id)
            ui = self.registry.ui_entry(entry, ui_id)
            provider = ui.get("provider")
            if provider != "browser":
                return self._error(span, workspace_id, operation,
                                   "unsupported_provider",
                                   "configured UI provider is unsupported",
                                   {"ui_id": ui_id, "provider": provider})
            url = self._browser_url(ui)
            browser_config = self._browser_target_config(url)
            port = self._debug_port(ui)
            self._ensure_dashboard(url)
            configured_target_id = ui.get("target_id")
            action = "activated"
            try:
                identity = browser_identity(port)
            except BaseException as exc:
                if configured_target_id is not None:
                    raise MCPAdapterError(
                        "configured_target_missing",
                        "configured browser target cannot be verified while the browser is unavailable",
                        {"ui_id": ui_id, "target_id": configured_target_id}) from exc
                self._launch_browser(ui, url, port)
                identity = self._wait_for_browser(port)
                action = "launched"

            pages = matching_targets(browser_config, port)
            target = self._select_browser_target(ui, pages)
            if target is None:
                browser = BrowserProtocol(port, timeout=min(self.timeout, 8))
                try:
                    created = browser.call("Target.createTarget", {
                        "url": url, "newWindow": False, "background": False,
                        "focus": True,
                    })
                finally:
                    browser.close()
                target_id = created.get("targetId")
                if not isinstance(target_id, str) or not target_id:
                    raise MCPAdapterError("browser_target_failed",
                                          "browser did not create a page target")
                target = self._wait_for_target(browser_config, port, target_id)
                action = "opened"

            cdp = CDP(target, timeout=min(self.timeout, 8))
            try:
                cdp.call("Page.bringToFront", timeout=min(self.timeout, 5))
                ready = False
                try:
                    state = cdp.evaluate(
                        "window.workspace && workspace.describe()",
                        timeout=3)
                    ready = isinstance(state, dict) and state.get("status") == "ok"
                except BrowserWorkspaceError:
                    ready = False
            finally:
                cdp.close()

            self.trace.annotate(span, ui_id=ui_id, target_id=target.get("id"))
            result = {"status": "ok", "workspace_id": workspace_id,
                      "ui": {"id": ui_id,
                             "title": str(ui.get("title", ""))[:120],
                             "provider": "browser",
                             "target_id": target.get("id"),
                             "url": target.get("url"),
                             "action": action,
                             "runtime_ready": ready,
                             "browser": identity.get("browser")}}
            return self._trace_finish(span, result, "ok")
        except MCPAdapterError as exc:
            return self._error(span, workspace_id, operation, exc.code,
                               exc.message, exc.details)
        except BaseException as exc:
            return self._error(span, workspace_id, operation,
                               "ui_provider_error",
                               "configured UI provider could not open the interface",
                               {"error_type": type(exc).__name__[:64]})

    def _result_size_metadata(self, response):
        output = response.get("output", "") if isinstance(response, dict) else ""
        output_bytes = len(output.encode("utf-8")) if isinstance(output, str) else 0
        truncated = bool(response.get("output_truncated") or
                         response.get("value_truncated") or
                         response.get("truncated")) if isinstance(response, dict) else False
        return _json_bytes(response), output_bytes, truncated

    def _envelope(self, session, response):
        envelope = {
            "status": response.get("status", "error"),
            "completion": response.get("completion", "complete"),
            "workspace_id": session.workspace_id,
            "remote_workspace_id": session.remote_workspace_id,
            "runtime_id": session.runtime_id,
            "session_id": session.session_id,
            "context_id": response.get("context_id", session.context_id),
        }
        for key in ("request_id", "output", "output_truncated", "value",
                    "value_truncated", "type", "handle", "error",
                    "duplicate", "truncated"):
            if key in response:
                envelope[key] = response[key]
        return envelope

    def _get_session(self, session_id):
        with self.sessions_lock:
            return self.sessions.get(session_id)

    def execute(self, session_id, code):
        session = self._get_session(session_id)
        workspace_id = session.workspace_id if session else None
        runtime_id = session.runtime_id if session else None
        request_bytes = len(code.encode("utf-8")) if isinstance(code, str) else 0
        span = self._trace_begin(
            "execute", workspace_id,
            {"session_id": session_id, "runtime_id": runtime_id,
             "context_id": "default", "request_bytes": request_bytes})
        if span is None:
            return self._trace_failure("execute", workspace_id)
        if session is None:
            return self._error(span, workspace_id, "execute", "session_missing",
                               "connected session does not exist")
        if not isinstance(code, str):
            return self._error(span, workspace_id, "execute", "invalid_code",
                               "code must be a string")
        if request_bytes > MAX_CODE_BYTES:
            return self._error(span, workspace_id, "execute", "code_limit",
                               "code exceeds the adapter limit")

        request_id = [None]
        try:
            with session.lock:
                if session.invalidated:
                    raise MCPAdapterError("session_invalidated",
                                          "session is invalidated; reconnect before executing")
                if session.adapter == "controller":
                    def admit_controller(value):
                        request_id[0] = value
                        self.trace.admit(span, value, request_bytes)
                    response = session.controller.execute(
                        code, context_id=session.context_id,
                        on_request_id=admit_controller)
                else:
                    current = session.cdp.evaluate(
                        "window.workspace && workspace.describe()",
                        timeout=min(self.timeout, 5))
                    if not isinstance(current, dict) or current.get("status") != "ok" or \
                            current.get("runtime_id") != session.runtime_id:
                        raise MCPAdapterError("runtime_changed",
                                              "browser page runtime changed; reconnect before executing")
                    session.sequence += 1
                    request_id[0] = "%s:%d" % (
                        session.browser_session_id, session.sequence)
                    self.trace.admit(span, request_id[0], request_bytes)
                    expression = "window.workspace.execute(%s,%s,%s,%s)" % (
                        json.dumps(session.browser_session_id),
                        json.dumps(code),
                        json.dumps(session.runtime_id),
                        json.dumps(request_id[0]))
                    response = session.cdp.evaluate(expression, timeout=self.timeout)
            if not isinstance(response, dict):
                raise WorkspaceConnectionError("workspace returned a malformed result")
            envelope = self._envelope(session, response)
            response_bytes, output_bytes, truncated = self._result_size_metadata(response)
            self._trace_finish(span, envelope, response.get("status", "error"),
                               response_bytes=response_bytes,
                               output_bytes=output_bytes,
                               truncated=truncated,
                               error_code=(response.get("error") or {}).get("code"))
            return envelope
        except TraceWriteError:
            self._invalidate_session(session)
            return self._error(span, workspace_id, "execute", "trace_write_failed",
                               "request identity could not be persisted; code was not sent")
        except MCPAdapterError as exc:
            if exc.code in ("runtime_changed", "session_invalidated"):
                self._invalidate_session(session)
            return self._error(span, workspace_id, "execute", exc.code,
                               exc.message, exc.details)
        except (WorkspaceConnectionError, BrowserWorkspaceError, OSError,
                TimeoutError) as exc:
            if request_id[0] is not None:
                self._invalidate_session(session)
                result = {"status": "unknown", "completion": "unknown",
                          "automatic_retry": False,
                          "workspace_id": session.workspace_id,
                          "remote_workspace_id": session.remote_workspace_id,
                          "runtime_id": session.runtime_id,
                          "session_id": session.session_id,
                          "context_id": session.context_id,
                          "request_id": request_id[0],
                          "error": {"code": "outcome_unknown",
                                    "message": "request may have completed; reconcile before acting"}}
                self._trace_finish(span, result, "unknown",
                                   error_code="outcome_unknown")
                return result
            return self._error(span, workspace_id, "execute",
                               "connection_failed", "request was not admitted")
        except BaseException as exc:
            if request_id[0] is not None:
                self._invalidate_session(session)
                result = {"status": "unknown", "completion": "unknown",
                          "automatic_retry": False,
                          "workspace_id": session.workspace_id,
                          "remote_workspace_id": session.remote_workspace_id,
                          "runtime_id": session.runtime_id,
                          "session_id": session.session_id,
                          "context_id": session.context_id,
                          "request_id": request_id[0],
                          "error": {"code": "outcome_unknown",
                                    "message": "request may have completed; reconcile before acting"}}
                self._trace_finish(span, result, "unknown",
                                   error_code=type(exc).__name__[:64])
                return result
            return self._error(span, workspace_id, "execute", "adapter_error",
                               "request failed before admission",
                               {"error_type": type(exc).__name__[:64]})

    def inspect_result(self, session_id, handle, max_chars=MAX_INSPECT_CHARS):
        session = self._get_session(session_id)
        workspace_id = session.workspace_id if session else None
        runtime_id = session.runtime_id if session else None
        span = self._trace_begin(
            "inspect_result", workspace_id,
            {"session_id": session_id, "runtime_id": runtime_id,
             "context_id": "default"})
        if span is None:
            return self._trace_failure("inspect_result", workspace_id)
        if session is None:
            return self._error(span, workspace_id, "inspect_result",
                               "session_missing", "connected session does not exist")
        if not isinstance(max_chars, int) or isinstance(max_chars, bool):
            return self._error(span, workspace_id, "inspect_result",
                               "invalid_limit", "max_chars must be an integer")
        max_chars = max(1, min(max_chars, MAX_INSPECT_CHARS))
        request_id = [None]
        try:
            with session.lock:
                if session.invalidated:
                    raise MCPAdapterError("session_invalidated",
                                          "session is invalidated; reconnect before inspection")
                if session.adapter == "controller":
                    def admit_inspection(value):
                        request_id[0] = value
                        self.trace.admit(span, value)
                    response = session.controller.inspect(
                        handle, context_id=session.context_id,
                        max_chars=max_chars, on_request_id=admit_inspection)
                else:
                    current = session.cdp.evaluate(
                        "window.workspace && workspace.describe()",
                        timeout=min(self.timeout, 5))
                    if not isinstance(current, dict) or current.get("status") != "ok" or \
                            current.get("runtime_id") != session.runtime_id:
                        raise MCPAdapterError("runtime_changed",
                                              "browser page runtime changed; result handle is stale")
                    expression = "window.workspace.inspectResult(%s,%d,%s)" % (
                        json.dumps(handle), max_chars, json.dumps(session.runtime_id))
                    response = session.cdp.evaluate(expression, timeout=self.timeout)
            if not isinstance(response, dict):
                raise WorkspaceConnectionError("workspace returned a malformed inspection")
            envelope = self._envelope(session, response)
            response_bytes, output_bytes, truncated = self._result_size_metadata(response)
            self._trace_finish(span, envelope, response.get("status", "error"),
                               response_bytes=response_bytes,
                               output_bytes=output_bytes,
                               truncated=truncated,
                               error_code=(response.get("error") or {}).get("code"))
            return envelope
        except TraceWriteError:
            self._invalidate_session(session)
            return self._error(span, workspace_id, "inspect_result",
                               "trace_write_failed",
                               "inspection identity could not be persisted")
        except MCPAdapterError as exc:
            if exc.code in ("runtime_changed", "session_invalidated"):
                self._invalidate_session(session)
            return self._error(span, workspace_id, "inspect_result", exc.code,
                               exc.message, exc.details)
        except (WorkspaceConnectionError, BrowserWorkspaceError, OSError,
                TimeoutError):
            self._invalidate_session(session)
            if request_id[0] is not None:
                result = {"status": "unknown", "completion": "unknown",
                          "automatic_retry": False,
                          "workspace_id": session.workspace_id,
                          "remote_workspace_id": session.remote_workspace_id,
                          "runtime_id": session.runtime_id,
                          "session_id": session.session_id,
                          "context_id": session.context_id,
                          "request_id": request_id[0],
                          "error": {"code": "outcome_unknown",
                                    "message": "inspection outcome is unknown; reconnect before retrying"}}
                self._trace_finish(span, result, "unknown",
                                   error_code="outcome_unknown")
                return result
            return self._error(span, workspace_id, "inspect_result",
                               "connection_failed", "inspection failed")

    def _active_controller(self, workspace_id):
        with self.sessions_lock:
            for session in self.sessions.values():
                if session.workspace_id == workspace_id and \
                        session.adapter == "controller" and \
                        not session.invalidated and session.controller is not None:
                    return session
        return None

    def reconcile(self, workspace_id, runtime_id, request_id):
        span = self._trace_begin(
            "reconcile", workspace_id, {"runtime_id": runtime_id})
        if span is None:
            return self._trace_failure("reconcile", workspace_id)
        try:
            self.trace.reference(span, request_id)
        except TraceWriteError:
            return self._error(span, workspace_id, "reconcile",
                               "trace_write_failed",
                               "request identity could not be persisted")
        if not isinstance(runtime_id, str) or not runtime_id or \
                not isinstance(request_id, str) or not request_id or len(request_id) > 128:
            return self._error(span, workspace_id, "reconcile",
                               "invalid_request_identity",
                               "runtime_id and bounded request_id are required")
        try:
            entry = self._entry(workspace_id)
            if entry["adapter"] == "controller":
                active = self._active_controller(workspace_id)
                temporary = None
                if active is None:
                    temporary = WorkspaceClient(
                        self.registry.load_endpoint_config(entry), timeout=self.timeout)
                    temporary.__enter__()
                    client = temporary
                    remote_workspace_id = client.hello.get("workspace_id")
                    current_runtime = client.hello.get("runtime_id")
                else:
                    active.lock.acquire()
                    client = active.controller
                    remote_workspace_id = active.remote_workspace_id
                    current_runtime = active.runtime_id
                try:
                    if current_runtime != runtime_id:
                        result = {"status": "runtime_changed",
                                  "workspace_id": workspace_id,
                                  "remote_workspace_id": remote_workspace_id,
                                  "expected_runtime": runtime_id,
                                  "runtime_id": current_runtime,
                                  "request_id": request_id}
                    else:
                        server_result = client.reconcile(request_id)
                        status = server_result.get("status")
                        if status == "recorded":
                            result = {"status": "recorded",
                                      "workspace_id": workspace_id,
                                      "remote_workspace_id": remote_workspace_id,
                                      "runtime_id": current_runtime,
                                      "request_id": request_id,
                                      "result": server_result.get("result")}
                        elif status == "pending":
                            job = server_result.get("job") or {}
                            result = {"status": "pending",
                                      "workspace_id": workspace_id,
                                      "remote_workspace_id": remote_workspace_id,
                                      "runtime_id": current_runtime,
                                      "request_id": request_id,
                                      "job_id": server_result.get("job_id") or
                                          job.get("job_id"),
                                      "job_state": job.get("state", "pending")}
                        elif status == "runtime_changed":
                            result = {"status": "runtime_changed",
                                      "workspace_id": workspace_id,
                                      "remote_workspace_id": remote_workspace_id,
                                      "expected_runtime": runtime_id,
                                      "runtime_id": current_runtime,
                                      "request_id": request_id}
                        else:
                            result = {"status": "unknown",
                                      "journal_status": "unavailable_or_expired",
                                      "workspace_id": workspace_id,
                                      "remote_workspace_id": remote_workspace_id,
                                      "runtime_id": current_runtime,
                                      "request_id": request_id,
                                      "reason": server_result.get("reason", "not_retained")}
                finally:
                    if active is not None:
                        active.lock.release()
                    if temporary is not None:
                        temporary.__exit__(None, None, None)
            elif entry["adapter"] == "browser":
                result = self._reconcile_browser(entry, workspace_id,
                                                 runtime_id, request_id)
            else:
                raise MCPAdapterError("unsupported_adapter",
                                      "workspace adapter is unsupported")
            response_bytes, output_bytes, truncated = self._result_size_metadata(result)
            self._trace_finish(span, result, result.get("status", "unknown"),
                               response_bytes=response_bytes,
                               output_bytes=output_bytes,
                               truncated=truncated,
                               error_code=result.get("error", {}).get("code"))
            return result
        except MCPAdapterError as exc:
            return self._error(span, workspace_id, "reconcile", exc.code,
                               exc.message, exc.details)
        except (WorkspaceConnectionError, AuthenticationError, OSError,
                TimeoutError):
            result = {"status": "unknown", "journal_status": "unavailable",
                      "workspace_id": workspace_id, "runtime_id": runtime_id,
                      "request_id": request_id,
                      "reason": "workspace journal could not be queried"}
            self._trace_finish(span, result, "unknown",
                               response_bytes=_json_bytes(result),
                               error_code="journal_unavailable")
            return result

    def _reconcile_browser(self, entry, workspace_id, runtime_id, request_id):
        try:
            ui, target, cdp = self._attach_browser(entry, "default")
        except MCPAdapterError as exc:
            return {"status": "unknown", "journal_status": "unavailable",
                    "workspace_id": workspace_id, "runtime_id": runtime_id,
                    "request_id": request_id, "reason": exc.code}
        try:
            description = cdp.evaluate(
                "window.workspace && workspace.describe()",
                timeout=min(self.timeout, 5))
            if not isinstance(description, dict) or description.get("status") != "ok":
                return {"status": "unknown", "journal_status": "unavailable",
                        "workspace_id": workspace_id, "runtime_id": runtime_id,
                        "request_id": request_id, "reason": "runtime_unavailable"}
            current_runtime = description.get("runtime_id")
            remote_workspace_id = description.get("workspace_id") or \
                (description.get("framework") or {}).get("workspace_id")
            if current_runtime != runtime_id:
                return {"status": "runtime_changed", "workspace_id": workspace_id,
                        "remote_workspace_id": remote_workspace_id,
                        "expected_runtime": runtime_id, "runtime_id": current_runtime,
                        "request_id": request_id}
            response = cdp.evaluate(
                "window.workspace.reconcile(%s,%s)" %
                (json.dumps(request_id), json.dumps(runtime_id)),
                timeout=self.timeout)
            if not isinstance(response, dict):
                return {"status": "unknown", "journal_status": "unavailable",
                        "workspace_id": workspace_id, "runtime_id": current_runtime,
                        "request_id": request_id, "reason": "invalid_response"}
            response["workspace_id"] = workspace_id
            response["remote_workspace_id"] = remote_workspace_id
            response["runtime_id"] = current_runtime
            response["target_id"] = target.get("id")
            return response
        except BrowserWorkspaceError:
            return {"status": "unknown", "journal_status": "unavailable",
                    "workspace_id": workspace_id, "runtime_id": runtime_id,
                    "request_id": request_id, "reason": "browser_connection_failed"}
        finally:
            try:
                cdp.close()
            except BaseException:
                pass

    def disconnect(self, session_id):
        session = self._get_session(session_id)
        workspace_id = session.workspace_id if session else None
        runtime_id = session.runtime_id if session else None
        span = self._trace_begin(
            "disconnect", workspace_id,
            {"session_id": session_id, "runtime_id": runtime_id,
             "context_id": session.context_id if session else "default"})
        if span is None:
            return self._trace_failure("disconnect", workspace_id)
        if session is None:
            result = {"status": "ok", "workspace_id": workspace_id,
                      "session_id": session_id, "already_closed": True}
            return self._trace_finish(span, result, "ok")
        with self.sessions_lock:
            self.sessions.pop(session_id, None)
        remote_session_close = {"status": "not_applicable"}
        with session.lock:
            if session.adapter == "browser":
                remote_session_close = self._close_browser_remote_session(session)
            session.close()
        result = {"status": "ok", "workspace_id": workspace_id,
                  "remote_workspace_id": session.remote_workspace_id,
                  "runtime_id": runtime_id,
                  "session_id": session_id,
                  "context_id": session.context_id,
                  "effects_undone": False, "execution_cancelled": False}
        if session.adapter == "browser":
            result["remote_session_close"] = remote_session_close
        return self._trace_finish(span, result, "ok")

    def close_all(self):
        with self.sessions_lock:
            sessions = list(self.sessions.values())
            self.sessions.clear()
        closed = []
        for session in sessions:
            try:
                with session.lock:
                    remote_session_close = {"status": "not_applicable"}
                    if session.adapter == "browser":
                        remote_session_close = self._close_browser_remote_session(session)
                    session.close()
                    closed.append({"session_id": session.session_id,
                                   "remote_session_close": remote_session_close})
            except BaseException:
                pass
        return closed


def create_server(service):
    server = MCPServer(
        name="coffee-workspace",
        title="Coffee Workspace",
        instructions=("Use only the generic workspace tools. Connect to a configured "
                      "runtime, inspect its framework root, and discover areas through "
                      "code. Unknown outcomes are never replayed; reconcile the exact "
                      "request identity before acting again."),
        version="1.0.0",
        log_level="ERROR")

    @server.tool(structured_output=True)
    def list_workspaces() -> dict[str, Any]:
        """List locally configured workspaces without probing or opening a UI."""
        return service.list_workspaces()

    @server.tool(structured_output=True)
    def connect(workspace_id: str) -> dict[str, Any]:
        """Connect to a configured runtime and return its framework bootstrap."""
        return service.connect(workspace_id)

    @server.tool(structured_output=True)
    def execute(session_id: str, code: str) -> dict[str, Any]:
        """Execute trusted code in the session's shared default context."""
        return service.execute(session_id, code)

    @server.tool(structured_output=True)
    def inspect_result(session_id: str, handle: str,
                       max_chars: int = MAX_INSPECT_CHARS) -> dict[str, Any]:
        """Inspect one bounded result handle without evaluating new code."""
        return service.inspect_result(session_id, handle, max_chars)

    @server.tool(structured_output=True)
    def reconcile(workspace_id: str, runtime_id: str,
                  request_id: str) -> dict[str, Any]:
        """Read the exact request outcome without executing its code again."""
        return service.reconcile(workspace_id, runtime_id, request_id)

    @server.tool(structured_output=True)
    def disconnect(session_id: str) -> dict[str, Any]:
        """Close the adapter session without cancelling code or undoing effects."""
        return service.disconnect(session_id)

    @server.tool(structured_output=True)
    def open_ui(workspace_id: str, ui_id: str = "default") -> dict[str, Any]:
        """Open or activate a locally configured human interface."""
        return service.open_ui(workspace_id, ui_id)

    return server


def main():
    registry_path = os.environ.get(
        "COFFEE_WORKSPACES_FILE", str(DEFAULT_REGISTRY))
    trace_dir = os.environ.get(
        "COFFEE_WORKSPACE_TRACE_DIR", str(DEFAULT_TRACE_DIR))
    try:
        service = WorkspaceMCPService(registry_path, trace_dir)
        atexit.register(service.close_all)
        create_server(service).run(transport="stdio")
        return 0
    except BaseException as exc:
        sys.stderr.write("workspace MCP startup failed (%s)\n" %
                         type(exc).__name__)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
