#!/usr/bin/env python3
"""Typed HTTP connection protocol for the CoreS3 controller workspace."""
import json
import ast
import os
import stat
from urllib.error import HTTPError, URLError
from urllib.parse import quote
from urllib.request import Request, urlopen


def load_private_token(path):
    """Read one mode-0600 literal TOKEN assignment without importing the file."""
    path = os.fspath(path)
    try:
        mode = stat.S_IMODE(os.stat(path).st_mode)
        if mode & 0o077:
            raise WorkspaceConnectionError("private token file must be mode 0600",
                                           "credentials_invalid")
        with open(path, "r", encoding="utf-8") as source:
            module = ast.parse(source.read())
    except WorkspaceConnectionError:
        raise
    except OSError as exc:
        raise WorkspaceConnectionError("private token file is unavailable",
                                       "credentials_unavailable") from exc
    if len(module.body) != 1 or not isinstance(module.body[0], ast.Assign) or \
            len(module.body[0].targets) != 1 or \
            not isinstance(module.body[0].targets[0], ast.Name) or \
            module.body[0].targets[0].id != "TOKEN":
        raise WorkspaceConnectionError("private token file must contain only TOKEN",
                                       "credentials_invalid")
    try:
        token = ast.literal_eval(module.body[0].value)
    except (ValueError, TypeError) as exc:
        raise WorkspaceConnectionError("private token value must be a string literal",
                                       "credentials_invalid") from exc
    if not isinstance(token, str) or not token:
        raise WorkspaceConnectionError("private token is invalid", "credentials_invalid")
    return token


class WorkspaceConnectionError(RuntimeError):
    def __init__(self, message, code="connection_error", request_id=None):
        self.code = code
        self.request_id = request_id
        RuntimeError.__init__(self, message)


class AuthenticationError(WorkspaceConnectionError):
    pass


class ControllerResponseError(WorkspaceConnectionError):
    def __init__(self, status, code, message):
        self.status = status
        WorkspaceConnectionError.__init__(self, message, code=code)


def _base_url(config):
    host = config.get("host")
    port = config.get("port", 80)
    if not isinstance(host, str) or not host or any(char in host for char in "/@?#"):
        raise WorkspaceConnectionError("controller host is invalid", "config_invalid")
    if isinstance(port, bool) or not isinstance(port, int) or not 1 <= port <= 65535:
        raise WorkspaceConnectionError("controller port is invalid", "config_invalid")
    if ":" in host and not host.startswith("["):
        host = "[%s]" % host
    return "http://%s:%d" % (host, port)


def _decode_json(raw):
    try:
        value = json.loads(raw.decode("utf-8"))
    except Exception as exc:
        raise WorkspaceConnectionError("controller returned invalid JSON",
                                       "invalid_response") from exc
    if not isinstance(value, dict):
        raise WorkspaceConnectionError("controller response must be an object",
                                       "invalid_response")
    return value


class WorkspaceConnection:
    """Stateless authenticated HTTP access; execution receipts are runtime-owned."""

    def __init__(self, config, timeout=8):
        self.config = dict(config)
        self.base_url = _base_url(self.config)
        token = self.config.get("token")
        if not isinstance(token, str) or not token:
            raise WorkspaceConnectionError("controller token is unavailable", "config_invalid")
        self.token = token
        self.timeout = timeout
        self.hello = None
        self._open = False

    def __enter__(self):
        self.hello = self.request("GET", "/v1/discovery")
        self._open = True
        return self

    def request(self, method, path, payload=None, timeout=None):
        if method not in ("GET", "POST", "PUT") or not path.startswith("/v1/"):
            raise WorkspaceConnectionError("unsupported controller operation", "invalid_route")
        body = None if payload is None else json.dumps(
            payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        headers = {"Authorization": "Bearer " + self.token,
                   "Accept": "application/json"}
        if body is not None:
            headers["Content-Type"] = "application/json"
        request = Request(self.base_url + path, data=body, headers=headers, method=method)
        try:
            with urlopen(request, timeout=self.timeout if timeout is None else timeout) as response:
                return _decode_json(response.read())
        except HTTPError as exc:
            try:
                if exc.code == 401:
                    raise AuthenticationError("controller credentials were rejected",
                                              code="unauthorized") from exc
                try:
                    value = _decode_json(exc.read())
                except WorkspaceConnectionError:
                    value = {}
                error = value.get("error", {})
                raise ControllerResponseError(
                    exc.code, error.get("code", "controller_rejected"),
                    error.get("message", "controller rejected the request")) from exc
            finally:
                exc.close()
        except (URLError, TimeoutError, OSError) as exc:
            raise WorkspaceConnectionError("controller HTTP request failed",
                                           code="connection_failed") from exc

    def close(self):
        self._open = False

    def __exit__(self, exc_type, exc, traceback):
        self.close()


def discover(config, timeout=5):
    return WorkspaceConnection(config, timeout=timeout).request("GET", "/v1/discovery")


def request_path(request_id):
    return "/v1/workspace/requests/" + quote(request_id, safe=":")
