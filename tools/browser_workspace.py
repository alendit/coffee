#!/usr/bin/env python3
"""Attach to the board-hosted workspace page through loopback Chrome CDP."""
import argparse
import base64
import json
import os
from pathlib import Path
import sys
import time
from urllib.parse import urlsplit
from urllib.request import urlopen
import uuid

from websockets.sync.client import connect

try:
    from .workspace_connection import load_private_token
except ImportError:
    from workspace_connection import load_private_token


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_CONFIG = ROOT / ".local/workspace.json"
DEFAULT_DEBUG_PORT = 9223


class BrowserWorkspaceError(RuntimeError):
    pass


def load_config(path):
    try:
        config = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise BrowserWorkspaceError("private controller configuration is unavailable") from exc
    host = config.get("host") if isinstance(config, dict) else None
    port = config.get("port", 80) if isinstance(config, dict) else None
    if not isinstance(host, str) or not host or isinstance(port, bool) or \
            not isinstance(port, int) or not 1 <= port <= 65535:
        raise BrowserWorkspaceError("private controller endpoint is invalid")
    try:
        token = load_private_token(path.resolve().parent /
                                   "atomic-bigbang" / "workspace_secrets.board.py")
    except Exception as exc:
        raise BrowserWorkspaceError("private controller token is unavailable") from exc
    return {"host": host, "port": port, "token": token}


def _base_url(config):
    host = config["host"]
    if ":" in host and not host.startswith("["):
        host = "[%s]" % host
    return "http://%s:%d" % (host, int(config.get("port", 80)))


def target_config(url):
    parsed = urlsplit(url)
    if parsed.scheme != "http" or not parsed.hostname or parsed.username or \
            parsed.password or parsed.query or parsed.fragment:
        raise BrowserWorkspaceError("dashboard URL must be plain HTTP")
    return {"host": parsed.hostname, "port": parsed.port or 80}


def _json_url(port, path):
    with urlopen("http://127.0.0.1:%d%s" % (port, path), timeout=4) as response:
        return json.loads(response.read().decode("utf-8"))


def browser_identity(port):
    value = _json_url(port, "/json/version")
    return {"browser": value.get("Browser"),
            "protocol_version": value.get("Protocol-Version")}


def matching_targets(config, port):
    host = config["host"].strip("[]")
    web_port = int(config.get("port", 80))

    def matches(target):
        parsed = urlsplit(target.get("url", ""))
        return parsed.scheme == "http" and parsed.hostname == host and \
            (parsed.port or 80) == web_port and parsed.path.startswith("/")

    return [target for target in _json_url(port, "/json/list")
            if target.get("type") == "page" and matches(target)]


def select_target(config, port, target_id=None):
    pages = matching_targets(config, port)
    if target_id:
        matches = [target for target in pages if target.get("id") == target_id]
        if len(matches) != 1:
            raise BrowserWorkspaceError("requested target id is not an open dashboard page")
        return matches[0]
    if len(pages) != 1:
        candidates = [{"id": target.get("id"), "url": target.get("url")}
                      for target in pages]
        raise BrowserWorkspaceError(
            "expected one dashboard tab; provide --target-id from %s" % json.dumps(candidates))
    return pages[0]


class CDP:
    def __init__(self, target, timeout=8):
        self.manager = connect(target["webSocketDebuggerUrl"], open_timeout=timeout,
                               max_size=16 * 1024 * 1024, proxy=None,
                               ping_interval=None, close_timeout=1)
        self.socket = self.manager.__enter__()
        self.timeout = timeout
        self.next_id = 0
        self.call("Runtime.enable")
        self.call("Page.enable")

    def close(self):
        self.manager.__exit__(None, None, None)

    def call(self, method, params=None, timeout=None):
        self.next_id += 1
        request_id = self.next_id
        self.socket.send(json.dumps({"id": request_id, "method": method,
                                     "params": params or {}}))
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("browser outcome is unknown; reconcile before retrying")
            try:
                message = json.loads(self.socket.recv(timeout=remaining))
            except Exception as exc:
                raise BrowserWorkspaceError(
                    "browser debugging connection ended; outcome may be unknown") from exc
            if message.get("id") != request_id:
                continue
            if "error" in message:
                raise BrowserWorkspaceError("browser command failed: %s" %
                                            message["error"].get("message", "unknown error"))
            return message.get("result", {})

    def evaluate(self, expression, timeout=None):
        result = self.call("Runtime.evaluate", {
            "expression": expression,
            "awaitPromise": True,
            "returnByValue": True,
            "userGesture": True
        }, timeout=timeout)
        if result.get("exceptionDetails"):
            exception = result["exceptionDetails"].get("exception", {})
            description = exception.get("description") or result["exceptionDetails"].get("text")
            raise BrowserWorkspaceError("workspace call failed: %s" % str(description)[:240])
        remote = result.get("result", {})
        if remote.get("subtype") == "error":
            raise BrowserWorkspaceError("workspace call returned an error")
        return remote.get("value")

    def screenshot(self, path, full_page=False):
        params = {"format": "png", "fromSurface": True,
                  "captureBeyondViewport": bool(full_page)}
        if full_page:
            metrics = self.call("Page.getLayoutMetrics", timeout=10)
            content = metrics.get("cssContentSize") or metrics.get("contentSize")
            if not content or not content.get("width") or not content.get("height"):
                raise BrowserWorkspaceError("browser returned invalid full-page dimensions")
            params["clip"] = {"x": 0, "y": 0,
                              "width": max(1, content["width"]),
                              "height": max(1, content["height"]), "scale": 1}
        result = self.call("Page.captureScreenshot", params, timeout=20)
        image = base64.b64decode(result["data"], validate=True)
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        path.write_bytes(image)
        return {"path": str(path), "bytes": len(image)}


