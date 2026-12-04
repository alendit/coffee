#!/usr/bin/env python3
"""Use the generic controller workspace and its bounded typed data API."""
import argparse
import json
from pathlib import Path
import sys

try:
    from .workspace_client import WorkspaceClient
    from .display_screenshot import export_screenshot
    from .display_ui_editor import DisplayUIEditor
    from .startup_diagnostics import read_startup_diagnostics
    from .workspace_connection import (AuthenticationError,
                                       WorkspaceConnectionError,
                                       load_private_token)
except ImportError:
    from workspace_client import WorkspaceClient
    from display_screenshot import export_screenshot
    from display_ui_editor import DisplayUIEditor
    from startup_diagnostics import read_startup_diagnostics
    from workspace_connection import (AuthenticationError,
                                      WorkspaceConnectionError,
                                      load_private_token)


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_CONFIG = ROOT / ".local/workspace.json"


def load_config(path):
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except OSError as exc:
        raise WorkspaceConnectionError("controller configuration is unavailable",
                                       code="config_unavailable") from exc
    except ValueError as exc:
        raise WorkspaceConnectionError("controller configuration is invalid",
                                       code="config_invalid") from exc
    if not isinstance(value, dict):
        raise WorkspaceConnectionError("controller configuration must be an object",
                                       code="config_invalid")
    token = load_private_token(
        path.resolve().parent / "atomic-bigbang" / "workspace_secrets.board.py")
    return {"host": value.get("host"), "port": value.get("port", 80),
            "token": token}


def _print_json(value):
    print(json.dumps(value, indent=2, sort_keys=True))


def _announce(request_id):
    print("request_id=" + request_id, file=sys.stderr, flush=True)


def _run(config, action):
    try:
        with WorkspaceClient(config) as client:
            _print_json(action(client))
        return 0
    except AuthenticationError as exc:
        print(str(exc), file=sys.stderr)
        return 2
    except WorkspaceConnectionError as exc:
        if exc.code == "unknown_outcome" and exc.request_id:
            identity_name = "capture_id" if getattr(exc, "capture_id", None) else "request_id"
            identity = getattr(exc, "capture_id", None) or exc.request_id
            result = {"status": "unknown", "completion": "unknown",
                      identity_name: identity, "automatic_retry": False,
                      "message": str(exc)}
            runtime_id = getattr(exc, "runtime_id", None)
            if runtime_id is not None:
                result["runtime_id"] = runtime_id
            _print_json(result)
            return 2
        capture_id = getattr(exc, "capture_id", None)
        if capture_id:
            print("capture_id=" + capture_id, file=sys.stderr)
            runtime_id = getattr(exc, "runtime_id", None)
            if runtime_id is not None:
                print("runtime_id=" + runtime_id, file=sys.stderr)
        print(str(exc), file=sys.stderr)
        return 2


def _display_ui_result_failed(value):
    if not isinstance(value, dict):
        return True
    if value.get("status") in ("error", "unknown", "busy"):
        return True
    return any(value.get(name) is False
               for name in ("valid", "committed", "reset", "aborted"))


def _run_display_ui(config, action):
    try:
        with WorkspaceClient(config) as client:
            result = action(client)
        _print_json(result)
        return 2 if _display_ui_result_failed(result) else 0
    except AuthenticationError as exc:
        print(str(exc), file=sys.stderr)
        return 2
    except WorkspaceConnectionError as exc:
        if exc.code == "unknown_outcome" and exc.request_id:
            _print_json({"status": "unknown", "completion": "unknown",
                         "request_id": exc.request_id,
                         "automatic_retry": False, "message": str(exc)})
            return 2
        print(str(exc), file=sys.stderr)
        return 2
    except (OSError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 2


def _parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG,
                        help="private controller endpoint settings")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("describe", help="fetch connection, code-mode, and framework discovery")
    startup_diagnostics = sub.add_parser(
        "startup-diagnostics",
        help="read current and prior startup NVS diagnostics")
    startup_diagnostics.add_argument(
        "--namespace-exists", action="store_true",
        help=("attest coffee_startup already exists; the pinned MicroPython "
              "NVS constructor opens read-write and may create a missing namespace"))
    screenshot = sub.add_parser(
        "screenshot", help="save the last presented CoreS3 display frame as PNG")
    screenshot.add_argument("output", type=Path, help="destination PNG path")
    screenshot.add_argument("--wait-seconds", type=float, default=5.0,
                            help="maximum wait for the native display owner")
    execute = sub.add_parser("execute", help="execute trusted Python in the shared worker context")
    execute.add_argument("code")
    execute.add_argument("--context", default="default")
    inspect = sub.add_parser("inspect", help="inspect one retained result handle")
    inspect.add_argument("handle")
    inspect.add_argument("--max-chars", type=int, default=512)
    reconcile = sub.add_parser("reconcile", help="read a retained request result without replay")
    reconcile.add_argument("request_id")
    for command in ("state", "health", "config", "logs"):
        sub.add_parser(command)
    target = sub.add_parser("set-target", help="queue a target temperature update")
    target.add_argument("temperature_c", type=float)
    page = sub.add_parser("log-range", help="queue one bounded log range")
    page.add_argument("filename")
    page.add_argument("offset", type=int)
    page.add_argument("length", type=int)
    job = sub.add_parser("job", help="read a configuration or ranged-log receipt")
    job.add_argument("job_id", type=int)
    command = sub.add_parser("command", help="enqueue a generated UART command")
    command.add_argument("direction", choices=("lcc_to_gicar", "gicar_to_lcc"))
    command.add_argument("payload_hex")
    receipt = sub.add_parser("command-receipt", help="read a generated-command receipt")
    receipt.add_argument("command_id", type=int)
    display_ui = sub.add_parser(
        "display-ui", help="inspect or stage the editable CoreS3 display source")
    ui_actions = display_ui.add_subparsers(dest="display_ui_action", required=True)
    ui_actions.add_parser("status", help="read active/baseline source and native freshness")
    ui_wake = ui_actions.add_parser(
        "wake", help="explicitly keep the display awake for bounded editing/capture")
    ui_wake.add_argument("--seconds", type=int, choices=range(1, 31), default=10,
                         help="awake interval from 1 to 30 seconds (default: 10)")
    ui_source = ui_actions.add_parser("source", help="read a bounded source slice or save a complete source")
    ui_source.add_argument("source", choices=("active", "baseline", "saved"))
    ui_source.add_argument("--offset", type=int, default=0)
    ui_source.add_argument("--limit", type=int, default=128)
    ui_source.add_argument("--output", type=Path,
                           help="atomically save the complete source to this path")
    ui_replace = ui_actions.add_parser("replace", help="preview and commit a staged source file")
    ui_replace.add_argument("source_file", type=Path)
    ui_replace.add_argument("--transfer-id",
                            help="resume the named 32-hex transfer after checking its status")
    ui_abort = ui_actions.add_parser("abort", help="discard a staged source transfer")
    ui_abort.add_argument("transfer_id")
    ui_actions.add_parser("reset", help="select the shipped baseline and disable saved override")
    return parser


