"""OTA CLI checks for private tokens, raw bytes, identity, and no activation replay."""

import contextlib
import errno
import hashlib
import io
import json
from pathlib import Path
import socket
import sys
import tempfile
import unittest
from unittest import mock

from tools import ota_update


class FakeClient:
    def __init__(self, image_size, digest, release_id):
        self.calls = []
        self.dual_slot = False
        self.auto_install = False
        self.status_value = {
            "transaction_id": None, "sha256": digest, "release_id": release_id,
            "size": image_size, "received": 0, "state": "idle", "error": None,
        }
        self.failure = None
        self.acknowledgement = None
        self.status_calls = 0
        self.status_sequence = []
        self.status_timeouts = []

    def request(self, method, path, body=None, headers=None):
        self.calls.append((method, path, body, headers or {}))
        if path == "/v1/ota/uploads":
            self.status_value.update(body)
            if self.dual_slot:
                self.status_value.update({
                    "backend": "dual_slot",
                    "transaction_id": body["sha256"],
                    "sha256": body["sha256"],
                    "release_id": body["release_id"],
                    "generation": 7,
                    "slot": 1,
                })
                self.status_value["usb_ota_poc"] = {
                    "lookup": "present", "state": "GOOD", "generation": 7,
                    "good_slot": 0,
                    "slots": [{"size": 10, "sha256": "d" * 64,
                               "release_id": "e" * 64},
                              {"size": 0, "sha256": None, "release_id": None}],
                }
            self.status_value["state"] = "receiving"
            return {"state": "receiving",
                    "transaction_id": self.status_value["transaction_id"],
                    "backend": self.status_value.get("backend", "legacy")}
        if path.endswith("/chunk"):
            self.assert_offset = int(headers["X-OTA-Offset"])
            self.status_value["received"] = self.assert_offset + len(body)
            receipt = {"state": "receiving", "received": self.status_value["received"],
                       "bytes": len(body), "durable": True}
            return self.acknowledgement or receipt
        if path.endswith("/complete"):
            self.status_value["state"] = "staged"
            if self.dual_slot:
                self.status_value["generation"] += 1
                self.status_value["usb_ota_poc"].update({
                    "state": "READY",
                    "generation": self.status_value["generation"],
                    "slots": [self.status_value["usb_ota_poc"]["slots"][0],
                              {"size": self.status_value["size"],
                               "sha256": self.status_value["sha256"],
                               "release_id": self.status_value["release_id"]}],
                })
            return {"state": "activating" if self.auto_install else "queued"}
        if path == "/v1/ota/activate":
            if self.failure:
                raise self.failure
            self.status_value["state"] = "activating"
            if self.dual_slot:
                self.status_value["usb_ota_poc"]["state"] = "PENDING"
                self.status_value["generation"] += 1
                self.status_value["usb_ota_poc"]["generation"] = \
                    self.status_value["generation"]
            return {"state": "activating"}
        raise AssertionError(path)

    def status(self, transaction_id, timeout=None):
        self.status_calls += 1
        self.status_timeouts.append(timeout)
        result = dict(self.status_value)
        if self.status_sequence:
            result["state"] = self.status_sequence.pop(0)
        return result


