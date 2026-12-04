#!/usr/bin/env python3
"""Run one native USB OTA update and passively profile recovery and health."""
import argparse
import json
import math
import os
from pathlib import Path
import stat
import sys
import time
from types import SimpleNamespace

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

try:
    from . import ota_usb_poc, ota_update
    from .ota_usb import RawReplSession
    from .ota_observer import PassiveUsbConsole
    from .workspace import DEFAULT_CONFIG, load_config
    from .workspace_connection import (
        ControllerResponseError, WorkspaceConnection, WorkspaceConnectionError)
except ImportError:  # direct `python3 tools/profile_usb_ota_poc.py` invocation
    import ota_usb_poc
    import ota_update
    from ota_usb import RawReplSession
    from ota_observer import PassiveUsbConsole
    from workspace import DEFAULT_CONFIG, load_config
    from workspace_connection import (
        ControllerResponseError, WorkspaceConnection, WorkspaceConnectionError)


_RELEASE_ID_LENGTH = 64
HEALTH_PROBE_TIMEOUT = 1.5


def _open_private_text(path, existing=False):
    flags = os.O_WRONLY | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0)
    flags |= os.O_TRUNC if existing else os.O_EXCL
    descriptor = os.open(str(path), flags, 0o600)
    try:
        if not stat.S_ISREG(os.fstat(descriptor).st_mode):
            raise OSError("private report path is not a regular file")
        os.fchmod(descriptor, 0o600)
        return os.fdopen(descriptor, "w", encoding="utf-8")
    except BaseException:
        os.close(descriptor)
        raise


class ProfileError(RuntimeError):
    pass


def _valid_release_id(value):
    return isinstance(value, str) and len(value) == _RELEASE_ID_LENGTH and \
        all(char in "0123456789abcdef" for char in value)


def _release_id_argument(value):
    if not _valid_release_id(value):
        raise argparse.ArgumentTypeError("release ID must be 64 lowercase hex characters")
    return value


