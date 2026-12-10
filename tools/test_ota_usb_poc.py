"""Host protocol witnesses for the direct native USB POC receiver."""

from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from tools import ota_usb_poc


RELEASE = "2" * 64
DIGEST = "a" * 64


def poc_status(state="GOOD", generation=1, good_slot=0,
               candidate=None, lookup="present"):
    slots = [
        {"size": 16, "sha256": DIGEST, "release_id": "1" * 64},
        {"size": 0, "sha256": None, "release_id": None},
    ]
    if candidate is not None:
        slots[good_slot ^ 1] = candidate
    return {"lookup": lookup, "state": state, "generation": generation,
            "good_slot": good_slot, "slots": slots,
            "fail_candidate_boot": False}


class FakeSession:
    def __init__(self, port, state, image_size=0, image_digest=DIGEST,
                 image_release=RELEASE, activation_finish=True,
                 bad_ready=False, block_bytes=16384):
        self.port = port
        self.state = state
        self.image_size = image_size
        self.image_digest = image_digest
        self.image_release = image_release
        self.activation_finish = activation_finish
        self.bad_ready = bad_ready
        self.block_bytes = block_bytes
        self.source = b""
        self.events = []
        self.writes = []
        self.sent = 0
        self.awaiting_ack = False
        self.closed = False
        self.finished = False
        self.preupload_status = state

    def open(self):
        return self

    def enter(self):
        pass

    def start_script(self, source):
        self.source = source if isinstance(source, bytes) else source.encode()
        if b'MODE = "status"' in self.source:
            self.events.append(("RESULT", self.state))
        elif b'MODE = "provision"' in self.source:
            self.events.append(("RESULT", self.state))
        elif b'MODE = "activate"' in self.source:
            self.events.append(("ATTEMPT", {"job_id": 88, "state": "queued"}))
        elif b'MODE = "upload"' in self.source:
            self.events.append(("READY", {
                "size": self.image_size,
                "block_bytes": 0 if self.bad_ready else self.block_bytes,
                "target_slot": 1, "generation": self.state["generation"] + 1,
            }))
        else:
            raise AssertionError("unexpected raw control script")

    def write_binary(self, value):
        assert not self.awaiting_ack
        self.writes.append(bytes(value))
        self.sent += len(value)
        self.awaiting_ack = True

    def read_event(self, timeout=90, prefix=None):
        assert prefix == ota_usb_poc.EVENT_PREFIX
        if self.events:
            return self.events.pop(0)
        if self.awaiting_ack:
            self.awaiting_ack = False
            return "ACK", {"received": self.sent}
        if self.sent == self.image_size and self.image_size:
            return "RESULT", {
                "state": "READY", "generation": self.state["generation"] + 2,
                "good_slot": 0, "target_slot": 1, "size": self.image_size,
                "sha256": self.image_digest, "release_id": self.image_release,
                "block_bytes": self.block_bytes,
                "write_total_us": 1000, "sync_us": 200,
                "receive_elapsed_us": 5000,
            }
        raise AssertionError("no fake event available")

    def finish_script(self, timeout=30):
        if not self.activation_finish and b'MODE = "activate"' in self.source:
            raise TimeoutError("application restarted before raw REPL completion")
        self.finished = True

    def close(self):
        self.closed = True