def main(argv=None):
    args = _parser().parse_args(argv)
    if args.command == "startup-diagnostics" and not args.namespace_exists:
        _print_json(read_startup_diagnostics(None))
        return 2
    try:
        config = load_config(args.config)
        if args.command == "describe":
            return _run(config, lambda client: client.hello)
        if args.command == "startup-diagnostics":
            return _run_display_ui(config, lambda client: read_startup_diagnostics(
                client, namespace_exists=True))
        if args.command == "screenshot":
            return _run(config, lambda client: {
                "path": str(args.output),
                **export_screenshot(client.connection,
                                    client.hello["runtime_id"], args.output,
                                    wait_seconds=args.wait_seconds)})
        if args.command == "display-ui":
            if args.display_ui_action == "status":
                return _run_display_ui(config, lambda client: DisplayUIEditor(client).status())
            if args.display_ui_action == "wake":
                return _run_display_ui(config, lambda client: DisplayUIEditor(client).wake(
                    args.seconds))
            if args.display_ui_action == "source":
                def read_ui_source(client):
                    editor = DisplayUIEditor(client)
                    if args.output is None:
                        return editor.source(args.source, args.offset, args.limit)
                    result = editor.read_source(args.source)
                    if result.get("status") != "ok":
                        return result
                    temporary = args.output.with_name(args.output.name + ".tmp")
                    temporary.write_bytes(result["source_bytes"])
                    temporary.replace(args.output)
                    return {"status": "ok", "path": str(args.output),
                            "source": args.source, "revision": result["revision"],
                            "byte_count": result["byte_count"]}
                return _run_display_ui(config, read_ui_source)
            if args.display_ui_action == "replace":
                return _run_display_ui(config, lambda client: DisplayUIEditor(client).replace(
                    args.source_file, args.transfer_id))
            if args.display_ui_action == "abort":
                return _run_display_ui(config, lambda client: DisplayUIEditor(client).abort(
                    args.transfer_id))
            if args.display_ui_action == "reset":
                return _run_display_ui(config, lambda client: DisplayUIEditor(client).reset())
        if args.command == "execute":
            return _run(config, lambda client: client.execute(
                args.code, args.context, _announce))
        if args.command == "inspect":
            return _run(config, lambda client: client.inspect(args.handle,
                                                               max_chars=args.max_chars))
        if args.command == "reconcile":
            return _run(config, lambda client: client.reconcile(args.request_id))
        routes = {
            "state": ("GET", "/v1/state", None),
            "health": ("GET", "/v1/health", None),
            "config": ("GET", "/v1/config", None),
            "logs": ("GET", "/v1/logs", None),
        }
        if args.command in routes:
            method, path, body = routes[args.command]
            return _run(config, lambda client: client.connection.request(method, path, body))
        if args.command == "set-target":
            return _run(config, lambda client: client.connection.request(
                "PUT", "/v1/config", {"target_temperature_c": args.temperature_c}))
        if args.command == "log-range":
            return _run(config, lambda client: client.connection.request(
                "POST", "/v1/logs/range", {"filename": args.filename,
                    "offset": args.offset, "length": args.length}))
        if args.command == "job":
            return _run(config, lambda client: client.connection.request(
                "GET", "/v1/jobs/%d" % args.job_id))
        if args.command == "command":
            return _run(config, lambda client: client.connection.request(
                "POST", "/v1/commands", {"direction": args.direction,
                    "payload_hex": args.payload_hex}))
        if args.command == "command-receipt":
            return _run(config, lambda client: client.connection.request(
                "GET", "/v1/commands/%d" % args.command_id))
    except (WorkspaceConnectionError, AuthenticationError, OSError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 2
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
