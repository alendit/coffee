import asyncio
import types
import unittest

from firmware.http_stream_transport import (drain_stream,
                                             install_http_stream_transport)


class FakeSocket:
    def __init__(self, sends):
        self.sends = list(sends)
        self.received = bytearray()

    def send(self, data):
        action = self.sends.pop(0) if self.sends else len(data)
        if isinstance(action, BaseException):
            raise action
        count = min(action, len(data))
        self.received.extend(data[:count])
        return count


class FakeStream:
    def __init__(self, payload, sends):
        self.out_buf = payload
        self.s = FakeSocket(sends)


class HTTPStreamTransportTests(unittest.IsolatedAsyncioTestCase):
    async def test_flushes_partial_nonblocking_writes(self):
        writer = FakeStream(b"abcdef", [2, 1, 3])
        await drain_stream(writer, 100)
        self.assertEqual(writer.out_buf, b"")
        self.assertEqual(writer.s.received, b"abcdef")

    async def test_retries_temporary_socket_backpressure(self):
        writer = FakeStream(b"response", [OSError(11), 8])
        await drain_stream(writer, 100)
        self.assertEqual(writer.s.received, b"response")

    def test_install_rebinds_controller_http_writer(self):
        original = object()
        http_server = types.SimpleNamespace(drain_writer=original)
        result = install_http_stream_transport(http_server)
        self.assertIs(http_server.drain_writer, drain_stream)
        self.assertEqual(result["transport"], "direct-stream-buffer")


if __name__ == "__main__":
    unittest.main()