class HostProtocolTests(unittest.TestCase):
    def test_activation_rechecks_the_ready_candidate_on_the_controller(self):
        source = ota_usb_poc._event_source(
            "activate", size=1234, digest=DIGEST, release_id=RELEASE,
            expected_generation=9, candidate_slot=1)
        candidate = {"size": 1234, "sha256": DIGEST, "release_id": RELEASE}
        for field, value in ((None, None), ("generation", 10), ("good_slot", 1),
                             ("state", "GOOD"), ("lookup", "absent"), ("size", 1233),
                             ("sha256", "0" * 64), ("release_id", "1" * 64)):
            with self.subTest(field=field):
                status = poc_status("READY", 9, candidate=dict(candidate))
                if field in candidate:
                    status["slots"][1][field] = value
                elif field is not None:
                    status[field] = value
                activate = mock.Mock(return_value={"accepted": True})
                native = SimpleNamespace(usb_ota_poc_status=lambda: status,
                                         usb_ota_poc_activate=activate)
                output = io.StringIO()
                with mock.patch.dict(sys.modules, coffee_uart=native), redirect_stdout(output):
                    exec(source, {})
                prefix, event, _ = output.getvalue().strip().split(":", 2)
                self.assertEqual(prefix + ":", ota_usb_poc.EVENT_PREFIX.decode())
                if field is None:
                    self.assertEqual(event, "ATTEMPT")
                    activate.assert_called_once_with(True)
                else:
                    self.assertEqual(event, "REJECTED")
                    activate.assert_not_called()

    def test_remote_status_works_with_micropython_print(self):
        emitted = []
        native = SimpleNamespace(usb_ota_poc_status=lambda: {"state": "GOOD"})
        with mock.patch.dict(sys.modules, coffee_uart=native):
            exec(ota_usb_poc._event_source("status"), {"print": emitted.append})
        line, = emitted
        prefix, event, payload = line.split(":", 2)
        self.assertEqual(prefix + ":", ota_usb_poc.EVENT_PREFIX.decode())
        self.assertEqual(event, "RESULT")
        self.assertEqual(json.loads(payload), {"state": "GOOD"})

    def test_provision_binds_bundle_once_to_confirmed_good_slot(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = root / "main.bin"
            image.write_bytes(b"x" * 16)
            entry = {"bytes": 16, "sha256": DIGEST}
            absent = {"lookup": "absent"}
            provisioned = poc_status("GOOD", generation=2)
            provisioned["slots"][0]["release_id"] = RELEASE
            states = [absent, provisioned]
            sessions = []

            def factory(port):
                session = FakeSession(port, states.pop(0))
                sessions.append(session)
                return session

            with mock.patch.object(ota_usb_poc.ota_update, "load_bundle",
                                   return_value=(root, image, entry, RELEASE)):
                result = ota_usb_poc.provision("port", root, machine_off=True,
                    state_dir=root / "state", session_factory=factory)
            self.assertTrue(result["provisioned"])
            self.assertEqual(result["status"]["state"], "GOOD")
            self.assertEqual(len(sessions), 2)  # absent check + one provision
            self.assertIn(b"native.usb_ota_poc_provision(True, SIZE, DIGEST, RELEASE)",
                          sessions[-1].source)

    def test_upload_uses_advertised_8k_blocks_and_returns_receipt(self):
        self._assert_upload_block_size(8192)

    def test_upload_supports_installed_16k_receivers(self):
        self._assert_upload_block_size(16384)

    def _assert_upload_block_size(self, block_bytes):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = root / "main.bin"
            payload = bytes((index % 251 for index in range(2 * block_bytes + 7)))
            image.write_bytes(payload)
            entry = {"bytes": len(payload), "sha256": DIGEST}
            state = poc_status("GOOD", generation=10)
            sessions = []

            def factory(port):
                session = FakeSession(port, state, len(payload), DIGEST, RELEASE,
                                      block_bytes=block_bytes)
                sessions.append(session)
                return session

            with mock.patch.object(ota_usb_poc.ota_update, "load_bundle",
                                   return_value=(root, image, entry, RELEASE)):
                result = ota_usb_poc.upload(
                    "/dev/test", root, machine_off=True,
                    state_dir=root / "state", session_factory=factory)
            upload_session = sessions[-1]
            self.assertEqual(b"".join(upload_session.writes), payload)
            self.assertEqual([len(block) for block in upload_session.writes],
                             [block_bytes, block_bytes, 7])
            self.assertEqual(result["block_bytes"], block_bytes)
            self.assertEqual(result["status"]["target_slot"], 1)
            self.assertEqual(result["status"]["generation"], 12)
            self.assertEqual(result["native_sync_us"], 200)
            self.assertTrue(upload_session.finished)

    def test_upload_requires_machine_off_before_opening_serial(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = root / "main.bin"
            image.write_bytes(b"x")
            entry = {"bytes": 1, "sha256": DIGEST}
            with mock.patch.object(ota_usb_poc.ota_update, "load_bundle",
                                   return_value=(root, image, entry, RELEASE)):
                with self.assertRaisesRegex(ota_usb_poc.PocCliError,
                                            "machine-off"):
                    ota_usb_poc.upload("port", root)

    def test_upload_aborts_before_payload_when_native_ready_receipt_differs(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = root / "main.bin"
            image.write_bytes(b"x")
            entry = {"bytes": 1, "sha256": DIGEST}
            state = poc_status("GOOD", generation=10)
            sessions = []

            def factory(port):
                session = FakeSession(port, state,
                    bad_ready=len(sessions) == 1)
                sessions.append(session)
                return session

            with mock.patch.object(ota_usb_poc.ota_update, "load_bundle",
                                   return_value=(root, image, entry, RELEASE)):
                with self.assertRaisesRegex(ota_usb_poc.PocCliError,
                                            "invalid READY"):
                    ota_usb_poc.upload("port", root, machine_off=True,
                        state_dir=root / "state", session_factory=factory)
            self.assertEqual(len(sessions), 2)  # status then receive control
            self.assertEqual(sessions[-1].writes, [])
            self.assertTrue(sessions[-1].finished)

    def test_update_activates_once_only_after_upload_receipt(self):
        order = []
        upload_result = {"status": {"release_id": RELEASE}}

        def fake_upload(port, bundle, **kwargs):
            order.append(("upload", port, bundle, kwargs))
            return upload_result

        def fake_activate(port, **kwargs):
            order.append(("activate", port, kwargs))
            return {"state": "unknown"}

        with mock.patch.object(ota_usb_poc, "upload", side_effect=fake_upload), \
             mock.patch.object(ota_usb_poc, "activate", side_effect=fake_activate):
            result = ota_usb_poc.update("port", "bundle", machine_off=True,
                                        fail_startup=True, state_dir="state")
        self.assertEqual(result, {"upload": upload_result,
                                  "activation": {"state": "unknown"}})
        self.assertEqual([item[0] for item in order], ["upload", "activate"])
        self.assertEqual(order[1][2]["expected_release_id"], RELEASE)
        self.assertTrue(order[0][3]["machine_off"])

    def test_update_does_not_activate_after_uncertain_upload(self):
        with mock.patch.object(ota_usb_poc, "upload",
                               side_effect=ota_usb_poc.PocCliError("uncertain")), \
             mock.patch.object(ota_usb_poc, "activate") as activate:
            with self.assertRaisesRegex(ota_usb_poc.PocCliError, "uncertain"):
                ota_usb_poc.update("port", "bundle", machine_off=True)
        activate.assert_not_called()

    def test_update_cli_requires_machine_off(self):
        stderr = io.StringIO()
        with redirect_stderr(stderr):
            result = ota_usb_poc.main(["update", "bundle", "--port", "test"])
        self.assertEqual(result, 2)
        self.assertIn("--machine-off is required", stderr.getvalue())

    def test_activation_persists_receipt_and_never_replays_unknown(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            candidate = {"size": 32, "sha256": DIGEST, "release_id": RELEASE}
            state = poc_status("READY", generation=7, candidate=candidate)
            sessions = []

            def factory(port):
                session = FakeSession(port, state, activation_finish=False)
                sessions.append(session)
                return session

            result = ota_usb_poc.activate(
                "test-port", machine_off=True, state_dir=root,
                session_factory=factory)
            self.assertEqual(result["state"], "unknown")
            self.assertEqual(len(sessions), 2)  # status preflight + one attempt
            attempts = list((root / "activation-attempts").glob("*.json"))
            self.assertEqual(len(attempts), 1)
            receipt = json.loads(attempts[0].read_text())
            self.assertEqual(receipt["generation"], 7)
            self.assertEqual(receipt["candidate_slot"], 1)
            with self.assertRaisesRegex(ota_usb_poc.PocCliError,
                                        "already attempted"):
                ota_usb_poc.activate(
                    "test-port", machine_off=True, state_dir=root,
                    session_factory=factory)
            self.assertEqual(len(sessions), 2)

    def test_http_status_reads_poc_receipt_without_touching_serial(self):
        response = json.dumps({"release_id": RELEASE,
                               "firmware_version": "test-build",
                               "usb_ota_poc": poc_status("PENDING", 12)}).encode()

        class FakeResponse:
            def __enter__(self): return self
            def __exit__(self, *_args): pass
            def read(self, length):
                self.read_limit = length
                return response[:length]

        fake_response = FakeResponse()
        with mock.patch.object(ota_usb_poc.ota_update, "read_token",
                               return_value="t" * 64), \
             mock.patch.object(ota_usb_poc, "urlopen",
                               return_value=fake_response) as request:
            result = ota_usb_poc.http_status("http://coffee", "token.py")
        self.assertEqual(result["state"], "PENDING")
        sent = request.call_args.args[0]
        self.assertEqual(sent.full_url, "http://coffee/v1/health")
        self.assertEqual(sent.get_method(), "GET")
        self.assertEqual(sent.get_header("Authorization"), "Bearer " + "t" * 64)
        self.assertEqual(fake_response.read_limit, 16 * 1024 + 1)


if __name__ == "__main__":
    unittest.main()
