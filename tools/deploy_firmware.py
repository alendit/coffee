#!/usr/bin/env python3
"""Build if needed, install, and verify firmware, runtime health and machine power."""
import argparse
from contextlib import contextmanager, nullcontext, redirect_stdout
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools import ota_update
from tools.firmware_version import BUILD_PATHS, git, require_committed_sources
from tools.workspace_client import WorkspaceClient
from tools.workspace_connection import _base_url
from tools.build_release_bundle import BOARD_FILES


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(descriptor, "w") as stream:
        json.dump(value, stream, indent=2)
        stream.write("\n")


def check_machine_off(directory, phase, entity):
    """Read the plug state; deployment never changes appliance power."""
    try:
        result = subprocess.run(["hass-cli", "-o", "json", "state", "get", entity],
            capture_output=True, text=True, check=True, timeout=20)
        state = json.loads(result.stdout)
        if isinstance(state, list) and len(state) == 1:
            state = state[0]
        if not isinstance(state, dict) or state.get("entity_id") != entity:
            raise ValueError("unexpected machine plug response")
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        # CLI stderr can contain connection details; retain only a bounded reason.
        save(directory / ("machine-" + phase + ".json"),
             {"entity_id": entity, "error": type(exc).__name__})
        raise ValueError("cannot verify machine plug through hass-cli") from None
    receipt = {"entity_id": entity, "state": state.get("state"),
               "last_changed": state.get("last_changed"),
               "checked_at": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    save(directory / ("machine-" + phase + ".json"), receipt)
    if receipt["state"] != "off":
        raise ValueError("machine plug is not off: " + str(receipt["state"]))
    return receipt


def health_problems(health):
    """Check current owner readiness, without requiring an active shot or scale."""
    required = {
        "network": {"connected": True, "last_error": None},
        "control_worker": {"state": "ready", "error": None, "release_error": None},
        "workspace": {"state": "ready", "last_error": None},
        "data_plane": {"storage_state": "ready", "storage_error": None,
                       "shot_store_state": "ready", "shot_store_error": None},
        "supervision": {"last_error": None},
    }
    problems = []
    for section, fields in required.items():
        values = health.get(section)
        if not isinstance(values, dict):
            problems.append(section + " missing")
            continue
        for key, expected in fields.items():
            if key not in values or values[key] != expected:
                problems.append(section + "." + key)
    transport = health.get("transport", {})
    if not isinstance(transport, dict):
        problems.append("transport missing")
    else:
        enabled = transport.get("machine_io_enabled")
        if enabled is True:
            if transport.get("state") != "running" or transport.get("stopped") is not False:
                problems.append("transport running")
        elif enabled is not False or transport.get("state") not in ("running", "stopped"):
            problems.append("transport state")
        if "last_error" not in transport or transport["last_error"] not in (None, "none"):
            problems.append("transport.last_error")
    return problems


def verify_installed(client, bundle, directory):
    root, _, entry, release_id = ota_update.load_bundle(bundle)
    manifest = json.loads((root / "manifest.json").read_text())
    # Complete health/status replies verify HTTP now. last_error retains old
    # request failures even after transport recovers; preserve it in the report.
    health = client.request("GET", "/v1/health")
    save(directory / "health.json", health)
    status = client.status(entry["sha256"])
    save(directory / "status.json", status)
    if (health.get("firmware_version") != manifest["firmware_version"] or
            health.get("release_id") != release_id or
            status.get("sha256") != entry["sha256"] or
            status.get("state") != "confirmed" or
            status.get("usb_ota_poc", {}).get("state") != "GOOD"):
        raise ValueError("installed firmware identity or GOOD authority differs")
    save(directory / "installed.json", {
        "firmware_version": health["firmware_version"],
        "release_id": release_id, "runtime_id": health["runtime_id"],
        "sha256": entry["sha256"], "generation": status["generation"],
        "good_slot": status["good_slot"], "state": "GOOD"})
    problems = health_problems(health)
    save(directory / "health-verdict.json", {"ready": not problems, "problems": problems})
    if problems:
        raise ValueError("post-boot health failed: " + ", ".join(problems))
    return health


def reusable_bundle(project, bundle):
    """Documentation commits do not require another firmware compilation."""
    try:
        root, *_ = ota_update.load_bundle(bundle)
        manifest = json.loads((root / "manifest.json").read_text())
        revision = manifest["source_revision"]
        if git(project, "rev-parse", revision + "^{commit}") != revision:
            return False
        if git(project, "rev-parse", "refs/tags/" + manifest["firmware_version"] +
               "^{commit}") != revision:
            return False
        return not git(project, "diff", "--name-only", revision, "HEAD", "--",
                       *BUILD_PATHS)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError):
        return False


