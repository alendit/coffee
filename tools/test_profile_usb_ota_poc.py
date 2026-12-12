"""Preflight and summary witnesses for the one-shot USB OTA profiler."""
from contextlib import redirect_stderr, redirect_stdout
import errno
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock
from urllib.error import URLError

from tools import ota_observer, profile_usb_ota_poc


ROOT = Path(__file__).resolve().parents[1]
RELEASE = "a" * 64


class ProfileUsbOtaPocTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="coffee-usb-profile-")
        self.root = Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def args(self, bundle, output, release=RELEASE, machine_off=True):
        values = [
            "--bundle", str(bundle),
            "--port", "/dev/example-usb",
            "--expected-release", release,
            "--output", str(output),
            "--state-dir", str(self.root / "shared-state"),
        ]
        if machine_off:
            values.append("--machine-off")
        return values

    def make_bundle_manifest(self, release=RELEASE):
        bundle = self.root / "bundle"
        bundle.mkdir()
        (bundle / "manifest.json").write_text(
            json.dumps({"release_id": release}), encoding="utf-8")
        return bundle

    def test_invalid_release_id_is_rejected_before_output_or_update(self):
        output = self.root / "result"
        with mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            with redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    profile_usb_ota_poc.main(self.args(
                        self.root / "missing-bundle", output, release="A" * 64))

        self.assertEqual(raised.exception.code, 2)
        self.assertFalse(output.exists())
        update.assert_not_called()

    def test_cli_invalid_release_exits_before_creating_output(self):
        output = self.root / "cli-result"
        command = [
            sys.executable, str(Path(profile_usb_ota_poc.__file__).resolve()),
            "--bundle", str(self.root / "missing-bundle"),
            "--port", "/dev/example-usb",
            "--expected-release", "invalid",
            "--output", str(output),
            "--state-dir", str(self.root / "shared-state"),
            "--machine-off",
        ]
        environment = os.environ.copy()
        environment["PYTHONDONTWRITEBYTECODE"] = "1"

        completed = subprocess.run(command, cwd=str(ROOT), env=environment,
                                   text=True, capture_output=True, check=False)

        self.assertEqual(completed.returncode, 2)
        self.assertIn("release ID must be 64 lowercase hex characters",
                      completed.stderr)
        self.assertFalse(output.exists())

    def test_existing_output_is_rejected_before_bundle_read_or_update(self):
        output = self.root / "existing"
        output.mkdir()
        marker = output / "keep.txt"
        marker.write_text("existing output", encoding="utf-8")

        with mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            with redirect_stderr(io.StringIO()):
                result = profile_usb_ota_poc.main(self.args(
                    self.root / "missing-bundle", output))

        self.assertEqual(result, 2)
        self.assertEqual(marker.read_text(encoding="utf-8"), "existing output")
        update.assert_not_called()

    def test_expected_release_must_match_bundle_before_output_creation(self):
        bundle = self.make_bundle_manifest("b" * 64)
        output = self.root / "result"

        with mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            with redirect_stderr(io.StringIO()):
                result = profile_usb_ota_poc.main(self.args(bundle, output))

        self.assertEqual(result, 2)
        self.assertFalse(output.exists())
        update.assert_not_called()

    def test_machine_off_is_required_before_preflight_or_update(self):
        output = self.root / "result"
        with mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            with redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    profile_usb_ota_poc.main(self.args(
                        self.root / "missing-bundle", output, machine_off=False))

        self.assertEqual(raised.exception.code, 2)
        self.assertFalse(output.exists())
        update.assert_not_called()

    def test_state_dir_is_required_and_must_be_shared_outside_output(self):
        output = self.root / "result"
        with mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            with redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    profile_usb_ota_poc.main([
                        "--bundle", str(self.root / "missing-bundle"),
                        "--port", "/dev/example-usb",
                        "--expected-release", RELEASE,
                        "--output", str(output), "--machine-off",
                    ])
        self.assertEqual(raised.exception.code, 2)
        self.assertFalse(output.exists())
        update.assert_not_called()

        bundle = self.make_bundle_manifest()
        nested_state = output / "host-state"
        with mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            with redirect_stderr(io.StringIO()):
                result = profile_usb_ota_poc.main([
                    "--bundle", str(bundle), "--port", "/dev/example-usb",
                    "--expected-release", RELEASE, "--output", str(output),
                    "--state-dir", str(nested_state), "--machine-off",
                ])
        self.assertEqual(result, 2)
        self.assertFalse(output.exists())
        update.assert_not_called()

    def test_fail_startup_allows_old_bundle_only_for_current_good_expected_release(self):
        bundle_release = "b" * 64
        expected_release = "e" * 64
        bundle = self.make_bundle_manifest(bundle_release)
        output = self.root / "result"
        healthy_state = {
            "release_id": expected_release,
            "usb_ota_poc": {
                "lookup": "present", "state": "GOOD", "good_slot": 1,
                "slots": [
                    {"release_id": bundle_release},
                    {"release_id": expected_release},
                ],
            },
            "supervision": {"last_error": None},
        }
        update_error = OSError("injected after authorized update call")
        with mock.patch.object(profile_usb_ota_poc, "load_config",
                               return_value={"host": "example"}), \
                mock.patch.object(profile_usb_ota_poc, "WorkspaceConnection") as connection, \
                mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update",
                                  side_effect=update_error) as update:
            connection.return_value.request.return_value = healthy_state
            with redirect_stdout(io.StringIO()):
                result = profile_usb_ota_poc.main([
                    "--bundle", str(bundle), "--port", "/dev/example-usb",
                    "--expected-release", expected_release,
                    "--output", str(output),
                    "--state-dir", str(self.root / "shared-state"),
                    "--machine-off", "--fail-startup",
                ])

        self.assertEqual(result, 2)
        connection.return_value.request.assert_called_once_with("GET", "/v1/health")
        update.assert_called_once()
        self.assertEqual(update.call_args.args[1], str(bundle))
        self.assertEqual(update.call_args.kwargs["fail_startup"], True)
        report = json.loads((output / "result.json").read_text(encoding="utf-8"))
        self.assertEqual(report["bundle_release_id"], bundle_release)
        self.assertEqual(report["expected_release"], expected_release)
        self.assertEqual(report["preflight_state"]["release_id"], expected_release)
        self.assertEqual(report["update_error_type"], "OSError")

    def test_fail_startup_rejects_wrong_current_good_release_before_update(self):
        bundle = self.make_bundle_manifest("b" * 64)
        expected_release = "e" * 64
        output = self.root / "result"
        wrong_good = {
            "release_id": expected_release,
            "usb_ota_poc": {
                "lookup": "present", "state": "GOOD", "good_slot": 0,
                "slots": [{"release_id": "c" * 64},
                          {"release_id": "b" * 64}],
            },
            "supervision": {"last_error": None},
        }
        with mock.patch.object(profile_usb_ota_poc, "load_config",
                               return_value={"host": "example"}), \
                mock.patch.object(profile_usb_ota_poc, "WorkspaceConnection") as connection, \
                mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update") as update:
            connection.return_value.request.return_value = wrong_good
            with redirect_stderr(io.StringIO()):
                result = profile_usb_ota_poc.main([
                    "--bundle", str(bundle), "--port", "/dev/example-usb",
                    "--expected-release", expected_release,
                    "--output", str(output),
                    "--state-dir", str(self.root / "shared-state"),
                    "--machine-off", "--fail-startup",
                ])

        self.assertEqual(result, 2)
        connection.return_value.request.assert_called_once_with("GET", "/v1/health")
        update.assert_not_called()
        self.assertFalse(output.exists())

    def test_update_exception_is_recorded_once_without_observation_or_replay(self):
        bundle = self.make_bundle_manifest()
        output = self.root / "result"
        update_error = OSError("injected USB update failure")
        with mock.patch.object(profile_usb_ota_poc, "load_config",
                               return_value={"host": "example"}), \
                mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update",
                                  side_effect=update_error) as update:
            with redirect_stdout(io.StringIO()):
                result = profile_usb_ota_poc.main(self.args(bundle, output))

        self.assertEqual(result, 2)
        self.assertEqual(update.call_count, 1)
        self.assertFalse((output / "samples.jsonl").exists())
        report = json.loads((output / "result.json").read_text(encoding="utf-8"))
        self.assertEqual(report["update_error_type"], "OSError")
        self.assertIn("injected USB update failure", report["update_error"])
        self.assertEqual((output / "result.json").stat().st_mode & 0o777, 0o600)

    def test_profile_cli_exposes_diagnostic_budget_and_namespace_attestation(self):
        args = profile_usb_ota_poc.build_parser().parse_args([
            "--bundle", "bundle", "--port", "/dev/example-usb",
            "--expected-release", RELEASE, "--output", "output",
            "--state-dir", "state", "--machine-off",
            "--diagnostic-timeout", "4", "--startup-namespace-exists",
        ])
        self.assertEqual(args.diagnostic_timeout, 4.0)
        self.assertTrue(args.startup_namespace_exists)

    def test_confirmed_fallback_archives_shared_diagnostics_without_changing_result(self):
        from tools import panic_record, workspace_client

        bundle = self.make_bundle_manifest()
        output = self.root / "fallback-result"
        candidate_release = RELEASE
        candidate_sha = "c" * 64
        intent = {
            "port_key": "example-usb",
            "generation": 117,
            "good_slot": 0,
            "candidate_slot": 1,
            "size": 1234,
            "sha256": candidate_sha,
            "release_id": candidate_release,
        }
        update_result = {
            "upload": {"status": {}},
            "activation": {"intent": intent},
        }

        class FakeWorkspace:
            instances = []

            def __init__(self, config, timeout, execution_timeout):
                self.config = config
                self.timeout = timeout
                self.execution_timeout = execution_timeout
                self.execute_calls = 0
                type(self).instances.append(self)

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

            def execute(self, *_args, **_kwargs):
                self.execute_calls += 1
                raise AssertionError("unattested startup NVS must not be read")

        def confirmed_fallback(_args, _output, _config, report, _started, save):
            report["unexpected_restoration"] = True
            report["restored_state"] = {"release_id": "f" * 64}
            report["timing_source"] = "restored runtime at its GOOD fallback sample"
            save()
            return 2

        config = {"host": "controller", "port": 80, "token": "private-token"}
        argv = self.args(bundle, output, release=candidate_release)
        argv.extend(["--diagnostic-timeout", "2"])
        with mock.patch.object(profile_usb_ota_poc, "load_config",
                               return_value=config), \
                mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update",
                                  return_value=update_result) as update, \
                mock.patch.object(profile_usb_ota_poc, "_observe",
                                  side_effect=confirmed_fallback), \
                mock.patch.object(workspace_client, "WorkspaceClient",
                                  FakeWorkspace), \
                mock.patch.object(panic_record, "read_region_via_workspace",
                                  return_value=bytes(1024)), \
                redirect_stdout(io.StringIO()) as stdout:
            result = profile_usb_ota_poc.main(argv)
            report = json.loads((output / "result.json").read_text(
                encoding="utf-8"))
            summary = json.loads(stdout.getvalue())

        self.assertEqual(result, 2)
        update.assert_called_once()
        self.assertEqual(report["result"], "confirmed_fallback")
        self.assertEqual(report["update"]["activation"]["intent"], intent)
        self.assertEqual(report["activation_intent"], {
            "generation": 117, "candidate_slot": 1,
            "candidate": {"size": 1234, "sha256": candidate_sha,
                          "release_id": candidate_release},
        })
        self.assertEqual(report["diagnostics"]["status"], "missing")
        self.assertEqual(report["diagnostics"]["native_evidence_status"],
                         "missing")
        self.assertEqual(report["diagnostics"]["startup_records"]["status"],
                         "unsupported")
        self.assertEqual(report["diagnostics"]["candidate_evidence"]["status"],
                         "unavailable")
        self.assertIn("matching startup record or retained timeout",
                      report["diagnostics"]["candidate_evidence"]["reason"])
        self.assertEqual(report["diagnostics"]["observed_after_result"],
                         "confirmed_fallback")
        self.assertEqual(summary["diagnostics_status"], "missing")
        self.assertEqual(FakeWorkspace.instances[0].execute_calls, 0)
        self.assertNotIn("private-token", json.dumps(report))
        self.assertEqual((output / "result.json").stat().st_mode & 0o777, 0o600)

    def test_timed_session_aggregates_payload_write_and_ack_wait(self):
        bundle = self.make_bundle_manifest()
        output = self.root / "timed-result"

        class FakeRawReplSession:
            def __init__(self, _port):
                pass

            def write_binary(self, _data):
                return None

            def read_event(self, *args, **kwargs):
                return "ACK", {"received": 1}

        def fake_update(_port, _bundle, **kwargs):
            session = kwargs["session_factory"]("/dev/example-usb")
            session.write_binary(b"x")
            session.read_event(timeout=60)
            return {"upload": {"status": {}}, "activation": {"intent": {}}}

        with mock.patch.object(profile_usb_ota_poc, "load_config",
                               return_value={"host": "example"}), \
                mock.patch.object(profile_usb_ota_poc, "RawReplSession",
                                  FakeRawReplSession), \
                mock.patch.object(profile_usb_ota_poc.ota_usb_poc, "update",
                                  side_effect=fake_update) as update:
            with redirect_stdout(io.StringIO()):
                result = profile_usb_ota_poc.main(self.args(bundle, output))

        self.assertEqual(result, 2)
        update.assert_called_once()
        report = json.loads((output / "result.json").read_text(encoding="utf-8"))
        self.assertEqual(report["host_payload_write_calls"], 1)
        self.assertEqual(report["host_ack_count"], 1)
        self.assertGreaterEqual(report["host_payload_write_us"], 0)
        self.assertGreaterEqual(report["host_ack_wait_us"], 0)

    def test_health_poll_is_bounded_by_observation_deadline(self):
        clock = [10.0]
        sleeps = []
        state = {
            "release_id": "f" * 64, "runtime_id": "runtime-old",
            "usb_ota_poc": {"lookup": "present", "state": "PENDING",
                            "generation": 9, "good_slot": 0, "slots": []},
            "supervision": {"last_error": None},
        }

        def request(_method, _path, timeout=None):
            clock[0] += timeout
            return state

        args = SimpleNamespace(no_serial=True, observation_timeout=0.25,
                               expected_release="e" * 64)
        report = {"update": {"activation": {"intent": {"generation": 8}}}}
        probe_clock = SimpleNamespace(monotonic=lambda: clock[0], sleep=sleeps.append)
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.object(profile_usb_ota_poc, "time", probe_clock), \
                mock.patch.object(profile_usb_ota_poc, "WorkspaceConnection") as connection:
            connection.return_value.request.side_effect = request
            result = profile_usb_ota_poc._observe(
                args, Path(temporary), {}, report, 10.0, lambda: None)

        self.assertEqual(result, 2)
        connection.return_value.request.assert_called_once_with(
            "GET", "/v1/health", timeout=0.25)
        self.assertEqual(sleeps, [])
        self.assertTrue(report["observation_timed_out"])
        self.assertEqual(report["serial_capture_details"]["outcome"], "disabled")

    def test_usb_profile_capture_reads_during_blocking_health_probe(self):
        reader_threads = []
        reader_condition = threading.Condition()
        reads_during_probe = []
        state = {"release_id": "f" * 64, "runtime_id": "runtime-old",
                 "usb_ota_poc": {"lookup": "present", "state": "PENDING",
                                 "generation": 9, "good_slot": 0, "slots": []},
                 "supervision": {"last_error": None}}

        class FakeSerial:
            def __init__(self):
                self.dtr = self.rts = False

            def open(self):
                pass

            def read(self, _count):
                with reader_condition:
                    reader_threads.append(threading.get_ident())
                    reader_condition.notify()
                return b"boot"

            def close(self):
                pass

        class FakeSerialModule:
            Serial = FakeSerial
            SerialException = OSError

        def request(_method, _path, timeout=None):
            # Wait for a new read during this request. A fixed sleep could
            # end before the background reader was scheduled on a busy host.
            with reader_condition:
                before = len(reader_threads)
                reader_condition.wait_for(lambda: len(reader_threads) > before,
                                          timeout=1)
                reads_during_probe.extend(reader_threads[before:])
            return state

        args = SimpleNamespace(no_serial=False, port="/dev/test",
                               observation_timeout=0.28,
                               expected_release="e" * 64)
        report = {"update": {"upload": {"status": {}},
                             "activation": {"intent": {"generation": 8}}}}
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.object(ota_observer, "serial", FakeSerialModule), \
                mock.patch.object(profile_usb_ota_poc, "WorkspaceConnection") as connection:
            connection.return_value.request.side_effect = request
            result = profile_usb_ota_poc._observe(
                args, Path(temporary), {}, report, time.monotonic(), lambda: None)
            console_path = Path(temporary) / "console.log"
            samples_path = Path(temporary) / "samples.jsonl"
            console_mode = console_path.stat().st_mode & 0o777
            samples_mode = samples_path.stat().st_mode & 0o777
            console_bytes = console_path.read_bytes()

        self.assertEqual(result, 2)
        self.assertTrue(reads_during_probe)
        self.assertTrue(all(thread_id != threading.get_ident()
                            for thread_id in reads_during_probe))
        self.assertEqual(report["serial_capture_details"]["outcome"], "captured")
        self.assertGreater(report["serial_capture_details"]["bytes_received"], 0)
        self.assertIn(b"boot", console_bytes)
        self.assertEqual(console_mode, 0o600)
        self.assertEqual(samples_mode, 0o600)
        self.assertLessEqual(
            connection.return_value.request.call_args.kwargs["timeout"], 0.28)

    def test_health_sample_persists_sanitized_nested_network_diagnostics(self):
        failure = profile_usb_ota_poc.WorkspaceConnectionError(
            "controller HTTP request failed", code="connection_failed")
        failure.__cause__ = URLError(ConnectionResetError(
            errno.ECONNRESET, "PRIVATE-RESPONSE-DATA"))

        def request(*_args, **_kwargs):
            raise failure

        args = SimpleNamespace(no_serial=True, observation_timeout=0.15,
                               expected_release="e" * 64)
        report = {"update": {"upload": {"status": {}},
                             "activation": {"intent": {"generation": 8}}}}
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.object(profile_usb_ota_poc, "WorkspaceConnection") as connection:
            connection.return_value.request.side_effect = request
            result = profile_usb_ota_poc._observe(
                args, Path(temporary), {}, report, time.monotonic(), lambda: None)
            sample = json.loads(
                (Path(temporary) / "samples.jsonl").read_text(encoding="utf-8"))

        self.assertEqual(result, 2)
        self.assertEqual(sample["error_kind"], "connection_reset")
        self.assertEqual(sample["error_errno"], errno.ECONNRESET)
        self.assertNotIn("PRIVATE-RESPONSE-DATA", sample["error"])

    def test_usb_profile_identity_requires_exact_candidate_or_previous_slot(self):
        candidate = {"size": 1234, "sha256": "c" * 64,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        activation = {"intent": {
            "generation": 8, "good_slot": 0, "candidate_slot": 1,
            "size": candidate["size"], "sha256": candidate["sha256"],
            "release_id": candidate["release_id"],
        }}
        ready_status = {
            "generation": 8, "target_slot": 1,
            "size": candidate["size"], "sha256": candidate["sha256"],
            "release_id": candidate["release_id"],
        }
        preflight_state = {"usb_ota_poc": {
            "lookup": "present", "state": "GOOD", "good_slot": 0,
            "slots": [previous, candidate],
        }}
        identity = profile_usb_ota_poc._activation_identity(
            activation, ready_status, preflight_state)
        self.assertIsNotNone(identity)

        candidate_state = {"release_id": candidate["release_id"],
            "usb_ota_poc": {"lookup": "present", "state": "GOOD",
                            "generation": 10, "good_slot": 1,
                            "slots": [previous, candidate]}}
        self.assertEqual(profile_usb_ota_poc._classify_health_identity(
            candidate_state, identity), "candidate")

        fallback_state = {"release_id": previous["release_id"],
            "usb_ota_poc": {"lookup": "present", "state": "GOOD",
                            "generation": 10, "good_slot": 0,
                            "slots": [previous, candidate]}}
        self.assertEqual(profile_usb_ota_poc._classify_health_identity(
            fallback_state, identity), "fallback")
        candidate_only = profile_usb_ota_poc._activation_identity(
            activation, ready_status)
        self.assertEqual(profile_usb_ota_poc._classify_health_identity(
            fallback_state, candidate_only), "inconclusive")

        wrong_digest = dict(candidate, sha256="a" * 64)
        mismatched_state = {"release_id": candidate["release_id"],
            "usb_ota_poc": {"lookup": "present", "state": "GOOD",
                            "generation": 10, "good_slot": 1,
                            "slots": [previous, wrong_digest]}}
        self.assertEqual(profile_usb_ota_poc._classify_health_identity(
            mismatched_state, identity), "inconclusive")
        fallback_state["usb_ota_poc"]["generation"] = 8
        self.assertEqual(profile_usb_ota_poc._classify_health_identity(
            fallback_state, identity), "inconclusive")

    def test_workspace_errors_are_sanitized_and_classify_nested_network_cause(self):
        failure = profile_usb_ota_poc.WorkspaceConnectionError(
            "controller HTTP request failed", code="connection_failed")
        failure.__cause__ = URLError(ConnectionResetError(
            errno.ECONNRESET, "PRIVATE-RESPONSE-DATA"))
        kind, message, error_number = \
            profile_usb_ota_poc._safe_observation_error(failure)
        self.assertEqual(kind, "connection_reset")
        self.assertEqual(message, "connection reset")
        self.assertEqual(error_number, errno.ECONNRESET)
        self.assertNotIn("PRIVATE-RESPONSE-DATA", message)

        rejection = profile_usb_ota_poc.ControllerResponseError(
            503, "controller_rejected", "PRIVATE-RESPONSE-DATA")
        kind, message, error_number = \
            profile_usb_ota_poc._safe_observation_error(rejection)
        self.assertEqual(kind, "http_rejection")
        self.assertEqual(message, "controller rejected health request (HTTP 503)")
        self.assertIsNone(error_number)
        self.assertNotIn("PRIVATE-RESPONSE-DATA", message)

        unknown_code = profile_usb_ota_poc.WorkspaceConnectionError(
            "PRIVATE-RESPONSE-DATA", code="PRIVATE-RESPONSE-DATA")
        kind, message, _ = \
            profile_usb_ota_poc._safe_observation_error(unknown_code)
        self.assertEqual(kind, "workspace_error")
        self.assertEqual(message, "controller health request failed")
        self.assertNotIn("PRIVATE-RESPONSE-DATA", message)

    def test_compact_summary_exposes_native_profile_timings(self):
        report = {
            "accepted": True,
            "host_payload_write_us": 200,
            "host_payload_write_calls": 4,
            "host_ack_wait_us": 300,
            "host_ack_count": 4,
            "serial_capture_details": {
                "enabled": True, "outcome": "no_output", "bytes_received": 0,
                "open_attempts": 2, "reconnects": 0,
            },
            "observation_timeout_seconds": 900,
            "health_probe_timeout_seconds": 1.5,
            "observation_scope": "host-only; device watchdog unchanged",
            "device_watchdog_modified": False,
            "identity_correlation_available": True,
            "fallback_identity_available": True,
            "timing_source": "current runtime at the confirming health sample",
            "update": {"upload": {
                "native_write_us": 123, "native_sync_us": 45,
                "status": {
                    "fwrite_us": 100, "sha_update_us": 23,
                    "storage_wait_us": 150, "finish_us": 40,
                    "bulk_read_us": 500, "bulk_bytes_read": 65536,
                    "bulk_read_calls": 4, "usb_poll_count": 8,
                    "usb_yield_count": 3, "ack_emit_us": 20,
                },
            }},
            "confirmed_state": {
                "runtime_id": "runtime-10", "release_id": "e" * 64,
                "usb_ota_poc": {"timing_us": {
                    "recovery_entry_us": 123,
                    "recovery_mount_us": 234,
                    "recovery_copy_us": 678,
                    "recovery_select_us": 456,
                    "main_health_us": 90,
                }, "generation": 10, "good_slot": 1,
                    "recovery_profile": {
                        "valid": True, "source_generation": 8,
                        "source_slot": 1, "bytes_written": 65536,
                    }},
            },
        }

        summary = profile_usb_ota_poc._compact_summary(report)

        self.assertEqual((summary["native_write_us"], summary["native_sync_us"],
                          summary["native_fwrite_us"],
                          summary["native_sha_update_us"],
                          summary["native_storage_wait_us"],
                          summary["native_finish_us"],
                          summary["native_bulk_read_us"],
                          summary["native_bulk_bytes_read"],
                          summary["native_bulk_read_calls"],
                          summary["native_usb_poll_count"],
                          summary["native_usb_yield_count"],
                          summary["native_ack_emit_us"],
                          summary["host_payload_write_us"],
                          summary["host_payload_write_calls"],
                          summary["host_ack_wait_us"],
                          summary["host_ack_count"],
                          summary["recovery_entry_us"], summary["recovery_mount_us"],
                          summary["recovery_copy_us"], summary["recovery_select_us"],
                          summary["main_health_us"],
                          summary["recovery_profile"]["source_generation"],
                          summary["recovery_profile"]["bytes_written"]),
                         (123, 45, 100, 23, 150, 40, 500, 65536, 4, 8, 3,
                          20, 200, 4, 300, 4, 123, 234, 678, 456, 90, 8,
                          65536))
        self.assertIsNotNone(summary["recovery_profile"])
        self.assertEqual(summary["timing_runtime_id"], "runtime-10")
        self.assertEqual(summary["timing_release_id"], "e" * 64)
        self.assertEqual(summary["timing_generation"], 10)
        self.assertEqual(summary["timing_attribution"],
                         "current runtime at the confirming health sample")
        self.assertEqual(summary["serial_capture"]["outcome"], "no_output")
        self.assertEqual(summary["observation_timeout_seconds"], 900)
        self.assertEqual(summary["health_probe_timeout_seconds"], 1.5)
        self.assertFalse(summary["device_watchdog_modified"])
        self.assertTrue(summary["identity_correlation_available"])
        self.assertTrue(summary["fallback_identity_available"])

        restored_summary = profile_usb_ota_poc._compact_summary({
            "unexpected_restoration": True,
            "timing_source":
                "restored runtime at its confirmed GOOD fallback health sample",
            "restored_state": {"runtime_id": "runtime-old",
                "release_id": "f" * 64,
                "usb_ota_poc": {"generation": 120, "good_slot": 0,
                    "timing_us": {"recovery_copy_us": 456,
                                  "main_health_us": 90}}},
        })
        self.assertEqual(restored_summary["timing_runtime_id"], "runtime-old")
        self.assertEqual(restored_summary["timing_release_id"], "f" * 64)
        self.assertEqual(restored_summary["recovery_copy_us"], 456)
        self.assertEqual(restored_summary["timing_attribution"],
                         "restored runtime at its confirmed GOOD fallback health sample")

        # Do not present old or malformed snapshots without the producer's
        # discriminator as measured recovery profiles.
        no_discriminator = profile_usb_ota_poc._compact_summary({
            "confirmed_state": {"usb_ota_poc": {
                "recovery_profile": {"source_generation": 8},
            }},
        })
        self.assertIsNone(no_discriminator["recovery_profile"])

    def test_compact_summary_tolerates_current_firmware_without_new_metrics(self):
        summary = profile_usb_ota_poc._compact_summary({
            "accepted": True,
            "update": {"upload": {"status": {"state": "READY"}}},
            "confirmed_state": {"usb_ota_poc": {
                "timing_us": {"main_health_us": 10},
            }},
        })
        self.assertEqual(summary["main_health_us"], 10)
        self.assertIsNone(summary["native_fwrite_us"])
        self.assertIsNone(summary["native_bulk_read_us"])
        self.assertIsNone(summary["recovery_profile"])


if __name__ == "__main__":
    unittest.main()
