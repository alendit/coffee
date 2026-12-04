"""Bounded buffered request parsing preserves body bytes read with headers."""

import asyncio
import io
import json
import unittest
from unittest import mock

from firmware import connection
from firmware.http_server import (HTTPRequestError, HTTPStream, read_request,
                                  send_response, send_stream_response)


class FakeReader:
    def __init__(self, chunks):
        self.chunks = list(chunks)
        self.read_sizes = []

    async def read(self, count):
        self.read_sizes.append(count)
        if not self.chunks:
            return b""
        chunk = self.chunks.pop(0)
        result, remainder = chunk[:count], chunk[count:]
        if remainder:
            self.chunks.insert(0, remainder)
        return result

    async def readexactly(self, count):
        result = b""
        while len(result) < count:
            chunk = await self.read(count - len(result))
            if not chunk:
                raise EOFError
            result += chunk
        return result


class RecordingWriter:
    def __init__(self, fail_drain=None):
        self.events = []
        self.output = bytearray()
        self.drain_count = 0
        self.fail_drain = fail_drain

    def write(self, value):
        value = bytes(value)
        self.events.append(("write", value))
        self.output.extend(value)

    async def drain(self):
        self.drain_count += 1
        self.events.append(("drain", self.drain_count))
        if self.drain_count == self.fail_drain:
            raise OSError("simulated drain failure")


class HTTPStreamTests(unittest.IsolatedAsyncioTestCase):
    async def test_request_headers_and_overread_body_use_one_socket_read(self):
        reader = FakeReader([
            b"POST /v1/ota HTTP/1.1\r\nContent-Length: 8\r\n"
            b"X-Probe: yes\r\n\r\nABCDEFGH"
        ])
        stream = HTTPStream(reader)

        request = await read_request(stream)

        self.assertEqual((request.method, request.path), ("POST", "/v1/ota"))
        self.assertEqual(request.headers["content-length"], "8")
        self.assertEqual(await stream.readexactly(8), b"ABCDEFGH")
        self.assertEqual(reader.read_sizes, [512])

    async def test_fragmented_headers_preserve_body_after_blank_line(self):
        reader = FakeReader([
            b"PUT /chunk HTTP/1.1\r",
            b"\nContent-Length: 4\r\nX-Test: yes\r\n",
            b"\r\nDATA",
        ])
        stream = HTTPStream(reader)

        request = await read_request(stream)

        self.assertEqual((request.method, request.path), ("PUT", "/chunk"))
        self.assertEqual(request.headers["x-test"], "yes")
        self.assertEqual(await stream.readexactly(4), b"DATA")
        self.assertEqual(len(reader.read_sizes), 3)

    async def test_partial_line_eof_and_body_eof_are_preserved(self):
        stream = HTTPStream(FakeReader([b"partial"]))

        self.assertEqual(await stream.readline(16), b"partial")
        self.assertEqual(await stream.readline(16), b"")
        with self.assertRaises(EOFError):
            await stream.readexactly(1)

    async def test_line_size_boundary_is_inclusive_and_oversize_is_rejected(self):
        stream = HTTPStream(FakeReader([b"abc\n"]))
        self.assertEqual(await stream.readline(4), b"abc\n")

        stream = HTTPStream(FakeReader([b"abcd\n"]))
        with self.assertRaisesRegex(HTTPRequestError, "line exceeds"):
            await stream.readline(4)


