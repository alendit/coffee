#!/usr/bin/env python3
"""Serve the off-board Coffee dashboard from the repository or release bundle."""
import argparse
import ast
from functools import partial
import io
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import stat
from urllib.parse import urlsplit
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen
import webbrowser

try:
    from .browser_source import assemble_analysis_worker, assemble_browser_app
except ImportError:
    from browser_source import assemble_analysis_worker, assemble_browser_app


ROOT = Path(__file__).resolve().parents[1]
MAX_PROXY_BODY_BYTES = 16384


class DashboardHandler(SimpleHTTPRequestHandler):
    def __init__(self, *args, runtime_config=None, **kwargs):
        self.runtime_config = runtime_config
        super().__init__(*args, **kwargs)

    def log_message(self, format_string, *args):
        return

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def send_head(self):
        request_path = urlsplit(self.path).path
        if request_path == "/app.js":
            app_path = Path(self.directory) / "app.js"
            compressed_path = Path(self.directory) / "app.js.z"
            if compressed_path.is_file():
                payload = compressed_path.read_bytes()
                encoding = "deflate"
            elif app_path.is_file():
                try:
                    payload = assemble_browser_app(self.directory)
                except (OSError, ValueError) as exc:
                    self.send_error(500, "cannot compose browser app: " + str(exc))
                    return None
                encoding = None
            else:
                return super().send_head()
            return self._send_asset_bytes(payload, encoding)
        if request_path == "/analysis-worker.js":
            worker_path = Path(self.directory) / "analysis-worker.js"
            if not worker_path.is_file():
                return super().send_head()
            try:
                payload = assemble_analysis_worker(self.directory)
            except (OSError, ValueError) as exc:
                self.send_error(500, "cannot compose analysis Worker: " + str(exc))
                return None
            return self._send_asset_bytes(payload)
        if request_path.startswith("/app-source/") and request_path.endswith(".js"):
            source_path = Path(self.translate_path(self.path))
            compressed_path = Path(str(source_path) + ".z")
            if compressed_path.is_file():
                return self._send_asset_bytes(compressed_path.read_bytes(), "deflate")
        return super().send_head()

    def _send_asset_bytes(self, payload, encoding=None):
        self.send_response(200)
        self.send_header("Content-Type", "application/javascript; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        if encoding:
            self.send_header("Content-Encoding", encoding)
        self.end_headers()
        return io.BytesIO(payload)

    def do_GET(self):
        if self.path.startswith("/v1/") and self.runtime_config is not None:
            self._proxy_controller("GET")
            return
        super().do_GET()

    def do_POST(self):
        if self.path.startswith("/v1/") and self.runtime_config is not None:
            self._proxy_controller("POST")
            return
        self.send_error(404)

    def do_PUT(self):
        if self.path.startswith("/v1/") and self.runtime_config is not None:
            self._proxy_controller("PUT")
            return
        self.send_error(404)

    def _proxy_controller(self, method):
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self.send_error(400)
            return
        if length < 0 or length > MAX_PROXY_BODY_BYTES:
            self.send_error(413)
            return
        body = self.rfile.read(length) if length else None
        headers = {
            "Accept": "application/json",
        }
        if self.runtime_config["token"]:
            headers["Authorization"] = "Bearer " + self.runtime_config["token"]
        if body is not None:
            headers["Content-Type"] = "application/json"
        request = Request(
            self.runtime_config["url"] + self.path,
            data=body, headers=headers, method=method)
        try:
            with urlopen(request, timeout=10) as response:
                status = response.status
                payload = response.read()
        except HTTPError as exc:
            status = exc.code
            payload = exc.read()
        except (URLError, TimeoutError, OSError):
            status = 502
            payload = b'{"error":{"code":"controller_unavailable","message":"Controller request failed."}}'
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def resolve_web_root(directory=None, script_file=__file__):
    if directory is not None:
        selected = Path(directory).expanduser().resolve()
    else:
        script = Path(script_file).resolve()
        bundled_site = script.parent / "browser"
        selected = bundled_site if bundled_site.is_dir() else ROOT / "web"
    if not selected.is_dir() or not (selected / "index.html").is_file():
        raise ValueError("dashboard directory must contain index.html")
    return selected


def _private_token(path):
    path = Path(path).expanduser().resolve()
    if stat.S_IMODE(path.stat().st_mode) & 0o077:
        raise ValueError("dashboard token file must be mode 0600")
    module = ast.parse(path.read_text(encoding="utf-8"))
    if len(module.body) != 1 or not isinstance(module.body[0], ast.Assign) or \
            len(module.body[0].targets) != 1 or \
            not isinstance(module.body[0].targets[0], ast.Name) or \
            module.body[0].targets[0].id != "TOKEN":
        raise ValueError("dashboard token file must contain only TOKEN")
    try:
        token = ast.literal_eval(module.body[0].value)
    except (ValueError, TypeError) as exc:
        raise ValueError("dashboard token must be a string literal") from exc
    if not isinstance(token, str) or not token:
        raise ValueError("dashboard token is invalid")
    return token


def _runtime_config(controller_url, token_file):
    if controller_url is None and token_file is None:
        return None
    if controller_url is None:
        raise ValueError("token file requires a controller URL")
    parsed = urlsplit(controller_url)
    if parsed.scheme not in ("http", "https") or not parsed.netloc or \
            parsed.username is not None or parsed.password is not None or \
            parsed.path not in ("", "/") or parsed.query or parsed.fragment:
        raise ValueError("controller URL must be an HTTP origin")
    return {"url": controller_url.rstrip("/"),
            "token": _private_token(token_file) if token_file else None}


def create_server(host="127.0.0.1", port=8000, directory=None,
                  script_file=__file__, controller_url=None, token_file=None):
    site = resolve_web_root(directory, script_file)
    runtime_config = _runtime_config(controller_url, token_file)
    if token_file is not None and host not in ("127.0.0.1", "::1", "localhost"):
        raise ValueError("private controller configuration requires a loopback host")
    handler = partial(DashboardHandler, directory=str(site),
                      runtime_config=runtime_config)
    server = ThreadingHTTPServer((host, port), handler)
    server.daemon_threads = True
    return server


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1",
                        help="listen address; use 0.0.0.0 for LAN access")
    parser.add_argument("--port", type=int, default=8000)
    parser.add_argument("--directory", type=Path,
                        help="site directory (defaults to repository web/ or bundled browser/)")
    parser.add_argument("--controller-url",
                        help="controller HTTP origin proxied on the same origin (no token needed for dashboard operations)")
    parser.add_argument("--token-file", type=Path,
                        help="optional mode-0600 TOKEN file for trusted workspace access; loopback only")
    parser.add_argument("--open", action="store_true",
                        help="open the local dashboard in a browser")
    args = parser.parse_args(argv)
    if not 1 <= args.port <= 65535:
        parser.error("--port must be from 1 to 65535")
    try:
        server = create_server(args.host, args.port, args.directory,
                               controller_url=args.controller_url,
                               token_file=args.token_file)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    address, port = server.server_address[:2]
    url = "http://%s:%d/" % (address, port)
    print("Coffee dashboard: %s" % url, flush=True)
    if args.open:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
