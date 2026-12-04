"""Typed HTTP transport witnesses for host workspace execution receipts."""
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import tempfile
import threading
import unittest
import socket
from urllib.parse import urlsplit

from tools.workspace_client import WorkspaceClient
from tools.workspace_connection import (WorkspaceConnection, WorkspaceConnectionError,
                                        ControllerResponseError, load_private_token)


class ControllerStub(BaseHTTPRequestHandler):
    mode = "complete"
    busy_job_reads = 0
    posts = []
    jobs = {}
    runtime = "runtime-host-test"

    def log_message(self, _format, *_args):
        return

    def _write(self, status, value):
        body = json.dumps(value).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _auth(self):
        return self.headers.get("Authorization") == "Bearer test-token"

    def do_GET(self):
        if not self._auth():
            return self._write(401, {"error": {"code": "unauthorized"}})
        path = urlsplit(self.path)
        if path.path == "/v1/large":
            return self._write(200, {"trace": "x" * (3 * 16384)})
        if path.path == "/v1/large-error":
            return self._write(503, {"error": {"code": "busy",
                                              "message": "x" * (3 * 16384)}})
        if path.path == "/v1/discovery":
            return self._write(200, {
                "workspace_id": "controller", "runtime_id": self.runtime,
                "language": {"name": "Python"},
                "capabilities": ["eval", "request-journal"],
                "limits": {"code_bytes": 4096},
                "code_mode": {"protocol": "coffee-workspace-code-v1"}})
        if path.path.startswith("/v1/workspace/jobs/"):
            if self.busy_job_reads:
                self.__class__.busy_job_reads -= 1
                return self._write(503, {"error": {"code": "busy",
                    "message": "workspace job lookup is busy"}})
            job_id = int(path.path.rsplit("/", 1)[1])
            return self._write(200, self.jobs[job_id])
        if path.path.startswith("/v1/workspace/results/"):
            return self._write(200, {"status": "ok", "handle": "h-test",
                                     "value": "42", "truncated": False})
        if path.path.startswith("/v1/workspace/requests/"):
            request_id = path.path.rsplit("/", 1)[1]
            return self._write(200, {"status": "recorded", "request_id": request_id,
                                     "job": self.jobs[1]})
        return self._write(404, {"error": {"code": "not_found"}})

    def do_POST(self):
        if not self._auth():
            return self._write(401, {"error": {"code": "unauthorized"}})
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.__class__.posts.append(body)
        job = {"job_id": 1, "request_id": body["request_id"],
               "context_id": body["context_id"], "state": "running",
               "result": None, "handle": None}
        if self.mode == "complete":
            job.update({"state": "completed", "handle": "h-test",
                        "result": {"status": "ok", "completion": "complete",
                                   "output": "", "value": "42",
                                   "value_truncated": False, "handle": "h-test"}})
        self.__class__.jobs[1] = job
        if self.mode == "drop_post_response":
            self.close_connection = True
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self.connection.close()
            return
        return self._write(202, {"job_id": 1, "request_id": body["request_id"],
                                 "state": "queued"})


class WorkspaceClientTests(unittest.TestCase):
    def setUp(self):
        ControllerStub.mode = "complete"
        ControllerStub.busy_job_reads = 0
        ControllerStub.posts = []
        ControllerStub.jobs = {}
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), ControllerStub)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.config = {"host": "127.0.0.1", "port": self.server.server_address[1],
                       "token": "test-token"}

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)

    def test_connection_reads_complete_large_success_and_error_responses(self):
        connection = WorkspaceConnection(self.config)
        self.assertEqual(connection.request("GET", "/v1/large"),
                         {"trace": "x" * (3 * 16384)})
        with self.assertRaises(ControllerResponseError) as raised:
            connection.request("GET", "/v1/large-error")
        self.assertEqual(raised.exception.code, "busy")
        self.assertEqual(str(raised.exception), "x" * (3 * 16384))

    def test_execute_polls_receipt_inspects_and_reconciles_exact_request(self):
        identities = []
        with WorkspaceClient(self.config, timeout=1) as client:
            self.assertEqual(client.hello["runtime_id"], ControllerStub.runtime)
            result = client.execute("6 * 7", on_request_id=identities.append)
            self.assertEqual(result["status"], "ok")
            self.assertEqual(result["value"], "42")
            self.assertEqual(result["request_id"], identities[0])
            self.assertEqual(len(ControllerStub.posts), 1)
            inspect = client.inspect("h-test")
            self.assertEqual(inspect["value"], "42")
            reconciled = client.reconcile(identities[0])
            self.assertEqual(reconciled["status"], "recorded")
            self.assertEqual(reconciled["result"]["value"], "42")

    def test_execution_timeout_is_unknown_and_never_replays_post(self):
        ControllerStub.mode = "pending"
        client = WorkspaceClient(self.config, timeout=0.5, execution_timeout=0.12)
        with client:
            with self.assertRaises(WorkspaceConnectionError) as caught:
                client.execute("while True: pass")
        self.assertEqual(caught.exception.code, "unknown_outcome")
        self.assertEqual(len(ControllerStub.posts), 1)

    def test_busy_job_reads_retry_same_receipt_without_replaying_post(self):
        ControllerStub.busy_job_reads = 2
        with WorkspaceClient(self.config, timeout=1) as client:
            result = client.execute("6 * 7")
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["value"], "42")
        self.assertEqual(ControllerStub.busy_job_reads, 0)
        self.assertEqual(len(ControllerStub.posts), 1)

    def test_persistent_busy_job_reads_remain_bounded_and_unknown(self):
        ControllerStub.busy_job_reads = 1000
        with WorkspaceClient(self.config, timeout=1, execution_timeout=1) as client:
            with self.assertRaises(WorkspaceConnectionError) as caught:
                client.execute("6 * 7")
        self.assertEqual(caught.exception.code, "unknown_outcome")
        self.assertTrue(caught.exception.request_id)
        self.assertEqual(len(ControllerStub.posts), 1)

    def test_lost_submission_ack_keeps_request_identity_for_reconciliation(self):
        ControllerStub.mode = "drop_post_response"
        with WorkspaceClient(self.config, timeout=1) as client:
            with self.assertRaises(WorkspaceConnectionError) as caught:
                client.execute("1 + 1")
            self.assertEqual(caught.exception.code, "unknown_outcome")
            self.assertTrue(caught.exception.request_id)
            reconciled = client.reconcile(caught.exception.request_id)
        self.assertEqual(reconciled["status"], "recorded")
        self.assertEqual(len(ControllerStub.posts), 1)

    def test_private_token_loader_accepts_only_mode_0600_literal(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "workspace_secrets.py"
            path.write_text('TOKEN = "example-private-token"\n', encoding="utf-8")
            path.chmod(0o600)
            self.assertEqual(load_private_token(path), "example-private-token")
            path.write_text('TOKEN = __import__("os").getcwd()\n', encoding="utf-8")
            path.chmod(0o600)
            with self.assertRaises(WorkspaceConnectionError):
                load_private_token(path)


if __name__ == "__main__":
    unittest.main()
