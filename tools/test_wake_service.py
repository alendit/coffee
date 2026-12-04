import sys
import threading
import unittest
from unittest import mock

from firmware import wake_service as wake


class FakeNVS:
    def __init__(self, values):
        self.values = values

    def get_i32(self, key):
        value = self.values.get(key)
        if not isinstance(value, int):
            raise OSError("missing integer")
        return value

    def get_blob(self, key, buffer):
        value = self.values.get(key)
        if not isinstance(value, bytes):
            raise OSError("missing blob")
        if len(value) > len(buffer):
            raise OSError("blob too large")
        buffer[:len(value)] = value
        return len(value)

    def set_i32(self, key, value):
        self.values[key] = int(value)

    def set_blob(self, key, value):
        self.values[key] = bytes(value)

    def commit(self):
        return None


class FakeThread:
    allocate_lock = staticmethod(threading.Lock)

    def __init__(self, fail_start=False):
        self.target = None
        self.targets = []
        self.fail_start = fail_start
        self.start_calls = 0

    def start_new_thread(self, target, args):
        self.start_calls += 1
        if self.fail_start:
            raise RuntimeError("thread allocation failed")
        self.target = (target, args)
        self.targets.append((target, args))
        return len(self.targets)

    def run_next(self):
        target, args = self.targets.pop(0)
        return target(*args)


class InlineThread(FakeThread):
    """Run the admitted task before start_new_thread returns."""

    def start_new_thread(self, target, args):
        self.targets.append((target, args))
        target(*args)
        return len(self.targets)


class FakeSocket:
    def __init__(self, response=b"HTTP/1.1 200 OK\r\n\r\n"):
        self.response = response
        self.sent = []
        self.timeout = None
        self.connected = None
        self.closed = False
        self.raise_on_recv = False

    def settimeout(self, value):
        self.timeout = value

    def connect(self, address):
        self.connected = address

    def sendall(self, payload):
        self.sent.append(payload)

    def recv(self, size):
        if self.raise_on_recv:
            raise OSError("timeout")
        return self.response[:size]

    def close(self):
        self.closed = True