class HTTPResponseTests(unittest.IsolatedAsyncioTestCase):
    async def test_json_reply_encodes_once_and_flushes_head_with_body(self):
        writer = RecordingWriter()
        encode_calls = []
        timeouts = []
        original_dumps = json.dumps
        # Trace the writer actually called by connection._reply. Imports may
        # expose multiple http_server module identities during full discovery.
        response_writer = connection._reply.__globals__["send_response"]
        response_globals = response_writer.__globals__
        selected_drain_writer = response_globals["drain_writer"]

        class CountingJSON(str):
            def encode(self, encoding="utf-8", errors="strict"):
                encode_calls.append((encoding, errors))
                return super().encode(encoding, errors)

        def tracked_dumps(value):
            return CountingJSON(original_dumps(value))

        async def tracked_drain_writer(writer, timeout_ms):
            timeouts.append(timeout_ms)
            return await selected_drain_writer(writer, timeout_ms)

        with mock.patch.object(connection.json, "dumps",
                               side_effect=tracked_dumps) as dumps, \
                mock.patch.dict(response_globals,
                                {"drain_writer": tracked_drain_writer}):
            await connection._reply(writer, 200, {"ok": True})

        self.assertEqual(dumps.call_count, 1)
        self.assertEqual(encode_calls, [("utf-8", "strict")])
        self.assertEqual(timeouts, [connection.WRITE_TIMEOUT_MS])
        self.assertEqual(writer.drain_count, 1)
        self.assertEqual([event[0] for event in writer.events],
                         ["write", "write", "drain"])
        header = writer.events[0][1]
        body = writer.events[1][1]
        self.assertTrue(header.endswith(b"\r\n\r\n"))
        self.assertEqual(body, b'{"ok": true}')
        self.assertIn(b"Content-Type: application/json; charset=utf-8\r\n",
                      header)
        self.assertIn(b"Content-Length: %d\r\n" % len(body), header)
        self.assertIn(b"Access-Control-Allow-Origin: *\r\n", header)
        self.assertEqual(bytes(writer.output), header + body)

    async def test_json_reply_sends_complete_large_body_with_backpressure(self):
        value = {"x": "a" * (3 * 16384)}
        writer = RecordingWriter()
        await connection._reply(writer, 200, value)
        header, body = bytes(writer.output).split(b"\r\n\r\n", 1)
        self.assertTrue(header.startswith(b"HTTP/1.1 200"))
        self.assertEqual(json.loads(body), value)
        self.assertIn(b"Content-Length: %d\r\n" % len(body), header)
        self.assertIn(b"Access-Control-Allow-Origin: *\r\n", header)
        self.assertGreater(writer.drain_count, 1)
        self.assertEqual([event[0] for event in writer.events],
                         ["write"] + ["write", "drain"] * writer.drain_count)

    async def test_empty_response_flushes_its_header_once(self):
        writer = RecordingWriter()
        await send_response(writer, 200, b"")

        self.assertEqual(writer.events[0][0], "write")
        self.assertIn(b"Content-Length: 0\r\n", writer.events[0][1])
        self.assertEqual(writer.events[1], ("drain", 1))
        self.assertEqual(writer.drain_count, 1)
        self.assertEqual(bytes(writer.output), writer.events[0][1])

    async def test_general_response_chunks_keep_drain_backpressure(self):
        writer = RecordingWriter()
        await send_response(writer, 200, b"abcdefghij", chunk_bytes=4)

        self.assertEqual(writer.events[0][0], "write")
        self.assertEqual(writer.events[1:], [
            ("write", b"abcd"), ("drain", 1),
            ("write", b"efgh"), ("drain", 2),
            ("write", b"ij"), ("drain", 3),
        ])
        header, body = bytes(writer.output).split(b"\r\n\r\n", 1)
        self.assertIn(b"Content-Length: 10\r\n", header)
        self.assertEqual(body, b"abcdefghij")

    async def test_drain_failure_stops_before_later_response_chunks(self):
        writer = RecordingWriter(fail_drain=2)
        with self.assertRaisesRegex(OSError, "simulated drain failure"):
            await send_response(writer, 200, b"abcdefgh", chunk_bytes=3)

        self.assertEqual(writer.events[0][0], "write")
        self.assertEqual(writer.events[1:], [
            ("write", b"abc"), ("drain", 1),
            ("write", b"def"), ("drain", 2),
        ])

    async def test_stream_response_keeps_header_and_chunk_flushes(self):
        writer = RecordingWriter()
        await send_stream_response(writer, 200, io.BytesIO(b"abcdefg"), 7,
                                   chunk_bytes=3)

        self.assertEqual(writer.events[0][0], "write")
        self.assertEqual(writer.events[1:], [
            ("drain", 1),
            ("write", b"abc"), ("drain", 2),
            ("write", b"def"), ("drain", 3),
            ("write", b"g"), ("drain", 4),
        ])
        self.assertEqual(bytes(writer.output).split(b"\r\n\r\n", 1)[1],
                         b"abcdefg")


if __name__ == "__main__":
    unittest.main()