def _positive_timeout(value):
    try:
        seconds = float(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("observation timeout must be positive") from exc
    if not math.isfinite(seconds) or seconds <= 0:
        raise argparse.ArgumentTypeError("observation timeout must be positive")
    return seconds


def _port_argument(value):
    if not value.strip():
        raise argparse.ArgumentTypeError("port must not be empty")
    return value


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", required=True, type=Path)
    parser.add_argument("--port", required=True, type=_port_argument)
    parser.add_argument("--expected-release", required=True,
                        type=_release_id_argument)
    parser.add_argument("--output", required=True, type=Path,
                        help="new directory for private report and samples")
    parser.add_argument("--state-dir", required=True, type=Path,
                        help="persistent activation-intent directory reused across runs")
    parser.add_argument("--workspace-config", type=Path,
                        help="workspace connection config; defaults to tools/workspace.py setting")
    parser.add_argument("--machine-off", action="store_true", required=True,
                        help="confirm the machine is off before the update")
    parser.add_argument("--fail-startup", action="store_true",
                        help="intentionally make the candidate fail its first boot")
    parser.add_argument("--observation-timeout", type=_positive_timeout,
                        default=900, metavar="SECONDS",
                        help="host window after USB update (default 900s); health probes cap at 1.5s or remaining time; device watchdog unchanged")
    parser.add_argument("--diagnostic-timeout", type=_positive_timeout,
                        default=30, metavar="SECONDS",
                        help="separate post-observation diagnostic collection budget (default 30s)")
    parser.add_argument("--startup-namespace-exists", action="store_true",
                        help="attest coffee_startup already exists before optional NVS reads")
    parser.add_argument("--no-serial", action="store_true",
                        help="skip passive console capture and use HTTP observation only")
    return parser


def _fresh_output_path(value):
    path = Path(value).expanduser()
    if path.exists() or path.is_symlink():
        raise ProfileError("output path already exists: %s" % path)
    return path.resolve()


def _check_bundle_release(bundle, expected_release, allow_mismatch=False):
    manifest_path = Path(bundle).expanduser() / "manifest.json"
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise ProfileError("bundle manifest is unavailable or invalid") from exc
    bundle_release = manifest.get("release_id") if isinstance(manifest, dict) else None
    if not _valid_release_id(bundle_release):
        raise ProfileError("bundle manifest has an invalid release ID")
    if not allow_mismatch and bundle_release != expected_release:
        raise ProfileError("bundle release ID does not match --expected-release")
    return bundle_release


def _require_failure_startup_baseline(state, expected_release):
    if not isinstance(state, dict) or state.get("release_id") != expected_release:
        raise ProfileError("fail-startup requires the expected release to be running")
    poc = state.get("usb_ota_poc")
    if not isinstance(poc, dict) or poc.get("lookup") != "present" or \
            poc.get("state") != "GOOD":
        raise ProfileError("fail-startup requires a confirmed GOOD POC record")
    slots = poc.get("slots")
    good_slot = poc.get("good_slot")
    if not isinstance(slots, list) or len(slots) != 2 or \
            isinstance(good_slot, bool) or not isinstance(good_slot, int) or \
            good_slot not in (0, 1) or \
            slots[good_slot].get("release_id") != expected_release:
        raise ProfileError("fail-startup expected release is not the GOOD slot")
    supervision = state.get("supervision")
    if not isinstance(supervision, dict) or supervision.get("last_error") is not None:
        raise ProfileError("fail-startup requires a healthy current runtime")


def _slot_identity(slot):
    if not isinstance(slot, dict):
        return None
    identity = {key: slot.get(key) for key in ("size", "sha256", "release_id")}
    if isinstance(identity["size"], bool) or \
            not isinstance(identity["size"], int) or identity["size"] <= 0 or \
            not _valid_release_id(identity["sha256"]) or \
            not _valid_release_id(identity["release_id"]):
        return None
    return identity


def _activation_identity(activation, ready_status, preflight_state=None):
    if not isinstance(activation, dict) or not isinstance(ready_status, dict):
        return None
    intent = activation.get("intent")
    generation = intent.get("generation") if isinstance(intent, dict) else None
    candidate_slot = intent.get("candidate_slot") if isinstance(intent, dict) else None
    previous_slot = intent.get("good_slot") if isinstance(intent, dict) else None
    if isinstance(generation, bool) or not isinstance(generation, int) or \
            isinstance(candidate_slot, bool) or not isinstance(candidate_slot, int) or \
            isinstance(previous_slot, bool) or not isinstance(previous_slot, int) or \
            candidate_slot not in (0, 1) or previous_slot not in (0, 1) or \
            candidate_slot == previous_slot:
        return None
    candidate = _slot_identity({
        "size": intent.get("size"),
        "sha256": intent.get("sha256"),
        "release_id": intent.get("release_id"),
    })
    ready_generation = ready_status.get("generation")
    ready_slot = ready_status.get("target_slot")
    ready_size = ready_status.get("size")
    if candidate is None or isinstance(ready_generation, bool) or \
            not isinstance(ready_generation, int) or \
            isinstance(ready_slot, bool) or not isinstance(ready_slot, int) or \
            isinstance(ready_size, bool) or not isinstance(ready_size, int) or \
            ready_slot != candidate_slot or \
            ready_generation != generation or ready_size != candidate["size"] or \
            ready_status.get("sha256") != candidate["sha256"] or \
            ready_status.get("release_id") != candidate["release_id"]:
        return None
    previous = None
    poc = preflight_state.get("usb_ota_poc") \
        if isinstance(preflight_state, dict) else None
    slots = poc.get("slots") if isinstance(poc, dict) else None
    preflight_good_slot = poc.get("good_slot") if isinstance(poc, dict) else None
    if isinstance(poc, dict) and poc.get("lookup") == "present" and \
            poc.get("state") == "GOOD" and \
            isinstance(preflight_good_slot, int) and \
            not isinstance(preflight_good_slot, bool) and \
            preflight_good_slot == previous_slot and \
            isinstance(slots, list) and len(slots) == 2:
        previous = _slot_identity(slots[previous_slot])
    return {
        "generation": generation,
        "candidate_slot": candidate_slot,
        "candidate": candidate,
        "previous_slot": previous_slot,
        "previous": previous,
    }


def _classify_health_identity(state, identity):
    if not isinstance(state, dict) or not isinstance(identity, dict):
        return "inconclusive"
    poc = state.get("usb_ota_poc")
    if not isinstance(poc, dict) or poc.get("lookup") != "present" or \
            poc.get("state") != "GOOD":
        return "inconclusive"
    generation = poc.get("generation")
    good_slot = poc.get("good_slot")
    slots = poc.get("slots")
    if isinstance(generation, bool) or not isinstance(generation, int) or \
            generation <= identity["generation"] or \
            isinstance(good_slot, bool) or not isinstance(good_slot, int) or \
            good_slot not in (0, 1) or not isinstance(slots, list) or \
            len(slots) != 2:
        return "inconclusive"
    good = _slot_identity(slots[good_slot])
    if good_slot == identity["candidate_slot"] and good == identity["candidate"]:
        return "candidate"
    if identity.get("previous") is not None and \
            good_slot == identity["previous_slot"] and good == identity["previous"]:
        return "fallback"
    return "inconclusive"


def _safe_observation_error(exc):
    if isinstance(exc, ControllerResponseError):
        status = exc.status if isinstance(exc.status, int) else None
        message = "controller rejected health request"
        if status is not None:
            message += " (HTTP %d)" % status
        return "http_rejection", message, None
    if isinstance(exc, WorkspaceConnectionError):
        if exc.code == "connection_failed":
            return ota_update._network_error_details(exc)
        if exc.code == "unauthorized":
            return "http_rejection", "controller rejected credentials", None
        if exc.code == "invalid_response":
            return "invalid_json", "controller returned invalid health JSON", None
        safe_codes = {
            "config_invalid", "credentials_unavailable", "credentials_invalid",
            "invalid_route", "response_limit", "connection_error",
        }
        if exc.code in safe_codes:
            return "workspace_" + exc.code, \
                "controller health request failed (%s)" % exc.code, None
        return "workspace_error", "controller health request failed", None
    return "observer_error", \
        "health observation failed (%s)" % type(exc).__name__, None


def _persistent_state_path(value, output):
    path = Path(value).expanduser().resolve()
    if os.path.commonpath((str(output), str(path))) == str(output):
        raise ProfileError("--state-dir must be outside --output and reused across runs")
    return path


def _compact_summary(report):
    confirmed_state = report.get("confirmed_state") or \
        report.get("restored_state") or {}
    poc = confirmed_state.get("usb_ota_poc", {})
    if not isinstance(poc, dict):
        poc = {}
    timings = poc.get("timing_us", {})
    if not isinstance(timings, dict):
        timings = {}
    update = report.get("update", {})
    if not isinstance(update, dict):
        update = {}
    upload = update.get("upload", {})
    if not isinstance(upload, dict):
        upload = {}
    upload_status = upload.get("status", {})
    if not isinstance(upload_status, dict):
        upload_status = {}
    recovery = poc.get("recovery_profile", {})
    if not isinstance(recovery, dict):
        recovery = {}
    diagnostics = report.get("diagnostics", {})
    if not isinstance(diagnostics, dict):
        diagnostics = {}
    candidate_evidence = diagnostics.get("candidate_evidence", {})
    if not isinstance(candidate_evidence, dict):
        candidate_evidence = {}

    def integer(value):
        if isinstance(value, bool) or not isinstance(value, int):
            return None
        return value

    return {
        "accepted": bool(report.get("accepted")),
        "update_error_type": report.get("update_error_type"),
        "observation_error_type": report.get("observation_error_type"),
        "observation_error": report.get("observation_error"),
        "observation_timed_out": bool(report.get("observation_timed_out")),
        "observation_timeout_seconds": report.get("observation_timeout_seconds"),
        "health_probe_timeout_seconds": report.get("health_probe_timeout_seconds"),
        "observation_scope": report.get("observation_scope"),
        "diagnostics_status": diagnostics.get("status"),
        "native_diagnostic_evidence": diagnostics.get("native_evidence_status"),
        "candidate_diagnostics_status": candidate_evidence.get("status"),
        "device_watchdog_modified": bool(report.get("device_watchdog_modified")),
        "identity_correlation_available":
            bool(report.get("identity_correlation_available")),
        "fallback_identity_available":
            bool(report.get("fallback_identity_available")),
        "unexpected_restoration": bool(report.get("unexpected_restoration")),
        "usb_to_completed_sd_seconds": report.get("usb_to_completed_sd_seconds"),
        "first_expected_http_seconds": report.get("first_expected_http_seconds"),
        "total_update_to_healthy_seconds":
            report.get("total_update_to_healthy_seconds"),
        "host_payload_write_us": integer(report.get("host_payload_write_us")),
        "host_payload_write_calls": integer(report.get("host_payload_write_calls")),
        "host_ack_wait_us": integer(report.get("host_ack_wait_us")),
        "host_ack_count": integer(report.get("host_ack_count")),
        "native_write_us": integer(upload.get("native_write_us",
                                               upload_status.get("write_total_us"))),
        "native_fwrite_us": integer(upload_status.get("fwrite_us")),
        "native_sha_update_us": integer(upload_status.get("sha_update_us")),
        "native_storage_wait_us": integer(upload_status.get("storage_wait_us")),
        "native_finish_us": integer(upload_status.get("finish_us")),
        "native_sync_us": integer(upload.get("native_sync_us",
                                              upload_status.get("sync_us"))),
        "native_bulk_read_us": integer(upload_status.get("bulk_read_us")),
        "native_bulk_bytes_read": integer(upload_status.get("bulk_bytes_read")),
        "native_bulk_read_calls": integer(upload_status.get("bulk_read_calls")),
        "native_usb_poll_count": integer(upload_status.get("usb_poll_count")),
        "native_usb_yield_count": integer(upload_status.get("usb_yield_count")),
        "native_ack_emit_us": integer(upload_status.get("ack_emit_us")),
        "recovery_entry_us": integer(timings.get("recovery_entry_us")),
        "recovery_mount_us": integer(timings.get("recovery_mount_us")),
        "recovery_copy_us": integer(timings.get("recovery_copy_us")),
        "recovery_select_us": integer(timings.get("recovery_select_us")),
        "main_health_us": integer(timings.get("main_health_us")),
        "timing_runtime_id": confirmed_state.get("runtime_id"),
        "timing_release_id": confirmed_state.get("release_id"),
        "timing_generation": poc.get("generation"),
        "timing_good_slot": poc.get("good_slot"),
        "timing_attribution": report.get("timing_source") or
            ("current runtime at the confirming health sample"
             if confirmed_state else None),
        "serial_capture": report.get("serial_capture_details"),
        "recovery_profile": recovery if recovery.get("valid") is True else None,
    }


def _diagnostic_activation_intent(report):
    activation = report.get("update", {}).get("activation", {})
    intent = activation.get("intent") if isinstance(activation, dict) else None
    if not isinstance(intent, dict):
        return None
    return {
        "generation": intent.get("generation"),
        "candidate_slot": intent.get("candidate_slot"),
        "candidate": {
            "size": intent.get("size"),
            "sha256": intent.get("sha256"),
            "release_id": intent.get("release_id"),
        },
    }


def _collect_post_observation_diagnostics(args, output, config, report, save):
    report["activation_intent"] = _diagnostic_activation_intent(report)
    if report.get("accepted"):
        report["result"] = "confirmed_candidate"
    elif report.get("unexpected_restoration"):
        report["result"] = "confirmed_fallback"
    else:
        report["result"] = "inconclusive"
    host = config.get("host")
    port = config.get("port", 80)
    if isinstance(host, str) and ":" in host and not host.startswith("["):
        host = "[%s]" % host
    client = SimpleNamespace(
        base="http://%s:%s" % (host, port),
        token=config.get("token"),
    )
    diagnostic_args = SimpleNamespace(
        diagnostic_timeout=getattr(args, "diagnostic_timeout", 30),
        startup_namespace_exists=getattr(args, "startup_namespace_exists", False),
    )
    return ota_update._collect_observation_diagnostics(
        client, diagnostic_args, output / "result.json", report,
        save_report=save)


def _observe(args, output, config, report, started, save):
    activation = report["update"]["activation"]
    activation_intent = activation.get("intent")
    intent_generation = activation_intent.get("generation") \
        if isinstance(activation_intent, dict) else None
    if isinstance(intent_generation, bool) or not isinstance(intent_generation, int):
        report["observation_error"] = "activation intent generation unavailable"
        save()
        return 2
    report["activation_intent_generation"] = intent_generation
    upload = report.get("update", {}).get("upload", {})
    upload_status = upload.get("status", {}) if isinstance(upload, dict) else {}
    identity = _activation_identity(
        activation, upload_status, report.get("preflight_state"))
    report["activation_identity"] = identity
    report["identity_correlation_available"] = identity is not None
    report["fallback_identity_available"] = \
        identity is not None and identity.get("previous") is not None

    deadline = time.monotonic() + args.observation_timeout
    next_http = time.monotonic()
    good_samples = 0
    restored_samples = 0
    capture = None
    try:
        if not args.no_serial:
            capture = PassiveUsbConsole(args.port, output / "console.log")
            capture.start_background()
        with _open_private_text(output / "samples.jsonl") as samples:
            while True:
                now = time.monotonic()
                remaining = max(0.0, deadline - now)
                if remaining <= 0:
                    break
                if capture is not None and not capture.background_reading:
                    capture.poll()

                now = time.monotonic()
                if now >= next_http:
                    sample = {"elapsed_seconds": now - started,
                              "host_monotonic": now}
                    try:
                        request_remaining = max(0.0, deadline - time.monotonic())
                        if request_remaining <= 0:
                            break
                        request_timeout = min(HEALTH_PROBE_TIMEOUT,
                                              request_remaining)
                        state = WorkspaceConnection(config, timeout=request_timeout).request(
                            "GET", "/v1/health", timeout=request_timeout)
                        poc = state.get("usb_ota_poc", {})
                        sample.update({
                            "runtime_id": state.get("runtime_id"),
                            "release_id": state.get("release_id"),
                            "poc": poc,
                            "supervision": state.get("supervision"),
                        })
                        if state.get("release_id") == args.expected_release and \
                                "first_expected_http_seconds" not in report:
                            report["first_expected_http_seconds"] = \
                                time.monotonic() - started

                        identity_outcome = _classify_health_identity(state, identity)
                        sample["identity_outcome"] = identity_outcome
                        supervision_healthy = \
                            state.get("supervision", {}).get("last_error") is None
                        matches = (
                            identity_outcome == "candidate" and
                            state.get("release_id") == args.expected_release and
                            poc.get("timing_us", {}).get("main_health_us") is not None and
                            supervision_healthy)
                        restored = (
                            identity_outcome == "fallback" and
                            state.get("release_id") == identity["previous"]["release_id"] and
                            supervision_healthy)
                        restored_samples = restored_samples + 1 if restored else 0
                        if restored_samples >= 2:
                            report["unexpected_restoration"] = True
                            report["restored_state"] = state
                            report["restored_healthy_seconds"] = \
                                time.monotonic() - started
                        good_samples = good_samples + 1 if matches else 0
                        if good_samples >= 2:
                            report["accepted"] = True
                            report["healthy_monotonic"] = time.monotonic()
                            report["total_update_to_healthy_seconds"] = \
                                report["healthy_monotonic"] - started
                            report["confirmed_state"] = state
                            sample["accepted"] = True
                    except Exception as exc:
                        sample["error_type"] = type(exc).__name__
                        kind, message, error_number = _safe_observation_error(exc)
                        sample["error_kind"] = kind
                        sample["error"] = message
                        if error_number is not None:
                            sample["error_errno"] = error_number
                        good_samples = 0
                        restored_samples = 0

                    samples.write(json.dumps(sample) + "\n")
                    samples.flush()
                    save()
                    if report.get("accepted") or report.get("unexpected_restoration"):
                        break
                    next_http = time.monotonic() + 1
                remaining = max(0.0, deadline - time.monotonic())
                if remaining <= 0:
                    break
                time.sleep(min(0.03, remaining))
    finally:
        if capture is not None:
            capture.close()
        report["serial_capture_details"] = capture.snapshot() if capture else {
            "enabled": False, "outcome": "disabled", "bytes_received": 0}
        if report.get("accepted"):
            report["timing_source"] = \
                "candidate runtime at its confirming health sample"
        elif report.get("unexpected_restoration"):
            report["timing_source"] = \
                "restored runtime at its confirmed GOOD fallback health sample"
        else:
            report["timing_source"] = "no confirming health sample"

    report["observation_timed_out"] = not (
        report.get("accepted") or report.get("unexpected_restoration"))
    save()
    return 0 if report.get("accepted") else 2


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        output = _fresh_output_path(args.output)
        state_dir = _persistent_state_path(args.state_dir, output)
        bundle_release_id = _check_bundle_release(
            args.bundle, args.expected_release,
            allow_mismatch=args.fail_startup)
        config = load_config(args.workspace_config or DEFAULT_CONFIG)
        preflight_state = None
        if args.fail_startup:
            preflight_state = WorkspaceConnection(
                config, timeout=1.5).request("GET", "/v1/health")
            _require_failure_startup_baseline(
                preflight_state, args.expected_release)
        output.mkdir(mode=0o700, parents=True, exist_ok=False)
        os.chmod(output, 0o700)
    except Exception as exc:
        if isinstance(exc, WorkspaceConnectionError):
            error_kind, error_message, error_number = _safe_observation_error(exc)
            detail = "%s: %s" % (error_kind, error_message)
            if error_number is not None:
                detail += " (errno %d)" % error_number
        else:
            detail = str(exc)
        print("USB OTA profile preflight failed: %s" % detail[:200],
              file=sys.stderr)
        return 2

    started = time.monotonic()
    report = {
        "bundle": str(args.bundle),
        "bundle_release_id": bundle_release_id,
        "port": args.port,
        "output": str(output),
        "expected_release": args.expected_release,
        "preflight_state": preflight_state,
        "fail_startup": args.fail_startup,
        "serial_capture": not args.no_serial,
        "observation_timeout_seconds": args.observation_timeout,
        "health_probe_timeout_seconds": HEALTH_PROBE_TIMEOUT,
        "diagnostic_collection_timeout_seconds":
            getattr(args, "diagnostic_timeout", 30),
        "startup_namespace_attested":
            getattr(args, "startup_namespace_exists", False),
        "observation_scope":
            "host window after USB update; health probes cap at 1.5s or remaining; device watchdog unchanged",
        "device_watchdog_modified": False,
        "started_monotonic": started,
        "started_wall_time": time.time(),
        "accepted": False,
        "host_payload_write_us": 0,
        "host_payload_write_calls": 0,
        "host_ack_wait_us": 0,
        "host_ack_count": 0,
    }

    def save():
        report_path = output / "result.json"
        with _open_private_text(report_path, existing=report_path.exists()) as saved:
            json.dump(report, saved, indent=2)
            saved.write("\n")

    class TimedSession(RawReplSession):
        def write_binary(self, data):
            if "first_payload_monotonic" not in report:
                report["first_payload_monotonic"] = time.monotonic()
            started_ns = time.monotonic_ns()
            try:
                return super().write_binary(data)
            finally:
                report["host_payload_write_us"] += (
                    time.monotonic_ns() - started_ns) // 1000
                report["host_payload_write_calls"] += 1

        def read_event(self, *args, **kwargs):
            started_ns = time.monotonic_ns()
            kind, value = super().read_event(*args, **kwargs)
            if kind == "ACK":
                report["host_ack_wait_us"] += (
                    time.monotonic_ns() - started_ns) // 1000
                report["host_ack_count"] += 1
            if kind == "RESULT" and value.get("state") == "READY" and \
                    "receive_elapsed_us" in value and \
                    "first_payload_monotonic" in report:
                report["completed_sd_monotonic"] = time.monotonic()
                report["usb_to_completed_sd_seconds"] = \
                    report["completed_sd_monotonic"] - \
                    report["first_payload_monotonic"]
            return kind, value

    save()
    try:
        report["update"] = ota_usb_poc.update(
            args.port, str(args.bundle), machine_off=True,
            fail_startup=args.fail_startup, state_dir=state_dir,
            session_factory=TimedSession)
    except Exception as exc:
        report["update_error_type"] = type(exc).__name__
        report["update_error"] = str(exc)[:240]
        report["command_finished_monotonic"] = time.monotonic()
        save()
        print(json.dumps(_compact_summary(report), separators=(",", ":")))
        return 2

    report["command_finished_monotonic"] = time.monotonic()
    save()
    try:
        result = _observe(args, output, config, report, started, save)
    except Exception as exc:
        report["observation_error_type"] = type(exc).__name__
        save()
        result = 2
    try:
        _collect_post_observation_diagnostics(
            args, output, config, report, save)
    except Exception as exc:
        report["diagnostics"] = {
            "status": "error",
            "native_evidence_status": "unavailable",
            "error": ota_update._safe_diagnostic_error(exc),
        }
        try:
            save()
        except OSError:
            pass
    print(json.dumps(_compact_summary(report), separators=(",", ":")))
    return result


if __name__ == "__main__":
    raise SystemExit(main())