def _expression(value):
    return json.dumps(value, ensure_ascii=True)


def _description(cdp):
    value = cdp.evaluate("window.workspace && workspace.describe()", timeout=4)
    if not isinstance(value, dict) or value.get("status") != "ok":
        raise BrowserWorkspaceError("dashboard workspace is not ready")
    return value


def run(args):
    config = load_config(args.config)
    dashboard_url = args.url or (_base_url(config) + "/")
    page_config = target_config(dashboard_url)
    identity = browser_identity(args.port)
    if args.command == "targets":
        pages = matching_targets(page_config, args.port)
        print(json.dumps({"browser": identity["browser"],
                          "protocol_version": identity["protocol_version"],
                          "targets": [{"id": target["id"], "url": target["url"],
                                       "title": target.get("title", "")}
                                      for target in pages]}, indent=2))
        return 0
    target = select_target(page_config, args.port, args.target_id)
    result = {"browser": identity["browser"], "target_id": target["id"],
              "target_url": target["url"], "target_title": target.get("title", "")}
    cdp = CDP(target, timeout=args.timeout)
    try:
        if args.command == "connect":
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                description = cdp.evaluate("window.workspace && workspace.describe()")
                if description and description.get("controller_connected"):
                    result["workspace"] = description
                    break
                time.sleep(0.2)
            else:
                raise BrowserWorkspaceError("controller API did not connect before timeout")
        elif args.command == "describe":
            result["workspace"] = _description(cdp)
        elif args.command == "areas":
            result["areas"] = cdp.evaluate("workspace.areas()")
        elif args.command == "execute":
            description = _description(cdp)
            opened = cdp.evaluate("workspace.openSession()")
            request_id = "browser-cli:" + uuid.uuid4().hex
            result["value"] = cdp.evaluate(
                "workspace.execute(%s,%s,%s,%s)" % (
                    _expression(opened["session_id"]), _expression(args.code),
                    _expression(description["runtime_id"]), _expression(request_id)),
                timeout=args.timeout)
            result["request_id"] = request_id
        elif args.command == "inspect":
            description = _description(cdp)
            result["value"] = cdp.evaluate("workspace.inspectResult(%s,%d,%s)" % (
                _expression(args.handle), args.max_chars,
                _expression(description["runtime_id"])), timeout=args.timeout)
        elif args.command == "reconcile":
            description = _description(cdp)
            result["value"] = cdp.evaluate("workspace.reconcile(%s,%s)" % (
                _expression(args.request_id), _expression(description["runtime_id"])))
        elif args.command == "screenshot":
            result.update(cdp.screenshot(args.output, args.full_page))
        elif args.command == "reload":
            cdp.call("Page.reload", {"ignoreCache": True}, timeout=args.timeout)
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                try:
                    result["workspace"] = _description(cdp)
                    break
                except BrowserWorkspaceError:
                    time.sleep(0.2)
            else:
                raise BrowserWorkspaceError("workspace page did not reload before timeout")
        print(json.dumps(result, indent=2, default=str))
        return 0
    finally:
        cdp.close()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    parser.add_argument("--url",
                        help="dashboard URL; defaults to the configured controller origin")
    parser.add_argument("--port", type=int, default=DEFAULT_DEBUG_PORT,
                        help="loopback-only Chrome remote debugging port")
    parser.add_argument("--target-id", help="select an exact dashboard target")
    parser.add_argument("--timeout", type=float, default=15)
    sub = parser.add_subparsers(dest="command", required=True)
    for command in ("targets", "connect", "describe", "areas", "reload"):
        sub.add_parser(command)
    execute = sub.add_parser("execute", help="execute trusted JavaScript in the browser Worker")
    execute.add_argument("code")
    inspect = sub.add_parser("inspect")
    inspect.add_argument("handle")
    inspect.add_argument("--max-chars", type=int, default=512)
    reconcile = sub.add_parser("reconcile")
    reconcile.add_argument("request_id")
    screenshot = sub.add_parser("screenshot")
    screenshot.add_argument("--output", type=Path, required=True)
    screenshot.add_argument("--full-page", action="store_true")
    try:
        return run(parser.parse_args(argv))
    except Exception as exc:
        print("browser workspace command failed: %s: %s" %
              (type(exc).__name__, str(exc)[:300]), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