class WakeServiceTests(unittest.TestCase):
    def test_local_http_urls_are_parsed_and_external_or_ambiguous_hosts_rejected(self):
        parsed = wake.parse_wake_url(
            "http://192.168.1.20:8123/api/webhook/one?x=1")
        self.assertEqual(parsed, {"scheme": "http", "host": "192.168.1.20",
                                  "port": 8123,
                                  "target": "/api/webhook/one?x=1"})
        with self.assertRaises(wake.WakeConfigError) as error:
            wake.parse_wake_url("https://homeassistant.local/api/webhook/one")
        self.assertEqual(error.exception.code, "https_unsupported")
        for url in ("https://example.com/api/webhook/one",
                    "http://user@homeassistant.local/hook",
                    "http://homeassistant.local/hook\r\nHost:evil",
                    "http://homeassistant.local#fragment"):
            with self.subTest(url=url):
                with self.assertRaises(wake.WakeConfigError):
                    wake.parse_wake_url(url)

    def test_config_storage_and_public_status_never_return_the_url(self):
        values = {}
        storage = wake.WakeSettingsStorage(lambda: FakeNVS(values))
        service = wake.WakeService("runtime-a", storage,
                                   thread_module=FakeThread())
        secret_url = "http://homeassistant.local/api/webhook/private-hook"
        service.configure("POST", secret_url)
        self.assertEqual(storage.load()["record"],
                         {"method": "POST", "url": secret_url})
        status = service.status()
        self.assertTrue(status["configured"])
        self.assertEqual(status["method"], "POST")
        self.assertNotIn("url", status)
        self.assertNotIn(secret_url, str(status))

    def test_one_request_uses_the_local_webhook_without_retry_or_auth_headers(self):
        socket = FakeSocket()
        socket_module = type("SocketModule", (), {
            "SOCK_STREAM": 1,
            "getaddrinfo": staticmethod(lambda host, port, *_args:
                [(2, 1, 0, "", (host, port))]),
            "socket": staticmethod(lambda: socket),
        })()
        config = {"method": "POST",
                  "url": "http://homeassistant.local:8123/api/webhook/key"}
        with mock.patch.dict(sys.modules, {"socket": socket_module}):
            result = wake.WakeService._perform(config)
        self.assertEqual(result["state"], "completed")
        self.assertEqual(result["http_status"], 200)
        self.assertEqual(len(socket.sent), 1)
        request = socket.sent[0].decode("ascii")
        self.assertIn("POST /api/webhook/key HTTP/1.1", request)
        self.assertIn("Content-Length: 0", request)
        self.assertNotIn("Authorization:", request)
        self.assertTrue(socket.closed)

        socket.sent.clear()
        socket.raise_on_recv = True
        with mock.patch.dict(sys.modules, {"socket": socket_module}):
            result = wake.WakeService._perform(config)
        self.assertEqual(result["state"], "unknown")
        self.assertEqual(len(socket.sent), 1,
                         "response uncertainty never replays the webhook")

    def test_authenticated_action_is_single_admission_and_duplicate_is_reconciled(self):
        thread = FakeThread()
        service = wake.WakeService("runtime-a",
            storage=type("Storage", (), {
                "load": staticmethod(lambda: {"state": "valid",
                    "record": {"method": "POST", "url":
                        "http://homeassistant.local/api/webhook/key"}}),
                "save": staticmethod(lambda method, url: {"state": "saved"}),
            })(), thread_module=thread)
        service.start()
        self.assertEqual(thread.targets, [], "startup must not reserve an idle thread")
        self.assertEqual(thread.start_calls, 0)
        first = service.request("runtime-a", "request-1")
        second = service.request("runtime-a", "request-1")
        self.assertEqual(first, second)
        self.assertEqual(first["state"], "queued")
        self.assertEqual(len(thread.targets), 1)
        self.assertEqual(thread.start_calls, 1)
        self.assertEqual(len(service._receipts), 1)
        self.assertNotIn("url", service.status())
        with self.assertRaises(wake.WakeConfigError):
            service.request("other-runtime", "request-2")
        with self.assertRaises(wake.WakeConfigError) as error:
            service.request("runtime-a", "request-2")
        self.assertEqual(error.exception.code, "wake_busy")
        self.assertEqual(len(thread.targets), 1)

        with mock.patch.object(wake.WakeService, "_perform",
                               return_value={"state": "completed",
                                             "http_status": 200}):
            thread.run_next()
        self.assertEqual(service.status()["state"], "completed")
        self.assertEqual(service.status()["last_result"], "completed")
        self.assertFalse(service._worker_started)
        self.assertIsNone(service._pending)
        self.assertEqual(service.request("runtime-a", "request-1")["state"],
                         "completed")
        self.assertEqual(len(thread.targets), 0,
                         "idempotent replay must not create another worker")

        second_job = service.request("runtime-a", "request-2")
        self.assertEqual(second_job["state"], "queued")
        self.assertEqual(len(thread.targets), 1)
        with mock.patch.object(wake.WakeService, "_perform",
                               return_value={"state": "unknown"}) as perform:
            thread.run_next()
        self.assertEqual(service.status()["state"], "unknown")
        self.assertFalse(service._worker_started)
        self.assertEqual(service.request("runtime-a", "request-2")["state"],
                         "unknown")
        self.assertEqual(perform.call_count, 1,
                         "unknown outcome cannot replay the webhook")
        self.assertEqual(thread.start_calls, 2)

    def test_worker_exception_drains_and_a_later_request_restarts(self):
        thread = FakeThread()
        service = wake.WakeService("runtime-a",
            storage=type("Storage", (), {
                "load": staticmethod(lambda: {"state": "valid",
                    "record": {"method": "POST", "url":
                        "http://homeassistant.local/api/webhook/key"}}),
                "save": staticmethod(lambda method, url: {"state": "saved"}),
            })(), thread_module=thread)
        service.start()
        service.request("runtime-a", "request-1")
        with mock.patch.object(wake.WakeService, "_perform",
                               side_effect=RuntimeError("unexpected failure")):
            thread.run_next()
        self.assertEqual(service.status()["state"], "failed")
        self.assertEqual(service.status()["last_result"], "failed")
        self.assertFalse(service._worker_started)
        self.assertIsNone(service._pending)

        service.request("runtime-a", "request-2")
        self.assertEqual(len(thread.targets), 1)
        with mock.patch.object(wake.WakeService, "_perform",
                               return_value={"state": "completed"}):
            thread.run_next()
        self.assertEqual(service.status()["state"], "completed")
        self.assertFalse(service._worker_started)

    def test_worker_exit_before_start_returns_does_not_lose_or_duplicate_requests(self):
        thread = InlineThread()
        service = wake.WakeService("runtime-a",
            storage=type("Storage", (), {
                "load": staticmethod(lambda: {"state": "valid",
                    "record": {"method": "POST", "url":
                        "http://homeassistant.local/api/webhook/key"}}),
                "save": staticmethod(lambda method, url: {"state": "saved"}),
            })(), thread_module=thread)
        service.start()
        with mock.patch.object(wake.WakeService, "_perform",
                               return_value={"state": "completed"}) as perform:
            first = service.request("runtime-a", "request-1")
            self.assertEqual(first["state"], "queued")
            self.assertEqual(service.status()["state"], "completed")
            self.assertFalse(service._worker_started)
            self.assertEqual(service.request("runtime-a", "request-1")["state"],
                             "completed")
            self.assertEqual(len(thread.targets), 1)

            second = service.request("runtime-a", "request-2")
            self.assertEqual(second["state"], "queued")
            self.assertEqual(service.status()["state"], "completed")
            self.assertFalse(service._worker_started)
            self.assertEqual(len(thread.targets), 2)
            self.assertEqual(perform.call_count, 2)

    def test_worker_creation_failure_is_reported_and_duplicate_does_not_retry(self):
        thread = FakeThread(fail_start=True)
        service = wake.WakeService("runtime-a",
            storage=type("Storage", (), {
                "load": staticmethod(lambda: {"state": "valid",
                    "record": {"method": "POST", "url":
                        "http://homeassistant.local/api/webhook/key"}}),
                "save": staticmethod(lambda method, url: {"state": "saved"}),
            })(), thread_module=thread)
        service.start()
        with self.assertRaises(wake.WakeConfigError) as error:
            service.request("runtime-a", "request-1")
        self.assertEqual(error.exception.code, "wake_busy")
        self.assertEqual(service.status()["state"], "failed")
        self.assertEqual(service.status()["last_result"], "failed")
        self.assertFalse(service._worker_started)
        self.assertIsNone(service._pending)
        duplicate = service.request("runtime-a", "request-1")
        self.assertEqual(duplicate["state"], "failed")
        self.assertEqual(duplicate["error"], "worker_unavailable")
        self.assertEqual(len(thread.targets), 0)
        self.assertEqual(thread.start_calls, 1,
                         "an admitted identity is not retried after start failure")


if __name__ == "__main__":
    unittest.main()
