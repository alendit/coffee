"""Focused witnesses for the one-command upload-and-activate flow."""

from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from tools import ota_update


TX = "a" * 64
RELEASE = "b" * 64
ENTRY = {"bytes": 128, "sha256": "c" * 64}
BUNDLE = ({}, "main.bin", ENTRY, RELEASE)


class CombinedUpdateTests(unittest.TestCase):
    def run_cli(self, arguments, output=None):
        output = output or io.StringIO()
        with mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                redirect_stdout(output):
            ota_update.main()
        return output.getvalue()

    def test_http_update_uploads_then_uses_existing_activation_ledger_path(self):
        calls = []

        class Client:
            def status(self, transaction_id):
                calls.append(("status", transaction_id))
                return {"state": "staged"}

            def request(self, method, path, payload):
                calls.append(("activate-request", method, path, payload))
                return {"transaction_id": TX, "state": "queued"}

        def upload(*args, **kwargs):
            calls.append(("upload", args, kwargs))
            return TX

        client = Client()
        output = io.StringIO()
        with tempfile.TemporaryDirectory() as home:
            with mock.patch.object(ota_update.Path, "home", return_value=Path(home)), \
                    mock.patch.object(ota_update, "load_bundle",
                                      return_value=BUNDLE) as load_bundle, \
                    mock.patch.object(ota_update, "read_token",
                                      return_value="d" * 64), \
                    mock.patch.object(ota_update, "OtaClient",
                                      return_value=client), \
                    mock.patch.object(ota_update, "upload",
                                      side_effect=upload) as upload_mock:
                arguments = [
                    "--url", "http://controller", "--token-file", "token.py",
                    "--bundle", "bundle", "--transaction-id", TX, "--update",
                    "--machine-off", "--batch-bytes", "65536",
                ]
                self.run_cli(arguments, output)

                self.assertEqual([call[0] for call in calls], [
                    "upload", "status", "activate-request",
                ])
                self.assertIs(calls[0][1][0], client)
                self.assertEqual(calls[0][1][1:], ("main.bin", ENTRY, RELEASE, TX))
                self.assertEqual(calls[0][2], {
                    "batch_bytes": 65536, "machine_off": True,
                    "include_backend": True,
                })
                self.assertEqual(calls[1], ("status", TX))
                self.assertEqual(calls[2], (
                    "activate-request", "POST", "/v1/ota/activate",
                    {"transaction_id": TX, "machine_off": True}))
                attempt = Path(home) / ".coffee-ota/activation-attempts" / TX
                self.assertTrue(attempt.is_file())
                self.assertIn('"state": "queued"', output.getvalue())

                stderr = io.StringIO()
                with mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                        redirect_stderr(stderr), self.assertRaises(SystemExit):
                    ota_update.main()
                self.assertEqual(upload_mock.call_count, 1)
                self.assertEqual(load_bundle.call_count, 1)
                self.assertIn("query status instead", stderr.getvalue())

    def test_http_dual_slot_update_observes_automatic_install(self):
        client = object()
        upload = mock.Mock(return_value=(
            ENTRY["sha256"], "dual_slot",
            {"backend": "dual_slot", "state": "activating"}))
        activate = mock.Mock(return_value={"state": "queued"})
        arguments = ["--url", "http://controller", "--token-file", "token.py",
                     "--bundle", "bundle", "--transaction-id", TX,
                     "--update", "--machine-off", "--observe-boot"]
        with mock.patch.object(ota_update, "load_bundle", return_value=BUNDLE), \
                mock.patch.object(ota_update, "read_token", return_value="d" * 64), \
                mock.patch.object(ota_update, "OtaClient", return_value=client), \
                mock.patch.object(ota_update, "upload", upload), \
                mock.patch.object(ota_update, "activate", activate), \
                mock.patch.object(ota_update, "_prepare_observation",
                                  return_value=(Path("observation.json"), None)), \
                mock.patch.object(ota_update, "_finish_observation") as observe, \
                mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                redirect_stdout(io.StringIO()):
            ota_update.main()
        activate.assert_not_called()
        self.assertEqual(observe.call_args.args[2], ENTRY["sha256"])
        self.assertTrue(observe.call_args.kwargs["activation_attempted"])
        self.assertTrue(upload.call_args.kwargs["machine_off"])
        self.assertTrue(upload.call_args.kwargs["include_backend"])

    def test_http_confirmed_dual_slot_release_does_not_replay_activation(self):
        upload = mock.Mock(return_value=(
            ENTRY["sha256"], "dual_slot",
            {"backend": "dual_slot", "state": "confirmed"}))
        activate = mock.Mock()
        arguments = ["--url", "http://controller", "--token-file", "token.py",
                     "--bundle", "bundle", "--update", "--machine-off"]
        with mock.patch.object(ota_update, "load_bundle", return_value=BUNDLE), \
                mock.patch.object(ota_update, "read_token", return_value="d" * 64), \
                mock.patch.object(ota_update, "OtaClient"), \
                mock.patch.object(ota_update, "upload", upload), \
                mock.patch.object(ota_update, "activate", activate), \
                mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                redirect_stdout(io.StringIO()):
            ota_update.main()
        activate.assert_not_called()

    def test_http_upload_failure_or_mismatched_receipt_stops_before_activation(self):
        for upload_result, upload_error in ((None, True), ("d" * 64, False)):
            with self.subTest(upload_result=upload_result, error=upload_error):
                activate = mock.Mock()
                stderr = io.StringIO()
                with mock.patch.object(ota_update, "load_bundle",
                                       return_value=BUNDLE), \
                        mock.patch.object(ota_update, "read_token",
                                          return_value="d" * 64), \
                        mock.patch.object(ota_update, "OtaClient"), \
                        mock.patch.object(ota_update, "upload",
                            side_effect=ota_update.OtaCliError("upload uncertain")
                            if upload_error else None,
                            return_value=upload_result), \
                        mock.patch.object(ota_update, "activate", activate), \
                        mock.patch.object(sys, "argv", [
                            "ota_update.py", "--url", "http://controller",
                            "--token-file", "token.py", "--bundle", "bundle",
                            "--transaction-id", TX, "--update", "--machine-off"]), \
                        redirect_stderr(stderr), self.assertRaises(SystemExit):
                    ota_update.main()
                activate.assert_not_called()

    def test_unknown_activation_is_not_resent_and_same_transaction_is_reconcile_only(self):
        with tempfile.TemporaryDirectory() as home:
            attempt = Path(home) / ".coffee-ota/activation-attempts" / TX
            upload = mock.Mock(return_value=TX)
            client_calls = []

            class Client:
                def status(self, transaction_id):
                    return {"transaction_id": transaction_id, "state": "staged"}

                def request(self, method, path, payload):
                    client_calls.append((method, path, payload))
                    raise ota_update.OtaCliError("connection lost after activation send")

            stderr = io.StringIO()
            with mock.patch.object(ota_update.Path, "home", return_value=Path(home)), \
                    mock.patch.object(ota_update, "load_bundle", return_value=BUNDLE), \
                    mock.patch.object(ota_update, "read_token",
                                      return_value="d" * 64), \
                    mock.patch.object(ota_update, "OtaClient",
                                      return_value=Client()), \
                    mock.patch.object(ota_update, "upload", upload):
                arguments = ["--url", "http://controller", "--token-file",
                             "token.py", "--bundle", "bundle",
                             "--transaction-id", TX, "--update", "--machine-off"]
                with mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                        redirect_stderr(stderr), self.assertRaises(SystemExit):
                    ota_update.main()
                self.assertTrue(attempt.is_file())
                self.assertEqual(client_calls, [(
                    "POST", "/v1/ota/activate",
                    {"transaction_id": TX, "machine_off": True})])
                self.assertIn("do not resend", stderr.getvalue())

                stderr = io.StringIO()
                with mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                        redirect_stderr(stderr), self.assertRaises(SystemExit):
                    ota_update.main()
            upload.assert_called_once()
            self.assertIn("query status instead", stderr.getvalue())

    def test_update_requires_machine_off_bundle_and_one_action(self):
        cases = (
            (["--url", "http://controller", "--token-file", "token.py",
              "--bundle", "bundle", "--update"], "--machine-off"),
            (["--url", "http://controller", "--token-file", "token.py",
              "--update", "--machine-off"], "--bundle is required"),
            (["--url", "http://controller", "--token-file", "token.py",
              "--bundle", "bundle", "--update", "--upload", "--machine-off"],
             "not allowed with argument"),
        )
        for arguments, expected in cases:
            with self.subTest(arguments=arguments):
                stderr = io.StringIO()
                with mock.patch.object(sys, "argv", ["ota_update.py", *arguments]), \
                        redirect_stderr(stderr), self.assertRaises(SystemExit) as caught:
                    ota_update.main()
                self.assertEqual(caught.exception.code, 2)
                self.assertIn(expected, stderr.getvalue())

    def test_machine_off_gate_precedes_any_http_bundle_or_upload_work(self):
        load_bundle = mock.Mock(return_value=BUNDLE)
        client_factory = mock.Mock()
        upload = mock.Mock()
        stderr = io.StringIO()
        with mock.patch.object(ota_update, "load_bundle", load_bundle), \
                mock.patch.object(ota_update, "OtaClient", client_factory), \
                mock.patch.object(ota_update, "upload", upload), \
                mock.patch.object(sys, "argv", [
                    "ota_update.py", "--url", "http://controller",
                    "--token-file", "token.py", "--bundle", "bundle",
                    "--update"]), \
                redirect_stderr(stderr), self.assertRaises(SystemExit):
            ota_update.main()
        load_bundle.assert_not_called()
        client_factory.assert_not_called()
        upload.assert_not_called()

    def test_standalone_upload_and_activate_actions_remain_separate(self):
        upload = mock.Mock(return_value=TX)
        activate = mock.Mock(return_value={"state": "queued"})
        common = ["--url", "http://controller", "--token-file", "token.py"]
        with mock.patch.object(ota_update, "load_bundle", return_value=BUNDLE), \
                mock.patch.object(ota_update, "read_token", return_value="d" * 64), \
                mock.patch.object(ota_update, "OtaClient"), \
                mock.patch.object(ota_update, "upload", upload), \
                mock.patch.object(ota_update, "activate", activate), \
                mock.patch.object(sys, "argv", ["ota_update.py", *common,
                    "--bundle", "bundle", "--upload"]), \
                redirect_stdout(io.StringIO()):
            ota_update.main()
        upload.assert_called_once()
        activate.assert_not_called()

        upload.reset_mock()
        with mock.patch.object(ota_update, "read_token", return_value="d" * 64), \
                mock.patch.object(ota_update, "OtaClient"), \
                mock.patch.object(ota_update, "upload", upload), \
                mock.patch.object(ota_update, "activate", activate), \
                mock.patch.object(sys, "argv", ["ota_update.py", *common,
                    "--transaction-id", TX, "--activate", "--machine-off"]), \
                redirect_stdout(io.StringIO()):
            ota_update.main()
        upload.assert_not_called()
        activate.assert_called_once()


if __name__ == "__main__":
    unittest.main()