class OtaUpdateTests(unittest.TestCase):
    def setUp(self):
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        patch = mock.patch.object(Path, "home", return_value=Path(home.name))
        patch.start()
        self.addCleanup(patch.stop)

    def make_bundle(self, root, content=b"signed-app-bytes"):
        release_id = "a" * 64
        image = root / "ota" / "main.bin"
        image.parent.mkdir(parents=True)
        image.write_bytes(b"COFFEE_RELEASE_ID:" + release_id.encode() + content)
        digest = hashlib.sha256(image.read_bytes()).hexdigest()
        ota_manifest = {
            "artifact_schema": "coffee-cores3-ota-v1",
            "release_id": release_id,
            "firmware": {"path": "main.bin", "bytes": image.stat().st_size,
                         "sha256": digest, "max_bytes": 0x990000},
        }
        ota_manifest_path = root / "ota" / "manifest.json"
        ota_manifest_path.write_text(json.dumps(ota_manifest), encoding="utf-8")
        manifest = {"artifact_schema": "coffee-cores3-ota-v1",
                    "release_id": release_id,
                    "ota": {"manifest": "ota/manifest.json",
                            "manifest_sha256": ota_update.sha256(ota_manifest_path)}}
        (root / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        return image, ota_manifest["firmware"], release_id

    def test_token_file_is_private_and_literal_only(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "workspace_secrets.py"
            path.write_text('TOKEN = "' + "c" * 64 + '"\n', encoding="utf-8")
            path.chmod(0o600)
            self.assertEqual(ota_update.read_token(path), "c" * 64)
            path.write_text("TOKEN = __import__('os').getenv('TOKEN')\n",
                            encoding="utf-8")
            with self.assertRaisesRegex(ota_update.OtaCliError, "literal"):
                ota_update.read_token(path)

    def test_bundle_checks_manifest_digest_size_and_release_marker(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, _, release_id = self.make_bundle(root)
            loaded = ota_update.load_bundle(root)
            self.assertEqual(loaded[1], image.resolve())
            self.assertEqual(loaded[3], release_id)
            image.write_bytes(b"tampered")
            with self.assertRaisesRegex(ota_update.OtaCliError, "size or SHA"):
                ota_update.load_bundle(root)

    def test_upload_sends_raw_chunks_and_waits_for_durable_offsets(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, entry, release_id = self.make_bundle(root, b"123456789")
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)
            transaction_id = "b" * 64
            ota_update.upload(client, image, entry, release_id, transaction_id)
            chunk_calls = [call for call in client.calls if call[0] == "PUT"]
            self.assertEqual(len(chunk_calls), 1)
            self.assertEqual(chunk_calls[0][2], image.read_bytes())
            self.assertEqual(chunk_calls[0][3]["X-OTA-Offset"], "0")
            self.assertEqual(client.status_value["state"], "staged")
            self.assertEqual(client.status_calls, 3)

    def test_upload_batches_large_images_without_per_batch_status_requests(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            content = b"z" * (ota_update.HTTP_BATCH_BYTES * 2 + 17)
            image, entry, release_id = self.make_bundle(root, content)
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)

            ota_update.upload(client, image, entry, release_id, "b" * 64)

            chunks = [call for call in client.calls if call[0] == "PUT"]
            final_batch_bytes = entry["bytes"] - ota_update.HTTP_BATCH_BYTES * 2
            self.assertEqual([len(call[2]) for call in chunks],
                             [ota_update.HTTP_BATCH_BYTES,
                              ota_update.HTTP_BATCH_BYTES, final_batch_bytes])
            self.assertEqual([call[3]["X-OTA-Offset"] for call in chunks],
                             ["0", str(ota_update.HTTP_BATCH_BYTES),
                              str(ota_update.HTTP_BATCH_BYTES * 2)])
            self.assertEqual(client.status_calls, 3)

    def test_upload_recovers_lost_ack_without_resending_written_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image, entry, release_id = self.make_bundle(root, b"batch-data")
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)
            original = client.request
            def lost_ack(method, path, body=None, headers=None):
                receipt = original(method, path, body, headers)
                if method == "PUT":
                    raise ota_update.OtaCliError("response lost")
                return receipt
            client.request = lost_ack
            ota_update.upload(client, image, entry, release_id, "d" * 64)
            self.assertEqual(sum(call[0] == "PUT" for call in client.calls), 1)
            self.assertTrue(any(call[1].endswith("/complete") for call in client.calls))

    def test_failed_chunk_gets_five_retries(self):
        for failures in (5, 6):
            with self.subTest(failures=failures), tempfile.TemporaryDirectory() as temporary:
                image, entry, release_id = self.make_bundle(Path(temporary), b"batch-data")
                client = FakeClient(entry["bytes"], entry["sha256"], release_id)
                original = client.request
                attempts = []
                def flaky(method, path, body=None, headers=None):
                    if method == "PUT":
                        attempts.append((headers["X-OTA-Offset"], body))
                        if len(attempts) <= failures:
                            raise ota_update.OtaCliError("broken pipe")
                    return original(method, path, body, headers)
                client.request = flaky
                if failures == 6:
                    with self.assertRaisesRegex(ota_update.OtaCliError, "broken pipe"):
                        ota_update.upload(client, image, entry, release_id, "d" * 64)
                else:
                    ota_update.upload(client, image, entry, release_id, "d" * 64)
                self.assertEqual(len(attempts), 6)
                self.assertTrue(all(offset == "0" and body == image.read_bytes()
                                    for offset, body in attempts))
                self.assertEqual(any(call[1].endswith("/complete") for call in client.calls),
                                 failures == 5)

    def test_failed_chunk_resumes_after_partial_write(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary), b"batch-data")
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)
            original = client.request
            puts = []
            def partial(method, path, body=None, headers=None):
                if method == "PUT":
                    puts.append((headers["X-OTA-Offset"], body))
                    if len(puts) == 1:
                        original(method, path, body[:3], headers)
                        raise ota_update.OtaCliError("body interrupted")
                return original(method, path, body, headers)
            client.request = partial
            ota_update.upload(client, image, entry, release_id, "d" * 64)
            payload = image.read_bytes()
            self.assertEqual(puts, [("0", payload), ("3", payload[3:])])

    def test_smaller_batches_resume_at_durable_offset_without_losing_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary), b"z" * 150000)
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)
            client.status_value.update(transaction_id="b" * 64,
                                       state="receiving", received=17)

            ota_update.upload(client, image, entry, release_id, "b" * 64,
                              batch_bytes=65536)

            chunks = [call for call in client.calls if call[0] == "PUT"]
            self.assertEqual([len(call[2]) for call in chunks],
                             [65536, 65536, entry["bytes"] - 17 - 131072])
            self.assertEqual([int(call[3]["X-OTA-Offset"]) for call in chunks],
                             [17, 65553, 131089])
            self.assertEqual(b"".join(call[2] for call in chunks), image.read_bytes()[17:])
            self.assertFalse(any(call[1] == "/v1/ota/uploads" for call in client.calls))

    def test_invalid_batch_size_is_rejected_before_contacting_controller(self):
        client = FakeClient(1, "d" * 64, "e" * 64)
        for size in (0, -1, True, 1.5, 1048577):
            with self.assertRaises(ota_update.OtaCliError):
                ota_update.upload(client, None, {}, "e" * 64, "b" * 64,
                                  batch_bytes=size)
        self.assertEqual(client.calls, [])
        self.assertEqual(client.status_calls, 0)

    def test_dual_slot_upload_requires_machine_off_and_adopts_sha_identity(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary))
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)
            client.dual_slot = True
            client.status_value.update({
                "backend": "dual_slot", "transaction_id": "d" * 64,
                "sha256": "d" * 64, "release_id": "e" * 64,
                "state": "confirmed", "generation": 5, "slot": 0,
                "usb_ota_poc": {"lookup": "present", "state": "GOOD",
                    "generation": 5, "good_slot": 0,
                    "slots": [{"size": 100, "sha256": "d" * 64,
                               "release_id": "e" * 64},
                              {"size": 0, "sha256": None, "release_id": None}]},
            })
            with self.assertRaisesRegex(ota_update.OtaCliError, "machine-off"):
                ota_update.upload(client, image, entry, release_id, "f" * 64)
            self.assertFalse(any(call[1] == "/v1/ota/uploads"
                                 for call in client.calls))

            transaction_id = ota_update.upload(
                client, image, entry, release_id, "f" * 64, machine_off=True)
            self.assertEqual(transaction_id, entry["sha256"])
            begin = next(call for call in client.calls
                         if call[1] == "/v1/ota/uploads")
            self.assertTrue(begin[2]["machine_off"])
            self.assertEqual(begin[2]["transaction_id"], "f" * 64)
            self.assertTrue(any(call[1].startswith(
                "/v1/ota/uploads/%s/" % entry["sha256"])
                for call in client.calls))

    def test_existing_dual_slot_candidate_is_reconciled_without_reupload(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary))
            candidate = {"size": entry["bytes"], "sha256": entry["sha256"],
                         "release_id": release_id}
            previous = {"size": 100, "sha256": "d" * 64,
                        "release_id": "e" * 64}
            client = FakeClient(entry["bytes"], entry["sha256"], release_id)
            client.dual_slot = True
            client.status_value.update({
                "backend": "dual_slot", "transaction_id": entry["sha256"],
                "sha256": entry["sha256"], "release_id": release_id,
                "size": entry["bytes"], "received": entry["bytes"],
                "state": "staged", "generation": 8, "slot": 1,
                "usb_ota_poc": {"lookup": "present", "state": "READY",
                    "generation": 8, "good_slot": 0,
                    "slots": [previous, candidate]},
            })
            for state, authority in (("staged", "READY"),
                                     ("activating", "PENDING"),
                                     ("confirmed", "GOOD")):
                client.status_value["state"] = state
                client.status_value["usb_ota_poc"].update(
                    state=authority, good_slot=1 if state == "confirmed" else 0)
                transaction_id, backend, receipt = ota_update.upload(
                    client, image, entry, release_id, "f" * 64,
                    machine_off=True, include_backend=True)
                self.assertEqual(transaction_id, entry["sha256"])
                self.assertEqual(backend, "dual_slot")
                self.assertEqual(receipt["state"], state)
            self.assertFalse(any(call[1] == "/v1/ota/uploads" or
                                 call[1].endswith("/chunk") or
                                 call[1].endswith("/complete")
                                 for call in client.calls))

    def test_dual_slot_activation_binds_generation_and_records_host_intent(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        client = FakeClient(candidate["size"], transaction_id,
                            candidate["release_id"])
        client.dual_slot = True
        client.status_value.update({
            "backend": "dual_slot", "transaction_id": transaction_id,
            "sha256": transaction_id, "release_id": candidate["release_id"],
            "size": candidate["size"], "received": candidate["size"],
            "state": "staged", "generation": 8, "slot": 1,
            "usb_ota_poc": {"lookup": "present", "state": "READY",
                "generation": 8, "good_slot": 0,
                "slots": [previous, candidate]},
        })
        with tempfile.TemporaryDirectory() as home, \
                mock.patch.object(Path, "home", return_value=Path(home)):
            receipt = ota_update.activate(client, transaction_id, True)
            self.assertEqual(receipt["state"], "activating")
            intent_path = (Path(home) / ".coffee-ota" / "activation-attempts" /
                           (transaction_id + "-8"))
            intent = json.loads(intent_path.read_text(encoding="utf-8"))
            self.assertEqual(intent["candidate"], candidate)
            self.assertEqual(intent["previous"], previous)
            activation = next(call for call in client.calls
                              if call[1] == "/v1/ota/activate")
            self.assertEqual(activation[2]["expected_generation"], 8)
            self.assertEqual(activation[2]["expected_slot"], 1)
            self.assertEqual(activation[2]["sha256"], transaction_id)
            calls_before = len(client.calls)
            with self.assertRaisesRegex(
                    ota_update.OtaCliError,
                    "already attempted|transaction is not staged"):
                ota_update.activate(client, transaction_id, True)
            self.assertEqual(len(client.calls), calls_before)

    def test_dual_slot_activation_reconciles_good_promotion_and_rollback(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        with tempfile.TemporaryDirectory() as home, \
                mock.patch.object(Path, "home", return_value=Path(home)):
            attempt_dir = Path(home) / ".coffee-ota" / "activation-attempts"
            attempt_dir.mkdir(parents=True)
            intent = {"transaction_id": transaction_id, "generation": 8,
                      "candidate": candidate, "previous": previous}
            (attempt_dir / (transaction_id + "-8")).write_text(
                json.dumps(intent), encoding="utf-8")
            promoted = {"backend": "dual_slot", "usb_ota_poc": {
                "state": "GOOD", "generation": 10, "good_slot": 1,
                "slots": [previous, candidate]}}
            self.assertEqual(ota_update._reconcile_dual_slot_activation(
                promoted, transaction_id)["activation_outcome"], "confirmed")
            restored = {"backend": "dual_slot", "usb_ota_poc": {
                "state": "GOOD", "generation": 10, "good_slot": 0,
                "slots": [previous, candidate]}}
            self.assertEqual(ota_update._reconcile_dual_slot_activation(
                restored, transaction_id)["activation_outcome"], "rolled_back")
            pending = {"backend": "dual_slot", "usb_ota_poc": {
                "state": "PENDING", "generation": 9, "good_slot": 0,
                "slots": [previous, candidate]}}
            self.assertEqual(ota_update._reconcile_dual_slot_activation(
                pending, transaction_id)["activation_outcome"], "unknown")

    def test_partial_upload_resumes_without_begin_and_from_exact_offset(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary))
            client = FakeClient(entry['bytes'], entry['sha256'], release_id)
            client.status_value.update(transaction_id='b' * 64, state='receiving', received=17)
            ota_update.upload(client, image, entry, release_id, 'b' * 64)
            self.assertFalse(any(call[1] == '/v1/ota/uploads' for call in client.calls))
            chunks = [call for call in client.calls if call[0] == 'PUT']
            self.assertEqual(chunks[0][3]['X-OTA-Offset'], '17')
            self.assertEqual(chunks[0][2], image.read_bytes()[17:])

    def test_staged_upload_is_read_only_and_does_not_repeat_completion(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary))
            client = FakeClient(entry['bytes'], entry['sha256'], release_id)
            client.status_value.update(transaction_id='b' * 64, state='staged', received=entry['bytes'])
            ota_update.upload(client, image, entry, release_id, 'b' * 64)
            self.assertEqual(client.calls, [])

    def test_resume_rejects_changed_identity_without_writing(self):
        with tempfile.TemporaryDirectory() as temporary:
            image, entry, release_id = self.make_bundle(Path(temporary))
            client = FakeClient(entry['bytes'], 'd' * 64, release_id)
            client.status_value.update(transaction_id='b' * 64, state='receiving', received=17)
            with self.assertRaisesRegex(ota_update.OtaCliError, 'metadata differs'):
                ota_update.upload(client, image, entry, release_id, 'b' * 64)
            self.assertEqual(client.calls, [])

    def test_wait_for_received_waits_until_begin_is_receiving(self):
        client = FakeClient(10, "d" * 64, "e" * 64)
        client.status_value["state"] = "queued"
        client.status_sequence = ["queued", "receiving"]

        with mock.patch.object(ota_update.time, "sleep"):
            result = ota_update.wait_for_received(client, "f" * 64, 0)

        self.assertEqual(result["state"], "receiving")
        self.assertEqual(client.status_calls, 2)

    def test_wait_deadline_caps_request_and_skips_sleep_after_expiry(self):
        clock = [10.0]
        sleeps = []

        class DeadlineClient:
            def __init__(self):
                self.timeouts = []

            def status(self, _transaction_id, timeout=None):
                self.timeouts.append(timeout)
                clock[0] += timeout
                return {"state": "queued"}

        client = DeadlineClient()

        with mock.patch.object(ota_update.time, "monotonic",
                               side_effect=lambda: clock[0]), \
                mock.patch.object(ota_update.time, "sleep",
                                  side_effect=lambda value: sleeps.append(value)):
            with self.assertRaisesRegex(ota_update.OtaCliError, "timed out"):
                ota_update.wait_for_received(client, "f" * 64, 0,
                                             deadline_seconds=0.25)

        self.assertEqual(client.timeouts, [0.25])
        self.assertEqual(sleeps, [])

    def test_http_request_uses_deadline_timeout_and_rejects_expired_deadline(self):
        client = ota_update.OtaClient("http://controller", "private-token",
                                      timeout=90)
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = b"{}"
        with mock.patch.object(ota_update, "urlopen", return_value=response) as urlopen:
            self.assertEqual(client.request("GET", "/v1/test", timeout=0.4), {})
        self.assertEqual(urlopen.call_args.kwargs["timeout"], 0.4)

        with mock.patch.object(ota_update, "urlopen") as urlopen:
            with self.assertRaisesRegex(ota_update.OtaCliError, "deadline expired"):
                client.request("GET", "/v1/test", timeout=0)
        urlopen.assert_not_called()

    def test_status_wait_forwards_remaining_budget_to_actual_urlopen(self):
        client = ota_update.OtaClient("http://controller", "private-token",
                                      timeout=90)
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = \
            b'{"state":"receiving","received":1}'
        with mock.patch.object(ota_update.time, "monotonic", return_value=5.0), \
                mock.patch.object(ota_update, "urlopen", return_value=response) as urlopen:
            result = ota_update.wait_for_received(
                client, "f" * 64, 1, deadline_seconds=0.25)

        self.assertEqual(result["state"], "receiving")
        self.assertEqual(urlopen.call_args.kwargs["timeout"], 0.25)

    def test_http_and_nested_network_errors_are_detailed_without_payload_leaks(self):
        client = ota_update.OtaClient("http://controller", "private-token")
        cases = [
            (ota_update.URLError(TimeoutError("PRIVATE-DIAGNOSTIC")),
             "network_timeout", "network request timed out"),
            (ota_update.URLError(ConnectionRefusedError(
                errno.ECONNREFUSED, "PRIVATE-DIAGNOSTIC")),
             "connection_refused", "connection refused"),
            (ota_update.URLError(ConnectionResetError(
                errno.ECONNRESET, "PRIVATE-DIAGNOSTIC")),
             "connection_reset", "connection reset"),
            (ota_update.URLError(socket.gaierror(
                socket.EAI_NONAME, "PRIVATE-DIAGNOSTIC")),
             "dns_resolution_failed", "DNS resolution failed"),
        ]
        for failure, kind, message in cases:
            with self.subTest(kind=kind), \
                    mock.patch.object(ota_update, "urlopen", side_effect=failure):
                with self.assertRaises(ota_update.OtaCliError) as raised:
                    client.request("GET", "/v1/test")
                self.assertEqual(raised.exception.kind, kind)
                self.assertIn(message, str(raised.exception))
                if kind == "connection_refused":
                    self.assertIn("errno %d" % errno.ECONNREFUSED,
                                  str(raised.exception))
                self.assertNotIn("PRIVATE-DIAGNOSTIC", str(raised.exception))
                self.assertNotIn("private-token", str(raised.exception))

        rejection = ota_update.HTTPError(
            "http://controller", 503, "rejected", {},
            io.BytesIO(b"PRIVATE-DIAGNOSTIC private-token"))
        with mock.patch.object(ota_update, "urlopen", side_effect=rejection):
            with self.assertRaises(ota_update.OtaHttpError) as raised:
                client.request("GET", "/v1/test")
        self.assertEqual(raised.exception.status, 503)
        self.assertEqual(raised.exception.kind, "http_rejection")
        self.assertIn("HTTP 503", str(raised.exception))
        self.assertNotIn("PRIVATE-DIAGNOSTIC", str(raised.exception))
        self.assertNotIn("private-token", str(raised.exception))

        invalid_json = mock.MagicMock()
        invalid_json.__enter__.return_value.read.return_value = \
            b"PRIVATE-DIAGNOSTIC private-token"
        with mock.patch.object(ota_update, "urlopen", return_value=invalid_json):
            with self.assertRaises(ota_update.OtaCliError) as raised:
                client.request("GET", "/v1/test")
        self.assertEqual(raised.exception.kind, "invalid_json")
        self.assertNotIn("PRIVATE-DIAGNOSTIC", str(raised.exception))
        self.assertNotIn("private-token", str(raised.exception))

    def test_client_accepts_large_health_response_and_bounds_oversized_json(self):
        client = ota_update.OtaClient("http://controller", "private-token")
        health = {"runtime_id": "new-boot", "details": "x" * 9000}
        for payload, expected_kind in (
                (json.dumps(health).encode(), None),
                (b"x" * 65537, "response_too_large")):
            response = mock.MagicMock()
            response.__enter__.return_value.read.side_effect = \
                io.BytesIO(payload).read
            with mock.patch.object(ota_update, "urlopen", return_value=response):
                if expected_kind is None:
                    self.assertEqual(client.request("GET", "/v1/health"), health)
                else:
                    with self.assertRaises(ota_update.OtaCliError) as raised:
                        client.request("GET", "/v1/health")
                    self.assertEqual(raised.exception.kind, expected_kind)

    def test_observation_classifies_exact_candidate_fallback_and_legacy(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        intent = {"transaction_id": transaction_id, "generation": 117,
                  "candidate_slot": 1, "candidate": candidate,
                  "good_slot": 0, "previous": previous}

        def status(good_slot, current):
            return {"backend": "dual_slot", "usb_ota_poc": {
                "lookup": "present", "state": "GOOD", "generation": 120,
                "good_slot": good_slot,
                "slots": [previous, candidate] if good_slot == 1 else
                         [previous, candidate],
            }}

        candidate_status = status(1, candidate)
        self.assertEqual(ota_update._observation_result(
            candidate_status, transaction_id, intent)[0], "confirmed_candidate")
        wrong_slot_intent = dict(intent, candidate_slot=0, good_slot=1)
        self.assertEqual(ota_update._observation_result(
            candidate_status, transaction_id, wrong_slot_intent)[0], "inconclusive")
        fallback_status = status(0, previous)
        self.assertEqual(ota_update._observation_result(
            fallback_status, transaction_id, intent)[0], "confirmed_fallback")

        changed = dict(candidate)
        changed["sha256"] = "a" * 64
        mismatch = {"backend": "dual_slot", "usb_ota_poc": {
            "lookup": "present", "state": "GOOD", "generation": 120,
            "good_slot": 1, "slots": [previous, changed]}}
        self.assertEqual(ota_update._observation_result(
            mismatch, transaction_id, intent)[0], "inconclusive")
        old_firmware = {"backend": "dual_slot", "state": "confirmed"}
        result, reason, _ = ota_update._observation_result(
            old_firmware, transaction_id, intent)
        self.assertEqual(result, "inconclusive")
        self.assertIn("does not expose", reason)

    def test_existing_observation_report_path_is_not_overwritten(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "observation.json"
            path.write_text("preserve existing report", encoding="utf-8")
            with self.assertRaisesRegex(ota_update.OtaCliError,
                                        "report path already exists"):
                ota_update._new_observation_report_path(path, "c" * 64)
            self.assertEqual(path.read_text(encoding="utf-8"),
                             "preserve existing report")

    def test_prior_intent_observation_never_replays_activation(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        intent = {"transaction_id": transaction_id, "generation": 117,
                  "candidate_slot": 1, "candidate": candidate,
                  "good_slot": 0, "previous": previous}
        confirmed = {"backend": "dual_slot", "usb_ota_poc": {
            "lookup": "present", "state": "GOOD", "generation": 120,
            "good_slot": 1, "slots": [previous, candidate]}}

        class ObserveClient:
            def __init__(self):
                self.status_calls = 0
                self.requests = []
                self.status_timeouts = []

            def status(self, requested, timeout=None):
                self.asserted_id = requested
                self.status_calls += 1
                self.status_timeouts.append(timeout)
                return confirmed

            def request(self, method, path, body=None, headers=None):
                self.requests.append((method, path, body))
                raise AssertionError("observer must not activate")

        with tempfile.TemporaryDirectory() as home:
            attempt = Path(home) / ".coffee-ota" / "activation-attempts" / \
                (transaction_id + "-117")
            attempt.parent.mkdir(parents=True)
            attempt.write_text(json.dumps(intent), encoding="utf-8")
            report_path = Path(home) / "observation.json"
            client = ObserveClient()
            args = ["--url", "http://controller", "--token-file", "unused",
                    "--status", "--transaction-id", transaction_id,
                    "--observe-boot", "--observation-timeout", "2",
                    "--observation-report", str(report_path)]
            with mock.patch.object(Path, "home", return_value=Path(home)), \
                    mock.patch.object(ota_update, "read_token", return_value="t" * 64), \
                    mock.patch.object(ota_update, "OtaClient", return_value=client), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                result = ota_update.main(args)
            saved = json.loads(report_path.read_text(encoding="utf-8"))
            summary = json.loads(output.getvalue())
            report_mode = report_path.stat().st_mode & 0o777

        self.assertEqual(result, 0)
        self.assertEqual(client.status_calls, 2)
        self.assertEqual(client.requests, [])
        self.assertTrue(all(0 < timeout <= 1.5
                            for timeout in client.status_timeouts))
        self.assertEqual(saved["result"], "confirmed_candidate")
        self.assertFalse(saved["activation_replayed"])
        self.assertEqual(saved["activation_intent"]["candidate"], candidate)
        self.assertEqual(saved["observation_scope"],
                         "host observation window; HTTP probes cap at 1.5s or remaining time; device watchdog unchanged")
        self.assertEqual(saved["observation_probe_timeout_seconds"], 1.5)
        self.assertFalse(saved["device_watchdog_modified"])
        self.assertEqual(report_mode, 0o600)
        self.assertEqual(summary["observation_result"], "confirmed_candidate")

    def test_unknown_activation_arms_passive_capture_before_one_request(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        intent = {"transaction_id": transaction_id, "generation": 117,
                  "candidate_slot": 1, "candidate": candidate,
                  "good_slot": 0, "previous": previous}
        confirmed = {"backend": "dual_slot", "usb_ota_poc": {
            "lookup": "present", "state": "GOOD", "generation": 120,
            "good_slot": 1, "slots": [previous, candidate]}}
        events = []

        class ObserveClient:
            def __init__(self):
                self.status_calls = 0
                self.requests = []

            def status(self, _requested, timeout=None):
                self.status_calls += 1
                return {"backend": "dual_slot", "state": "staged"} \
                    if self.status_calls == 1 else confirmed

            def request(self, method, path, body=None, headers=None):
                self.requests.append((method, path, body))
                raise AssertionError("activation was already attempted")

        class FakeCapture:
            def __init__(self):
                self.background_reading = False

            def start_background(self):
                self.background_reading = True
                events.append("capture_armed")

            def stop_background(self):
                self.background_reading = False

            def poll(self):
                pass

            def snapshot(self):
                return {"enabled": True, "outcome": "no_output",
                        "bytes_received": 0}

            def close(self):
                self.background_reading = False

        def unknown_activation(_client, requested, _machine_off):
            events.append("activation_sent")
            attempt = ota_update._activation_attempt_path(requested, 117)
            attempt.parent.mkdir(parents=True, exist_ok=True)
            attempt.write_text(json.dumps(intent), encoding="utf-8")
            raise ota_update.OtaCliError(
                "activation outcome is unknown; query status and do not resend")

        with tempfile.TemporaryDirectory() as home:
            report_path = Path(home) / "observation.json"
            client = ObserveClient()
            args = ["--url", "http://controller", "--token-file", "unused",
                    "--activate", "--transaction-id", transaction_id,
                    "--machine-off", "--observe-boot", "--capture-port",
                    "/dev/console", "--observation-timeout", "2",
                    "--observation-report", str(report_path)]
            with mock.patch.object(Path, "home", return_value=Path(home)), \
                    mock.patch.object(ota_update, "read_token", return_value="t" * 64), \
                    mock.patch.object(ota_update, "OtaClient", return_value=client), \
                    mock.patch.object(ota_update, "_start_passive_capture",
                                      side_effect=lambda *_: (events.append("capture_opened")
                                                             or FakeCapture())), \
                    mock.patch.object(ota_update, "activate",
                                      side_effect=unknown_activation), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                result = ota_update.main(args)
            saved = json.loads(report_path.read_text(encoding="utf-8"))
            summary = json.loads(output.getvalue())

        self.assertEqual(result, 0)
        self.assertEqual(events[:3], ["capture_opened", "capture_armed",
                                      "activation_sent"])
        self.assertEqual(client.requests, [])
        self.assertEqual(saved["result"], "confirmed_candidate")
        self.assertEqual(saved["activation_request_outcome"], "unknown")
        self.assertFalse(saved["activation_replayed"])
        self.assertEqual(summary["serial_capture"]["outcome"], "no_output")

    def test_observer_exception_preserves_intent_and_outcome_report(self):
        transaction_id = "c" * 64
        candidate = {"size": 1234, "sha256": transaction_id,
                     "release_id": "e" * 64}
        previous = {"size": 1000, "sha256": "d" * 64,
                    "release_id": "f" * 64}
        intent = {"transaction_id": transaction_id, "generation": 117,
                  "candidate_slot": 1, "candidate": candidate,
                  "good_slot": 0, "previous": previous}

        class ObserveClient:
            def status(self, *_args, **_kwargs):
                raise AssertionError("capture failure should precede HTTP polling")

            def request(self, *_args, **_kwargs):
                raise AssertionError("status observation must not activate")

        class FailingCapture:
            background_reading = False

            def start_background(self):
                pass

            def poll(self):
                raise RuntimeError("injected capture failure")

            def close(self):
                pass

            def snapshot(self):
                return {"enabled": True, "outcome": "read_error",
                        "bytes_received": 0}

        with tempfile.TemporaryDirectory() as home:
            attempt = Path(home) / ".coffee-ota" / "activation-attempts" / \
                (transaction_id + "-117")
            attempt.parent.mkdir(parents=True)
            attempt.write_text(json.dumps(intent), encoding="utf-8")
            report_path = Path(home) / "observation.json"
            args = ["--url", "http://controller", "--token-file", "unused",
                    "--status", "--transaction-id", transaction_id,
                    "--observe-boot", "--observation-timeout", "2",
                    "--observation-report", str(report_path),
                    "--capture-port", "/dev/console"]
            with mock.patch.object(Path, "home", return_value=Path(home)), \
                    mock.patch.object(ota_update, "read_token", return_value="t" * 64), \
                    mock.patch.object(ota_update, "OtaClient",
                                      return_value=ObserveClient()), \
                    mock.patch.object(ota_update, "_start_passive_capture",
                                      return_value=FailingCapture()), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                result = ota_update.main(args)
            saved = json.loads(report_path.read_text(encoding="utf-8"))
            summary = json.loads(output.getvalue())
            report_mode = report_path.stat().st_mode & 0o777

        self.assertEqual(result, 2)
        self.assertEqual(saved["activation_intent"], intent)
        self.assertEqual(saved["activation_request_outcome"],
                         "reconciling_prior_intent")
        self.assertEqual(saved["observation_error_type"], "RuntimeError")
        self.assertFalse(saved["activation_replayed"])
        self.assertEqual(summary["observation_result"], "inconclusive")
        self.assertEqual(report_mode, 0o600)

    def test_post_settlement_diagnostics_use_separate_budget_and_nvs_opt_in(self):
        from types import SimpleNamespace
        from tools import panic_record, startup_diagnostics, workspace_client

        class FakeWorkspace:
            instances = []

            def __init__(self, config, timeout, execution_timeout):
                self.config = config
                self.connection = SimpleNamespace(timeout=timeout)
                self.execution_timeout = execution_timeout
                self.executions = []
                type(self).instances.append(self)

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

            def execute(self, code, context_id="default", on_request_id=None):
                self.executions.append((code, self.connection.timeout,
                                        self.execution_timeout))
                return {"status": "ok"}

        namespace_flags = []

        def read_startup(_client, namespace_exists=False):
            namespace_flags.append(namespace_exists)
            return {"status": "unsupported",
                    "reason": "namespace_existence_unknown"}

        def read_panic(bounded, on_chunk=None):
            for offset in range(0, 256, 32):
                bounded.execute("read bounded RTC chunk")
                on_chunk(offset, 32)
            return bytes(1024)

        with tempfile.TemporaryDirectory() as temporary:
            report_path = Path(temporary) / "diagnostics.json"
            report = {"result": "confirmed_candidate"}
            args = SimpleNamespace(diagnostic_timeout=2.0,
                                   startup_namespace_exists=False)
            with mock.patch.object(workspace_client, "WorkspaceClient",
                                   FakeWorkspace), \
                    mock.patch.object(startup_diagnostics,
                                      "read_startup_diagnostics",
                                      side_effect=read_startup), \
                    mock.patch.object(panic_record,
                                      "read_region_via_workspace",
                                      side_effect=read_panic), \
                    mock.patch.object(panic_record, "decode_region",
                                      return_value={"region_bytes": 1024}):
                diagnostics = ota_update._collect_observation_diagnostics(
                    SimpleNamespace(base="http://controller", token="private-token"),
                    args, report_path, report)
            saved = json.loads(report_path.read_text(encoding="utf-8"))
            report_mode = report_path.stat().st_mode & 0o777

        self.assertEqual(namespace_flags, [False])
        self.assertEqual(diagnostics["status"], "missing")
        self.assertEqual(diagnostics["native_evidence_status"], "missing")
        self.assertIn("no valid startup NVS record", diagnostics["reason"])
        self.assertEqual(diagnostics["startup_records"]["status"], "unsupported")
        self.assertEqual(diagnostics["panic_record"]["region"]["region_bytes"],
                         1024)
        self.assertEqual(diagnostics["collection_budget_seconds"], 2.0)
        self.assertEqual(len(FakeWorkspace.instances[0].executions), 8)
        self.assertTrue(all(timeout <= 1.0 and execution <= 2.0
                            for _, timeout, execution
                            in FakeWorkspace.instances[0].executions))
        self.assertEqual(report_mode, 0o600)
        self.assertNotIn("private-token", json.dumps(saved))

    def test_empty_attested_startup_and_rtc_records_are_reported_missing(self):
        from types import SimpleNamespace
        from tools import panic_record, startup_diagnostics, workspace_client

        class FakeWorkspace:
            def __init__(self, _config, timeout, execution_timeout):
                self.timeout = timeout
                self.execution_timeout = execution_timeout

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

        with tempfile.TemporaryDirectory() as temporary:
            report_path = Path(temporary) / "report.json"
            report = {
                "result": "confirmed_fallback",
                "activation_intent": {
                    "generation": 117,
                    "candidate_slot": 1,
                    "candidate": {
                        "size": 1234, "sha256": "c" * 64,
                        "release_id": "e" * 64,
                    },
                },
            }
            with mock.patch.object(workspace_client, "WorkspaceClient",
                                   FakeWorkspace), \
                    mock.patch.object(startup_diagnostics,
                                      "read_startup_diagnostics",
                                      return_value={"status": "ok", "records": {
                                          "current": {"status": "missing"},
                                          "prior": {"status": "missing"},
                                      }}), \
                    mock.patch.object(panic_record,
                                      "read_region_via_workspace",
                                      return_value=bytes(1024)):
                diagnostics = ota_update._collect_observation_diagnostics(
                    SimpleNamespace(base="http://controller", token="secret"),
                    SimpleNamespace(diagnostic_timeout=2.0,
                                    startup_namespace_exists=True),
                    report_path, report)
            saved = json.loads(report_path.read_text(encoding="utf-8"))

        self.assertEqual(diagnostics["status"], "missing")
        self.assertEqual(diagnostics["native_evidence_status"], "missing")
        self.assertIn("no valid startup NVS record", diagnostics["reason"])
        self.assertEqual(diagnostics["candidate_evidence"]["status"],
                         "unavailable")
        self.assertIn("matching startup record or retained timeout",
                      diagnostics["candidate_evidence"]["reason"])
        self.assertEqual(saved["result"], "confirmed_fallback")

    def test_unknown_diagnostic_execution_is_not_replayed(self):
        from types import SimpleNamespace
        from tools import panic_record, startup_diagnostics, workspace_client

        class FakeWorkspace:
            calls = 0
            reconciliations = 0
            instances = []

            def __init__(self, _config, timeout, execution_timeout):
                self.connection = SimpleNamespace(timeout=timeout)
                self.execution_timeout = execution_timeout
                type(self).instances.append(self)

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

            def execute(self, *_args, on_request_id=None, **_kwargs):
                type(self).calls += 1
                request_id = "diagnostics:1"
                if on_request_id is not None:
                    on_request_id(request_id)
                error = ota_update.OtaCliError(
                    "workspace execution outcome is unknown",
                    kind="unknown_outcome")
                error.request_id = request_id
                raise error

            def reconcile(self, request_id):
                type(self).reconciliations += 1
                self.reconciled_request_id = request_id
                return {"status": "unknown"}

        with tempfile.TemporaryDirectory() as temporary:
            report = {"result": "confirmed_fallback"}
            with mock.patch.object(workspace_client, "WorkspaceClient",
                                   FakeWorkspace), \
                    mock.patch.object(startup_diagnostics,
                                      "read_startup_diagnostics",
                                      return_value={"status": "unsupported"}), \
                    mock.patch.object(panic_record,
                                      "read_region_via_workspace",
                                      side_effect=lambda bounded, **_kwargs:
                                      bounded.execute("one snapshot chunk")):
                diagnostics = ota_update._collect_observation_diagnostics(
                    SimpleNamespace(base="http://controller", token="private-token"),
                    SimpleNamespace(diagnostic_timeout=2.0,
                                    startup_namespace_exists=False),
                    Path(temporary) / "diagnostics.json", report)

        self.assertEqual(FakeWorkspace.calls, 1)
        self.assertEqual(FakeWorkspace.reconciliations, 1)
        self.assertEqual(FakeWorkspace.instances[0].reconciled_request_id,
                         "diagnostics:1")
        self.assertEqual(diagnostics["status"], "error")
        self.assertEqual(diagnostics["error"],
                         {"type": "OtaCliError", "code": "unknown_outcome"})

    def test_diagnostic_join_requires_candidate_and_trial_generation_identity(self):
        transaction_id = "c" * 64
        release_id = "e" * 64
        intent = {"generation": 117, "candidate_slot": 1,
                  "candidate": {"size": 1234, "sha256": transaction_id,
                                "release_id": release_id}}
        diagnostics = {
            "startup_records": {"status": "ok", "records": {
                "current": {"status": "missing"},
                "prior": {"status": "ok", "record": {
                    "release_id": release_id, "trial_active": 1,
                    "poc_trial_generation": 118, "poc_candidate_slot": 1,
                    "stage": "controller_boot_compile_enter",
                    "status": "in_progress", "startup_elapsed_ms": 4200,
                }},
            }},
            "panic_record": {"status": "ok", "region": {"records": [{
                "boot_timeout": True, "transaction_id": transaction_id,
                "release_id": release_id, "extension": {"boot_timeout": {
                    "poc_trial_generation": 118, "candidate_slot": 1,
                    "elapsed_ms": 150120, "deadline_ms": 150000,
                }},
            }]}},
        }

        joined = ota_update._join_candidate_diagnostics(
            {"activation_intent": intent}, diagnostics)
        self.assertEqual(joined["status"], "joined")
        self.assertEqual(joined["startup_record"]["key"], "prior")
        self.assertEqual(joined["startup_record"]["stage"],
                         "controller_boot_compile_enter")
        self.assertEqual(joined["retained_timeout"]["elapsed_ms"], 150120)

        mismatched = json.loads(json.dumps(diagnostics))
        mismatched["panic_record"]["region"]["records"][0]["extension"][
            "boot_timeout"]["poc_trial_generation"] = 119
        mismatch = ota_update._join_candidate_diagnostics(
            {"activation_intent": intent}, mismatched)
        self.assertEqual(mismatch["status"], "partial")
        self.assertIsNone(mismatch["retained_timeout"])

    def test_post_settlement_collection_keeps_separate_budget_and_nvs_opt_in(self):
        from types import SimpleNamespace
        from tools import panic_record, startup_diagnostics, workspace_client

        class FakeWorkspace:
            instances = []

            def __init__(self, config, timeout, execution_timeout):
                self.config = config
                self.connection = SimpleNamespace(timeout=timeout)
                self.execution_timeout = execution_timeout
                self.executions = []
                type(self).instances.append(self)

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

            def execute(self, code, context_id="default", on_request_id=None):
                self.executions.append((code, self.connection.timeout,
                                        self.execution_timeout))
                return {"status": "ok"}

        namespace_flags = []

        def read_startup(_client, namespace_exists=False):
            namespace_flags.append(namespace_exists)
            return {"status": "unsupported",
                    "reason": "namespace_existence_unknown"}

        def read_panic(client, on_chunk=None):
            for offset in range(0, 256, 32):
                client.execute("read bounded RTC chunk")
                on_chunk(offset, 32)
            return bytes(1024)

        with tempfile.TemporaryDirectory() as temporary:
            report_path = Path(temporary) / "report.json"
            report = {"result": "confirmed_candidate"}
            args = SimpleNamespace(diagnostic_timeout=2.0,
                                   startup_namespace_exists=False)
            with mock.patch.object(workspace_client, "WorkspaceClient",
                                   FakeWorkspace), \
                    mock.patch.object(startup_diagnostics,
                                      "read_startup_diagnostics",
                                      side_effect=read_startup), \
                    mock.patch.object(panic_record,
                                      "read_region_via_workspace",
                                      side_effect=read_panic), \
                    mock.patch.object(panic_record, "decode_region",
                                      return_value={"region_bytes": 1024}):
                diagnostics = ota_update._collect_observation_diagnostics(
                    ota_update.OtaClient("http://controller", "private-token"),
                    args, report_path, report)
            saved = json.loads(report_path.read_text(encoding="utf-8"))
            report_mode = report_path.stat().st_mode & 0o777

        self.assertEqual(namespace_flags, [False])
        self.assertEqual(diagnostics["status"], "missing")
        self.assertEqual(diagnostics["native_evidence_status"], "missing")
        self.assertIn("no valid startup NVS record", diagnostics["reason"])
        self.assertEqual(diagnostics["startup_records"]["status"], "unsupported")
        self.assertEqual(diagnostics["panic_record"]["region"]["region_bytes"],
                         1024)
        self.assertEqual(diagnostics["collection_budget_seconds"], 2.0)
        self.assertEqual(len(FakeWorkspace.instances[0].executions), 8)
        self.assertTrue(all(timeout <= 1.0 and execution <= 2.0
                            for _, timeout, execution
                            in FakeWorkspace.instances[0].executions))
        self.assertEqual(report_mode, 0o600)
        self.assertNotIn("private-token", json.dumps(saved))

    def test_unknown_diagnostic_execution_is_recorded_without_replay(self):
        from types import SimpleNamespace
        from tools import panic_record, startup_diagnostics, workspace_client

        class FakeWorkspace:
            calls = 0

            def __init__(self, config, timeout, execution_timeout):
                self.connection = SimpleNamespace(timeout=timeout)
                self.execution_timeout = execution_timeout

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

            def execute(self, *_args, **_kwargs):
                type(self).calls += 1
                raise ota_update.OtaCliError(
                    "workspace execution outcome is unknown",
                    kind="unknown_outcome")

        def read_panic(client, **_kwargs):
            client.execute("one read-only snapshot chunk")

        with tempfile.TemporaryDirectory() as temporary:
            report_path = Path(temporary) / "report.json"
            report = {"result": "confirmed_fallback"}
            args = SimpleNamespace(diagnostic_timeout=2.0,
                                   startup_namespace_exists=False)
            with mock.patch.object(workspace_client, "WorkspaceClient",
                                   FakeWorkspace), \
                    mock.patch.object(startup_diagnostics,
                                      "read_startup_diagnostics",
                                      return_value={"status": "unsupported"}), \
                    mock.patch.object(panic_record,
                                      "read_region_via_workspace",
                                      side_effect=read_panic):
                diagnostics = ota_update._collect_observation_diagnostics(
                    ota_update.OtaClient("http://controller", "private-token"),
                    args, report_path, report)

        self.assertEqual(FakeWorkspace.calls, 1)
        self.assertEqual(diagnostics["status"], "error")
        self.assertEqual(diagnostics["error"],
                         {"type": "OtaCliError", "code": "unknown_outcome"})

    def test_native_image_change_with_same_source_release_id_is_uploaded(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            old_image, old_entry, old_release_id = self.make_bundle(
                root / "old", b"native-implementation-before")
            new_image, new_entry, new_release_id = self.make_bundle(
                root / "new", b"native-implementation-after")
            self.assertEqual(old_release_id, new_release_id)
            self.assertNotEqual(old_entry["sha256"], new_entry["sha256"])
            self.assertNotEqual(old_image.read_bytes(), new_image.read_bytes())

            client = FakeClient(new_entry["bytes"], new_entry["sha256"],
                                new_release_id)
            ota_update.upload(client, new_image, new_entry,
                              new_release_id, "c" * 64)
            begin = next(call for call in client.calls
                         if call[0] == "POST" and call[1] == "/v1/ota/uploads")
            self.assertEqual(begin[2]["release_id"], old_release_id)
            self.assertEqual(begin[2]["sha256"], new_entry["sha256"])
            self.assertEqual(
                [call[2] for call in client.calls if call[0] == "PUT"],
                [new_image.read_bytes()])

    def test_unknown_activation_is_recorded_and_never_sent_again(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            client = FakeClient(10, "d" * 64, "e" * 64)
            client.status_value.update({"transaction_id": "f" * 64,
                                        "state": "staged"})
            client.failure = ota_update.OtaCliError(
                "controller request outcome is unknown: connection refused (errno 61)",
                kind="connection_refused")
            with mock.patch.object(Path, "home", return_value=home):
                with self.assertRaisesRegex(ota_update.OtaCliError,
                                            "do not resend") as raised:
                    ota_update.activate(client, "f" * 64, True)
                self.assertEqual(raised.exception.kind, "connection_refused")
                self.assertIn("connection refused", str(raised.exception))
                before = len(client.calls)
                with self.assertRaisesRegex(ota_update.OtaCliError, "already attempted"):
                    ota_update.activate(client, "f" * 64, True)
            self.assertEqual(len(client.calls), before)
            self.assertEqual(sum(call[1] == "/v1/ota/activate" for call in client.calls), 1)

    def test_activation_requires_machine_off_confirmation(self):
        client = FakeClient(10, "d" * 64, "e" * 64)
        client.status_value.update({"transaction_id": "f" * 64, "state": "staged"})
        with self.assertRaisesRegex(ota_update.OtaCliError, "machine-off"):
            ota_update.activate(client, "f" * 64, False)
        self.assertFalse(any(call[1] == "/v1/ota/activate" for call in client.calls))


if __name__ == "__main__":
    unittest.main()
