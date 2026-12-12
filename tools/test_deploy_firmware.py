"""Exercise release reuse and the production upload/activation/confirmation path."""
import json
import io
import sys
import types
from contextlib import redirect_stderr
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from tools import deploy_firmware as deploy, ota_update
from tools import test_ota_update


MACHINE_ENTITY = "switch.coffee_machine"


def healthy(release):
    return {"firmware_version": "20261107091816", "release_id": release,
        "runtime_id": "new-runtime", "network": {"connected": True, "last_error": None},
        "control_worker": {"state": "ready", "error": None, "release_error": None},
        "workspace": {"state": "ready", "last_error": None},
        "data_plane": {"storage_state": "ready", "storage_error": None,
                       "shot_store_state": "ready", "shot_store_error": None},
        "supervision": {"last_error": None}, "http": {"last_error": None},
        "transport": {"state": "running", "stopped": False,
                      "machine_io_enabled": True, "last_error": "none"}}


class DeployFirmwareTests(unittest.TestCase):
    def test_legacy_bootstrap_releases_reservation_before_upload_even_if_admission_fails(self):
        for fail_admission in (False, True):
            with self.subTest(fail_admission=fail_admission), tempfile.TemporaryDirectory() as temporary:
                namespace = {}
                session = mock.MagicMock()
                def execute(code):
                    try:
                        exec(code, namespace)
                    except RuntimeError:
                        return {"status": "error", "runtime_id": "old-runtime"}
                    else:
                        return {"status": "ok", "runtime_id": "old-runtime"}
                session.execute.side_effect = execute
                active = False
                previous_stack = 4096
                target = None
                class Thread:
                    def stack_size(inner, size):
                        nonlocal previous_stack
                        old, previous_stack = previous_stack, size
                        return old
                    def start_new_thread(inner, function, args):
                        nonlocal active, target
                        active, target = True, function
                def sleep(milliseconds):
                    nonlocal active
                    target()
                    active = False
                def admit(machine_off, size, sha, release):
                    self.assertTrue(active)
                    self.assertEqual(previous_stack, 8192)
                    self.assertEqual((machine_off, size, sha, release),
                                     (True, 65536, "a" * 64, "b" * 64))
                    if fail_admission:
                        raise RuntimeError("native admission failed")
                    return {"state": "receiving", "received": 0}
                modules = {
                    "_thread": Thread(),
                    "time": types.SimpleNamespace(sleep_ms=sleep, ticks_ms=lambda: 0,
                        ticks_add=lambda a, b: a + b, ticks_diff=lambda a, b: a - b),
                    "esp32": types.SimpleNamespace(idf_heap_info=lambda caps:
                        [(32768, 4548 if active else 13020, 4096 if active else 8192, 4)]),
                    "coffee_uart": types.SimpleNamespace(usb_ota_poc_http_receive_begin=admit),
                }
                with mock.patch.dict(sys.modules, modules), \
                        mock.patch.object(deploy, "WorkspaceClient") as client:
                    client.return_value.__enter__.return_value = session
                    try:
                        with deploy.legacy_receiver_bootstrap({}, Path(temporary),
                                {"bytes": 65536, "sha256": "a" * 64}, "b" * 64):
                            self.assertFalse(active, "release DMA before upload starts")
                    except ValueError as exc:
                        self.assertTrue(fail_admission)
                        self.assertIn("receiver bootstrap failed", str(exc))
                    else:
                        self.assertFalse(fail_admission)
                    self.assertFalse(active)
                    self.assertEqual(previous_stack, 4096)
                    self.assertEqual(session.execute.call_count, 1)

    def test_cached_target_syntax_failure_stops_before_firmware_build(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            project, workspace = root / "project", root / "workspace"
            (project / "tools").mkdir(parents=True)
            (project / "tools/build-firmware.sh").write_text("unused recipe\n")
            compiler = workspace / "uiflow/micropython/mpy-cross/build/mpy-cross"
            compiler.parent.mkdir(parents=True)
            compiler.touch()
            failure = subprocess.CompletedProcess([], 1, stdout="SyntaxError: target syntax")
            with mock.patch.object(deploy, "BOARD_FILES", ("native_transport.py",)), \
                    mock.patch.object(deploy.subprocess, "run", return_value=failure) as run:
                with self.assertRaisesRegex(ValueError,
                        "MicroPython syntax preflight failed for native_transport.py"):
                    deploy.build_bundle(project, workspace, root / "output", root / "build.log")
            self.assertEqual(run.call_count, 1)
            self.assertEqual(run.call_args.args[0][0], str(compiler))
            self.assertFalse((root / "build.log").exists())

    def bundle(self, root):
        image, entry, release = test_ota_update.OtaUpdateTests().make_bundle(root)
        metadata = json.loads((root / "manifest.json").read_text())
        metadata["firmware_version"] = "20261107091816"
        (root / "manifest.json").write_text(json.dumps(metadata))
        return image, entry, release

    def test_existing_bundle_uploads_installs_confirms_and_does_not_reactivate(self):
        for lose_activation_response, fragmented, batch_bytes, auto_install in (
                (False, False, ota_update.HTTP_BATCH_BYTES, False),
                (True, False, ota_update.HTTP_BATCH_BYTES, False),
                (False, True, ota_update.HTTP_BATCH_BYTES, True),
                (False, False, 3, True),
                (True, False, ota_update.HTTP_BATCH_BYTES, True)):
            with self.subTest(lost_response=lose_activation_response, fragmented=fragmented), \
                    tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                image, entry, release = self.bundle(root / "bundle")

                class Board(test_ota_update.FakeClient):
                    recovered = not fragmented
                    def status(self, transaction_id=None, timeout=None):
                        return super().status(transaction_id, timeout)

                    def request(self, method, path, body=None, headers=None):
                        if path == "/v1/ota/uploads" and not self.recovered:
                            raise ota_update.OtaHttpError(503)
                        if path == "/v1/health":
                            result = healthy(release)
                            result["data_plane"]["internal_heap_largest_free_block"] = \
                                29696 if self.recovered else 7680
                            return result
                        result = super().request(method, path, body, headers)
                        if path.endswith("/complete"):
                            self.status_value["usb_ota_poc"]["state"] = "READY"
                            self.status_value["usb_ota_poc"]["slots"][1] = {
                                "size": entry["bytes"], "sha256": entry["sha256"],
                                "release_id": release}
                        if path == "/v1/ota/activate" or \
                                (self.auto_install and path.endswith("/complete")):
                            assert before_activate.called
                            assert ota_update._load_activation_intent(entry["sha256"])
                            self.status_value.update(state="confirmed", generation=9,
                                                     good_slot=1)
                            self.status_value["usb_ota_poc"].update(
                                state="GOOD", generation=9, good_slot=1)
                            if lose_activation_response:
                                raise ota_update.OtaCliError("connection lost after send")
                        return result

                board = Board(entry["bytes"], entry["sha256"], release)
                board.dual_slot = True
                board.auto_install = auto_install
                board.status_value.update(backend="dual_slot", state="confirmed",
                    sha256="d" * 64, release_id="e" * 64,
                    usb_ota_poc={"state": "GOOD"})
                run = root / "run"
                run.mkdir()
                recoveries = []
                def recover():
                    recoveries.append(True)
                    board.recovered = True
                before_activate = mock.Mock()
                # The observer schedules the second confirmation one second
                # after the first. A no-op sleep spins and records every poll.
                elapsed = 0.0
                def advance(seconds):
                    nonlocal elapsed
                    elapsed += seconds
                clock = mock.Mock(wraps=ota_update.time)
                clock.monotonic.side_effect = lambda: elapsed
                clock.sleep.side_effect = advance
                with mock.patch.object(ota_update.Path, "home", return_value=root), \
                        mock.patch.object(ota_update, "time", clock), \
                        mock.patch.object(deploy, "time", clock):
                    health = deploy.install(board, root / "bundle", run, quiet_seconds=85,
                                            recover_receiver=recover,
                                            batch_bytes=batch_bytes,
                                            before_activate=before_activate)
                    self.assertEqual(health["runtime_id"], "new-runtime")
                    clock.sleep.assert_any_call(85)
                    report = json.loads((run / "observation.json").read_text())
                    self.assertEqual(report["result"], "confirmed_candidate")
                    self.assertGreaterEqual(report["observation_elapsed_seconds"], 1.0)
                    before = len(board.calls)
                    deploy.install(board, root / "bundle", run)
                    self.assertFalse(any(call[0] == "POST" for call in board.calls[before:]))
                self.assertEqual(sum(call[1] == "/v1/ota/activate"
                                     for call in board.calls), 0 if auto_install else 1)
                self.assertEqual(len(recoveries), int(fragmented))
                self.assertEqual(before_activate.call_count, 1 if auto_install else 2)
                self.assertTrue(json.loads((run / "health-verdict.json").read_text())["ready"])
                self.assertEqual(json.loads((run / "health.json").read_text())["release_id"], release)
                transferred = b"".join(call[2] for call in board.calls
                    if call[0] == "PUT" and call[1].endswith("/chunk"))
                self.assertEqual(image.read_bytes(), transferred)
                self.assertTrue(all(len(call[2]) <= batch_bytes for call in board.calls
                    if call[0] == "PUT" and call[1].endswith("/chunk")))

    def test_reuse_accepts_documentation_commit_but_rebuilds_changed_sources(self):
        with tempfile.TemporaryDirectory() as temporary:
            project = Path(temporary) / "project"
            project.mkdir()
            def git(*args):
                return subprocess.check_output(["git", "-C", str(project),
                    "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                    *args], text=True, stderr=subprocess.DEVNULL).strip()
            git("init")
            (project / "firmware").mkdir()
            (project / "firmware/main.py").write_text("version = 1\n")
            git("add", ".")
            git("commit", "-m", "source")
            revision = git("rev-parse", "HEAD")
            git("tag", "20261107091816")
            bundle = Path(temporary) / "bundle"
            self.bundle(bundle)
            manifest = json.loads((bundle / "manifest.json").read_text())
            manifest["source_revision"] = revision
            (bundle / "manifest.json").write_text(json.dumps(manifest))
            (project / "README.md").write_text("documentation\n")
            git("add", ".")
            git("commit", "-m", "docs")
            self.assertTrue(deploy.reusable_bundle(project, bundle))
            (project / "firmware/main.py").write_text("version = 2\n")
            git("add", ".")
            git("commit", "-m", "changed source")
            self.assertFalse(deploy.reusable_bundle(project, bundle))

    def test_machine_off_required_before_build_or_device_io(self):
        with mock.patch.object(deploy, "build_bundle") as build, \
                mock.patch.object(deploy, "WorkspaceClient") as workspace, \
                redirect_stderr(io.StringIO()), \
                self.assertRaises(SystemExit):
            deploy.main([])
        build.assert_not_called()
        workspace.assert_not_called()

    def test_pending_attempt_is_observed_without_upload_or_activation(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            _, entry, release = self.bundle(root / "bundle")
            candidate = {"size": entry["bytes"], "sha256": entry["sha256"],
                         "release_id": release}
            intent = {"generation": 7, "candidate": candidate}
            client = mock.Mock()
            client.status.side_effect = [
                {"backend": "dual_slot", "generation": 8,
                 "usb_ota_poc": {"state": "PENDING"}},
                {"sha256": entry["sha256"], "state": "confirmed", "generation": 9,
                 "good_slot": 1, "usb_ota_poc": {"state": "GOOD"}}]
            client.request.return_value = healthy(release)
            with mock.patch.object(ota_update, "_load_activation_intent", return_value=intent), \
                    mock.patch.object(ota_update, "upload") as upload, \
                    mock.patch.object(ota_update, "activate") as activate, \
                    mock.patch.object(ota_update, "_observe_activation",
                                      return_value={"result": "confirmed_candidate"}) as observe:
                deploy.install(client, root / "bundle", root)
                upload.assert_not_called()
                activate.assert_not_called()
                self.assertFalse(observe.call_args.kwargs["activation_attempted"])

    def test_existing_bundle_does_not_require_clean_local_sources(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.bundle(root / "bundle")
            config = root / "workspace.json"
            config.write_text(json.dumps({"host": "controller", "token": "private"}))
            config.chmod(0o600)
            with mock.patch.object(deploy, "ROOT", root), \
                    mock.patch.object(deploy, "require_committed_sources") as clean, \
                    mock.patch.object(deploy, "build_bundle") as build, \
                    mock.patch.object(deploy, "check_machine_off") as power, \
                    mock.patch.object(ota_update, "OtaClient") as client, \
                    mock.patch.object(deploy, "install", return_value={
                        "runtime_id": "runtime", "firmware_version": "20261107091816"}), \
                    mock.patch("sys.stdout", new_callable=io.StringIO):
                client.return_value.status.return_value = {"backend": "dual_slot"}
                preferences = root / ".local/firmware-deploy.json"
                preferences.parent.mkdir()
                preferences.write_text(json.dumps({"machine_entity": MACHINE_ENTITY}))
                self.assertEqual(deploy.main(["--machine-off", "--bundle",
                    str(root / "bundle"), "--config", str(config)]), 0)
                clean.assert_not_called()
                build.assert_not_called()
                self.assertEqual([c.args[1] for c in power.call_args_list], ["before", "after"])
                self.assertTrue(all(call.args[2] == MACHINE_ENTITY for call in power.call_args_list))

    def test_plug_check_records_only_state_and_fails_closed(self):
        for state in ("off", "on", "unavailable"):
            with self.subTest(state=state), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                # The installed hass-cli returns a one-item list for state get.
                response = [{"entity_id": MACHINE_ENTITY, "state": state,
                             "last_changed": "2026-11-07T13:10:19Z", "attributes": {"other": "ignored"}}]
                with mock.patch.object(deploy.subprocess, "run", return_value=
                        subprocess.CompletedProcess([], 0, json.dumps(response))) as command:
                    if state == "off":
                        deploy.check_machine_off(root, "before", MACHINE_ENTITY)
                    else:
                        with self.assertRaisesRegex(ValueError, "not off"):
                            deploy.check_machine_off(root, "before", MACHINE_ENTITY)
                self.assertEqual(command.call_args.args[0],
                    ["hass-cli", "-o", "json", "state", "get", MACHINE_ENTITY])
                receipt = json.loads((root / "machine-before.json").read_text())
                self.assertEqual(receipt["state"], state)
                self.assertNotIn("attributes", receipt)

    def test_plug_check_failure_does_not_disclose_cli_output(self):
        for outcome in (subprocess.TimeoutExpired("hass-cli", 20),
                subprocess.CalledProcessError(1, "hass-cli", stderr="private detail"),
                subprocess.CompletedProcess([], 0, "not json"),
                subprocess.CompletedProcess([], 0, "[]"),
                subprocess.CompletedProcess([], 0, '[{"state":"off"},{"state":"off"}]'),
                subprocess.CompletedProcess([], 0, '{"entity_id":"another", "state":"off"}')):
            with self.subTest(outcome=type(outcome).__name__), tempfile.TemporaryDirectory() as temporary:
                with mock.patch.object(deploy.subprocess, "run") as command:
                    if isinstance(outcome, Exception):
                        command.side_effect = outcome
                    else:
                        command.return_value = outcome
                    with self.assertRaisesRegex(ValueError, "cannot verify") as error:
                        deploy.check_machine_off(Path(temporary), "before", MACHINE_ENTITY)
                self.assertNotIn("private detail", str(error.exception))

    def test_main_verifies_installed_bundle_and_records_all_acceptance(self):
        # A confirmed slot can still have a failed owner. Run the real CLI
        # orchestration and verification against both post-boot health outcomes.
        for verify_only, failed, plug_after in (
                (False, False, "off"), (True, False, "off"),
                (True, True, "off"), (True, False, "on"), (True, True, "on")):
            with self.subTest(verify_only=verify_only, failed=failed, plug_after=plug_after), \
                    tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                _, entry, release = self.bundle(root / "bundle")
                config = root / "workspace.json"
                config.write_text(json.dumps({"host": "controller", "token": "private"}))
                config.chmod(0o600)
                health = healthy(release)
                health["http"]["last_error"] = "request TimeoutError: "
                if failed:
                    health["data_plane"]["shot_store_state"] = "failed"
                    health["data_plane"]["shot_store_error"] = "database failure"
                status = {"backend": "dual_slot", "state": "confirmed", "generation": 9,
                          "good_slot": 1, "sha256": entry["sha256"], "release_id": release,
                          "size": entry["bytes"], "transaction_id": entry["sha256"],
                          "usb_ota_poc": {"state": "GOOD"}}
                responses = [subprocess.CompletedProcess([], 0, json.dumps([{
                    "entity_id": MACHINE_ENTITY, "state": state}])) for state in ("off", plug_after)]
                unsuccessful = failed or plug_after != "off"
                with mock.patch.object(deploy, "ROOT", root), \
                        mock.patch.object(ota_update, "OtaClient") as client, \
                        mock.patch.object(deploy.subprocess, "run", side_effect=responses) as plug, \
                        mock.patch("sys.stdout", new_callable=io.StringIO), \
                        redirect_stderr(io.StringIO()):
                    client.return_value.status.return_value = status
                    client.return_value.request.return_value = health
                    args = ["--machine-off", "--machine-entity", MACHINE_ENTITY,
                            "--bundle", str(root / "bundle"),
                            "--config", str(config)] + (["--verify-only"] if verify_only else [])
                    self.assertEqual(deploy.main(args), int(unsuccessful))
                self.assertEqual(plug.call_count, 2)
                self.assertTrue(all(call.args[0] == "GET" for call in
                    client.return_value.request.call_args_list))
                run, = (root / ".local/deployments").iterdir()
                self.assertEqual(json.loads((run / "health.json").read_text()), health)
                self.assertEqual(json.loads((run / "health-verdict.json").read_text())["ready"], not failed)
                self.assertTrue((run / "machine-after.json").exists())
                self.assertEqual((run / "result.json").exists(), not unsuccessful)
                self.assertEqual((run / "failure.json").exists(), unsuccessful)
                if failed and plug_after != "off":
                    error = json.loads((run / "failure.json").read_text())["error"]
                    self.assertIn("shot_store_state", error)
                    self.assertIn("not off", error)

    def test_machine_on_stops_before_controller_io(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.bundle(root / "bundle")
            config = root / "workspace.json"
            config.write_text(json.dumps({"host": "controller", "token": "private"}))
            config.chmod(0o600)
            response = json.dumps({"entity_id": MACHINE_ENTITY, "state": "on"})
            with mock.patch.object(deploy, "ROOT", root), \
                    mock.patch.object(ota_update, "OtaClient") as client, \
                    mock.patch.object(deploy.subprocess, "run", return_value=
                        subprocess.CompletedProcess([], 0, response)), \
                    redirect_stderr(io.StringIO()):
                self.assertEqual(deploy.main(["--machine-off", "--machine-entity", MACHINE_ENTITY,
                                             "--bundle", str(root / "bundle"), "--config", str(config)]), 1)
            client.return_value.status.assert_not_called()
            client.return_value.request.assert_not_called()

    def test_power_change_after_upload_prevents_activation(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            _, entry, release = self.bundle(root / "bundle")
            client = mock.Mock()
            client.status.return_value = {"backend": "dual_slot", "usb_ota_poc": {"state": "GOOD"}}
            client.request.return_value = healthy(release)
            before_activate = mock.Mock(side_effect=ValueError("machine plug is not off: on"))
            with mock.patch.object(ota_update, "upload", return_value=(
                    entry["sha256"], "dual_slot", {"state": "staged", "generation": 8})), \
                    mock.patch.object(ota_update, "_load_activation_intent", return_value=None), \
                    mock.patch.object(ota_update, "activate") as activate:
                with self.assertRaisesRegex(ValueError, "not off"):
                    deploy.install(client, root / "bundle", root, before_activate=before_activate)
            before_activate.assert_called_once()
            activate.assert_not_called()

    def test_settled_fallback_collects_diagnostics_without_replaying_activation(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            _, entry, release = self.bundle(root / "bundle")
            intent = {"generation": 7, "candidate": {
                "size": entry["bytes"], "sha256": entry["sha256"],
                "release_id": release}}
            client = mock.Mock()
            client.status.return_value = {"backend": "dual_slot",
                "usb_ota_poc": {"state": "PENDING"}}
            report = {"result": "confirmed_fallback"}
            with mock.patch.object(ota_update, "_load_activation_intent", return_value=intent), \
                    mock.patch.object(ota_update, "activate") as activate, \
                    mock.patch.object(ota_update, "_observe_activation", return_value=report), \
                    mock.patch.object(ota_update, "_collect_observation_diagnostics") as collect:
                with self.assertRaisesRegex(ValueError, "confirmed_fallback"):
                    deploy.install(client, root / "bundle", root)
                activate.assert_not_called()
                collect.assert_called_once()
                self.assertFalse(collect.call_args.args[1].startup_namespace_exists)
                self.assertIs(collect.call_args.args[3], report)

    def test_invalid_batch_is_rejected_before_device_io(self):
        with mock.patch.object(ota_update, "OtaClient") as client, \
                redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            deploy.main(["--machine-off", "--batch-bytes", "0"])
        client.assert_not_called()


if __name__ == "__main__":
    unittest.main()