def check_cached_micropython_sources(project, workspace):
    """Catch target-language errors before stamping when the pinned compiler exists."""
    compiler = workspace / "uiflow/micropython/mpy-cross/build/mpy-cross"
    if not compiler.is_file():
        return False
    with tempfile.TemporaryDirectory(prefix="coffee-mpy-preflight-") as temporary:
        for name in BOARD_FILES:
            if not name.endswith(".py"):
                continue
            result = subprocess.run([str(compiler), "-march=xtensawin",
                "-s", name, "-o", str(Path(temporary) / (name + ".mpy")),
                str(project / "firmware" / name)], stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True, check=False)
            if result.returncode != 0:
                raise ValueError("MicroPython syntax preflight failed for %s: %s" %
                                 (name, result.stdout.strip()[:700]))
    return True


def build_bundle(project, workspace, output, log):
    command = ["bash", str(project / "tools/build-firmware.sh")]
    if workspace.exists():
        command.append("--reuse")
    command.append(str(workspace))
    env = dict(os.environ, COFFEE_BUILD_OUTPUT=str(output))
    # A changed bootstrap/patch recipe requires a fresh toolchain workspace.
    digest = hashlib.sha256((project / "tools/build-firmware.sh").read_bytes())
    for patch in sorted((project / "firmware/native_transport").glob("*.patch")):
        digest.update(patch.name.encode())
        digest.update(patch.read_bytes())
    recipe = digest.hexdigest()
    marker = workspace / ".coffee-build-recipe"
    if marker.exists() and marker.read_text().strip() != recipe:
        raise ValueError("build recipe changed; select a fresh --workspace")
    check_cached_micropython_sources(project, workspace)
    with log.open("w") as stream:
        subprocess.run(command, cwd=project, env=env, stdout=stream,
                       stderr=subprocess.STDOUT, check=True)
    marker.write_text(recipe + "\n")
    ota_update.load_bundle(output)
    return output


def restart_receiver(config, client, directory, quiet_seconds):
    """One restart for a confirmed pre-upload allocation failure on old firmware."""
    with WorkspaceClient(config, timeout=10, execution_timeout=20) as workspace:
        runtime = workspace.hello["runtime_id"]
        request = None
        def remember(request_id):
            nonlocal request
            request = request_id
        try:
            workspace.execute("import machine\nmachine.reset()", on_request_id=remember)
        except RuntimeError:
            if request is None:
                raise
        save(directory / "receiver-restart.json", {"previous_runtime": runtime,
             "request_id": request, "reason": "internal OTA buffer unavailable"})
    time.sleep(quiet_seconds)
    health = client.request("GET", "/v1/health")
    if health.get("runtime_id") == runtime:
        raise ValueError("receiver restart not confirmed; reset was not repeated")


@contextmanager
def legacy_receiver_bootstrap(config, directory, entry, release_id):
    """Force an old receiver's existing PSRAM admission path, then resume HTTP.

    Briefly reserve an internal task stack during native admission and release
    it before upload. This leaves the normal receiver, writer, hash, durable
    offsets and activation unchanged. New firmware needs no bootstrap.
    """
    with WorkspaceClient(config, timeout=10, execution_timeout=20) as workspace:
        def execute(code, name):
            receipt = workspace.execute(code)
            save(directory / (name + ".json"), receipt)
            if receipt.get("status") != "ok":
                raise ValueError("legacy receiver bootstrap failed: " + name)
            return receipt
        # DMA=1<<3, 8BIT=1<<2, INTERNAL=1<<11. Internal includes RTC RAM
        # that Wi-Fi cannot use; recording just internal free bytes hides this.
        execute("import _thread, time, esp32, json, coffee_uart\n"
                "_ota_dma_before = esp32.idf_heap_info(12)\n"
                "_ota_dma_hold = True\n"
                "_ota_dma_done = False\n"
                "def _ota_dma_reserve():\n"
                "    global _ota_dma_done\n"
                "    deadline = time.ticks_add(time.ticks_ms(), 15000)\n"
                "    while _ota_dma_hold and time.ticks_diff(deadline, time.ticks_ms()) > 0:\n"
                "        time.sleep_ms(10)\n"
                "    _ota_dma_done = True\n"
                "_ota_dma_previous_stack = _thread.stack_size(8192)\n"
                "try:\n"
                "    _thread.start_new_thread(_ota_dma_reserve, ())\n"
                "    _ota_dma_reserved = esp32.idf_heap_info(12)\n"
                "    _ota_dma_receipt = coffee_uart.usb_ota_poc_http_receive_begin(True, "
                + repr(entry["bytes"]) + ", " + repr(entry["sha256"]) + ", "
                + repr(release_id) + ")\n"
                "finally:\n"
                "    _ota_dma_hold = False\n"
                "    _thread.stack_size(_ota_dma_previous_stack)\n"
                "    time.sleep_ms(200)\n"
                "if not _ota_dma_done:\n"
                "    raise RuntimeError('temporary DMA reservation did not finish')\n"
                "print(json.dumps({'before_dma_8bit': _ota_dma_before, "
                "'reserved_dma_8bit': _ota_dma_reserved, "
                "'after_dma_8bit': esp32.idf_heap_info(12), "
                "'internal_8bit': esp32.idf_heap_info(2052), "
                "'status': _ota_dma_receipt}))\n"
                "del _ota_dma_reserve, _ota_dma_before, _ota_dma_reserved, _ota_dma_receipt\n"
                "del _ota_dma_previous_stack, _ota_dma_hold, _ota_dma_done",
                "receiver-bootstrap")
    yield


def install(client, bundle, directory, quiet_seconds=85, observation_timeout=300,
            recover_receiver=None, batch_bytes=ota_update.HTTP_BATCH_BYTES,
            before_activate=None, upload_context=None):
    _, image, entry, release_id = ota_update.load_bundle(bundle)
    current = client.status(entry["sha256"])
    save(directory / "preflight-status.json", current)
    if current.get("backend") != "dual_slot":
        raise ValueError("automatic deployment requires provisioned dual-slot recovery")
    pending = current.get("usb_ota_poc", {}).get("state") in ("PENDING", "ROLLBACK")
    if pending:
        intent = ota_update._load_activation_intent(entry["sha256"])
        if not intent or intent.get("candidate") != {
                "size": entry["bytes"], "sha256": entry["sha256"],
                "release_id": release_id}:
            raise ValueError("another activation is pending; reconcile its recorded identity")
        tx, backend, staged = entry["sha256"], current.get("backend"), current
    else:
        save(directory / "preflight-health.json", client.request("GET", "/v1/health"))
        with (directory / "upload.log").open("w") as log, redirect_stdout(log), \
                (upload_context() if upload_context else nullcontext()):
            def upload():
                return ota_update.upload(client, image, entry, release_id,
                    entry["sha256"], batch_bytes=batch_bytes,
                    machine_off=True, include_backend=True,
                    before_complete=before_activate)
            try:
                tx, backend, staged = upload()
            except ota_update.OtaHttpError as exc:
                if exc.status != 503 or recover_receiver is None:
                    raise
                status = client.status()
                health = client.request("GET", "/v1/health")
                fragmented = health.get("data_plane", {}).get(
                    "internal_heap_largest_free_block", 8192) < 8192
                if status.get("state") != "confirmed" or not fragmented:
                    raise
                # No receive was admitted. This bounded compatibility path is
                # unnecessary once the PSRAM-only receiver is installed.
                recover_receiver()
                tx, backend, staged = upload()
    if backend != "dual_slot":
        raise ValueError("automatic deployment requires provisioned dual-slot recovery")
    if staged.get("state") != "confirmed":
        prior = ota_update._load_activation_intent(tx)
        same_attempt = prior and (pending or
            prior.get("generation") == staged.get("generation"))
        error = None
        if staged.get("state") == "activating":
            error = staged.get("error")
            save(directory / "activation.json", staged)
            time.sleep(quiet_seconds)
        elif not same_attempt:
            if before_activate is not None:
                before_activate()
            try:
                receipt = ota_update.activate(client, tx, machine_off=True)
            except ota_update.OtaCliError as exc:
                if not str(exc).startswith("activation outcome is unknown"):
                    raise
                error = str(exc)
                receipt = {"outcome": "unknown", "error": error}
            save(directory / "activation.json", receipt)
            # Recovery copy and startup run without HTTP traffic. No resend.
            time.sleep(quiet_seconds)
        report = ota_update._observe_activation(
            client, tx, observation_timeout, directory / "observation.json",
            activation_error=error, activation_attempted=not same_attempt)
        if report.get("result") != "confirmed_candidate":
            if report.get("result") == "confirmed_fallback":
                ota_update._collect_observation_diagnostics(
                    client, argparse.Namespace(diagnostic_timeout=30,
                        startup_namespace_exists=False),
                    directory / "observation.json", report)
            raise ValueError("installation did not confirm: " + str(report.get("result")))
    return verify_installed(client, bundle, directory)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--machine-off", action="store_true",
                        help="authorize deployment while off; the script verifies the plug")
    parser.add_argument("--machine-entity",
                        help="Home Assistant plug entity to verify off (or set machine_entity in .local/firmware-deploy.json)")
    parser.add_argument("--bundle", type=Path, help="install an existing build directly")
    parser.add_argument("--workspace", type=Path, help="pinned build cache (remembered locally)")
    parser.add_argument("--config", type=Path, default=ROOT / ".local/workspace.json")
    parser.add_argument("--build-only", action="store_true", help="prepare the bundle without device I/O")
    parser.add_argument("--verify-only", action="store_true",
                        help="verify an existing --bundle on the device without installing")
    parser.add_argument("--quiet-seconds", type=int, default=85)
    parser.add_argument("--batch-bytes", type=int,
                        default=ota_update.HTTP_BATCH_BYTES,
                        help="upload request size, at most 1048576; use 65536 for smaller batches")
    parser.add_argument("--legacy-receiver-bootstrap", action="store_true",
                        help="force old DMA-starved firmware's existing PSRAM admission path")
    args = parser.parse_args(argv)
    if args.verify_only and (args.build_only or args.bundle is None):
        parser.error("--verify-only requires --bundle and cannot use --build-only")
    if args.legacy_receiver_bootstrap and (args.verify_only or args.build_only):
        parser.error("--legacy-receiver-bootstrap requires an installation")
    if not args.build_only and not args.machine_off:
        parser.error("--machine-off is required before deployment")
    if args.quiet_seconds < 0:
        parser.error("quiet seconds must be nonnegative")
    if not 1 <= args.batch_bytes <= ota_update.HTTP_BATCH_BYTES:
        parser.error("batch bytes must be from 1 to 1048576")
    preferences_path = ROOT / ".local/firmware-deploy.json"
    preferences = json.loads(preferences_path.read_text()) if preferences_path.exists() else {}
    machine_entity = args.machine_entity or preferences.get("machine_entity")
    if not args.build_only and (not isinstance(machine_entity, str) or not machine_entity.strip()):
        parser.error("set --machine-entity or machine_entity in .local/firmware-deploy.json")
    workspace = (args.workspace or Path(preferences.get(
        "workspace", ROOT / ".local/firmware-build"))).resolve()
    directory = ROOT / ".local/deployments" / datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    directory.mkdir(parents=True, mode=0o700)
    started = time.monotonic()
    try:
        config = None
        if not args.build_only:
            if args.config.stat().st_mode & 0o077:
                raise ValueError("controller config must be private (mode 0600)")
            config = json.loads(args.config.read_text())
            _base_url(config)
            if not isinstance(config.get("token"), str) or not config["token"]:
                raise ValueError("controller token is unavailable")
        bundle = args.bundle
        if bundle is None:
            require_committed_sources(ROOT)
            previous = preferences.get("bundle")
            if previous and reusable_bundle(ROOT, Path(previous)):
                bundle = Path(previous)
                print("Reusing verified build", bundle, flush=True)
            else:
                print("Building firmware; log:", directory / "build.log", flush=True)
                bundle = build_bundle(ROOT, workspace, directory / "artifact",
                                      directory / "build.log")
            save(preferences_path, {**preferences, "workspace": str(workspace), "bundle": str(bundle)})
        root, _, entry, release_id = ota_update.load_bundle(bundle)
        manifest = json.loads((root / "manifest.json").read_text())
        if args.build_only:
            print("Built", manifest["firmware_version"], "at", bundle)
            return 0
        client = ota_update.OtaClient(_base_url(config), config["token"])
        check_machine_off(directory, "before", machine_entity)
        def before_activate():
            check_machine_off(directory, "before-activation", machine_entity)
        def recover_receiver():
            before_activate()
            restart_receiver(config, client, directory, args.quiet_seconds)
        try:
            if args.verify_only:
                health = verify_installed(client, bundle, directory)
            else:
                print("Uploading and installing", manifest["firmware_version"], flush=True)
                health = install(client, bundle, directory, args.quiet_seconds,
                    recover_receiver=recover_receiver, batch_bytes=args.batch_bytes,
                    before_activate=before_activate,
                    upload_context=(lambda: legacy_receiver_bootstrap(config, directory, entry, release_id))
                        if args.legacy_receiver_bootstrap else None)
        finally:
            failure = sys.exc_info()[1]
            try:
                check_machine_off(directory, "after", machine_entity)
            except ValueError as exc:
                if failure is not None:
                    raise ValueError(str(failure) + "; " + str(exc)) from failure
                raise
        save(directory / "result.json", {"bundle": str(bundle),
             "firmware_version": health["firmware_version"], "state": "GOOD",
             "health_ready": True, "machine_off": True,
             "operation": "verify" if args.verify_only else "install",
             "elapsed_seconds": time.monotonic() - started})
        print("Verified" if args.verify_only else "Installed",
              health["firmware_version"], "GOOD; runtime ready; machine plug off.")
        print("Evidence:", directory)
        return 0
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as exc:
        save(directory / "failure.json", {"error": str(exc), "elapsed_seconds": time.monotonic() - started})
        print("Deployment stopped:", exc, "\nEvidence:", directory, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
