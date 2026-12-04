"""Small line-oriented HTTP/1.x server primitives for MicroPython asyncio."""
try:
    import uasyncio as asyncio
except ImportError:
    import asyncio
import json
try:
    import body_transfer
except ImportError:
    from . import body_transfer


class HTTPRequestError(Exception):
    pass


class HTTPRequest:
    def __init__(self, method, path, headers):
        self.method = method
        self.path = path
        self.headers = headers


class HTTPStream:
    """Bounded HTTP request stream for the typed controller API.

    MicroPython's raw socket readline is unbuffered. Read bounded blocks here
    and retain any bytes beyond a header line for the request body reader.
    """

    def __init__(self, reader, read_size=512):
        self.reader = reader
        self.read_size = read_size
        self.buffer = b""

    async def readline(self, max_bytes):
        if max_bytes < 1:
            raise HTTPRequestError("HTTP line exceeds configured limit")
        while True:
            end = self.buffer.find(b"\n")
            if end >= 0:
                end += 1
                if end > max_bytes:
                    raise HTTPRequestError("HTTP line exceeds configured limit")
                line = self.buffer[:end]
                self.buffer = self.buffer[end:]
                return line
            if len(self.buffer) > max_bytes:
                raise HTTPRequestError("HTTP line exceeds configured limit")
            amount = min(self.read_size, max_bytes + 1 - len(self.buffer))
            chunk = await self.reader.read(amount)
            if not chunk:
                line = self.buffer
                self.buffer = b""
                return line
            self.buffer += chunk
            if len(self.buffer) > max_bytes and self.buffer.find(b"\n") < 0:
                raise HTTPRequestError("HTTP line exceeds configured limit")

    async def readexactly(self, count):
        if count < 0:
            raise ValueError("read size must be nonnegative")
        prefix = self.buffer[:count]
        self.buffer = self.buffer[len(prefix):]
        remaining = count - len(prefix)
        if remaining:
            return prefix + await self.reader.readexactly(remaining)
        return prefix

    async def transfer_to(self, sink, length):
        return await body_transfer.transfer(self, sink, length)


async def wait_for(awaitable, timeout_ms):
    if hasattr(asyncio, "wait_for_ms"):
        return await asyncio.wait_for_ms(awaitable, timeout_ms)
    return await asyncio.wait_for(awaitable, timeout_ms / 1000.0)


async def drain_writer(writer, timeout_ms):
    await wait_for(writer.drain(), timeout_ms)


async def close_writer(writer, timeout_ms):
    try:
        writer.close()
        await wait_for(writer.wait_closed(), timeout_ms)
    except BaseException:
        pass


async def read_request(stream, max_line=1024, max_headers=32,
                       max_header_bytes=8192):
    total_bytes = 0
    request_line = await stream.readline(min(max_line, max_header_bytes))
    total_bytes += len(request_line)
    if not request_line:
        raise HTTPRequestError("invalid HTTP request line")
    try:
        method, path, version = request_line.decode("ascii").strip().split(" ", 2)
    except (UnicodeError, ValueError):
        raise HTTPRequestError("invalid HTTP request line")
    if not version.startswith("HTTP/1."):
        raise HTTPRequestError("unsupported HTTP version")

    headers = {}
    for _ in range(max_headers):
        remaining_bytes = max_header_bytes - total_bytes
        if remaining_bytes <= 0:
            raise HTTPRequestError("HTTP headers exceed configured limit")
        line = await stream.readline(min(max_line, remaining_bytes))
        total_bytes += len(line)
        if not line:
            raise HTTPRequestError("invalid HTTP headers")
        if line in (b"\r\n", b"\n"):
            return HTTPRequest(method, path, headers)
        if b":" not in line:
            raise HTTPRequestError("invalid HTTP header")
        name, value = line.split(b":", 1)
        try:
            key = name.decode("ascii").strip().lower()
            text = value.decode("ascii").strip()
        except UnicodeError:
            raise HTTPRequestError("HTTP headers must be ASCII")
        if not key or key in headers:
            raise HTTPRequestError("duplicate or empty HTTP header")
        headers[key] = text
    raise HTTPRequestError("too many HTTP headers")


def _response_head(status, content_length, content_type, extra_headers):
    reason = {200: "OK", 202: "Accepted", 400: "Bad Request", 401: "Unauthorized",
              404: "Not Found", 405: "Method Not Allowed",
              503: "Service Unavailable"}.get(status, "Error")
    head = ["HTTP/1.1 %d %s" % (status, reason),
            "Content-Type: %s" % content_type,
            "Content-Length: %d" % content_length,
            "Connection: close"]
    head.extend(extra_headers)
    return ("\r\n".join(head) + "\r\n\r\n").encode()


async def _send_head(writer, status, content_length, content_type,
                     extra_headers, timeout_ms):
    writer.write(_response_head(status, content_length, content_type,
                                extra_headers))
    await drain_writer(writer, timeout_ms)


async def send_response(writer, status, body=b"", content_type="application/json",
                        extra_headers=(), timeout_ms=120000, chunk_bytes=1024):
    if chunk_bytes < 1:
        raise ValueError("chunk_bytes must be positive")
    if isinstance(body, (dict, list)):
        body = json.dumps(body).encode("utf-8")
    elif isinstance(body, str):
        body = body.encode("utf-8")
    if len(body) == 0:
        await _send_head(writer, status, 0, content_type, extra_headers,
                         timeout_ms)
        return

    writer.write(_response_head(status, len(body), content_type, extra_headers))
    offset = min(chunk_bytes, len(body))
    writer.write(body[:offset])
    await drain_writer(writer, timeout_ms)
    while offset < len(body):
        end = min(offset + chunk_bytes, len(body))
        writer.write(body[offset:end])
        await drain_writer(writer, timeout_ms)
        offset = end


async def send_stream_response(writer, status, stream, content_length,
                               content_type="application/octet-stream",
                               extra_headers=(), timeout_ms=120000,
                               chunk_bytes=1024):
    """Send a known-length stream without loading it fully into memory."""
    if chunk_bytes < 1:
        raise ValueError("chunk_bytes must be positive")
    await _send_head(writer, status, content_length, content_type,
                     extra_headers, timeout_ms)
    remaining = content_length
    while remaining:
        chunk = stream.read(min(chunk_bytes, remaining))
        if not chunk:
            raise OSError("response stream ended before content length")
        writer.write(chunk)
        await drain_writer(writer, timeout_ms)
        remaining -= len(chunk)


class HTTPServer:
    """Own connection limits, request parsing, errors, and stream cleanup."""

    def __init__(self, application, max_connections=8, handshake_timeout_ms=10000,
                 write_timeout_ms=120000, close_timeout_ms=1000,
                 max_line=1024, max_headers=32, max_header_bytes=8192):
        self.application = application
        self.max_connections = max_connections
        self.handshake_timeout_ms = handshake_timeout_ms
        self.write_timeout_ms = write_timeout_ms
        self.close_timeout_ms = close_timeout_ms
        self.max_line = max_line
        self.max_headers = max_headers
        self.max_header_bytes = max_header_bytes
        self.active_connections = 0
        self.last_error = None
        self.server = None

    async def _handle(self, reader, writer):
        if self.active_connections >= self.max_connections:
            try:
                await send_response(writer, 503, {"error": "connection limit reached"},
                                    timeout_ms=self.write_timeout_ms)
            finally:
                await close_writer(writer, self.close_timeout_ms)
            return

        self.active_connections += 1
        stream = HTTPStream(reader)
        try:
            try:
                request = await wait_for(
                    read_request(stream, self.max_line, self.max_headers,
                                 self.max_header_bytes),
                    self.handshake_timeout_ms)
            except BaseException as exc:
                self.last_error = "request %s: %s" % (
                    type(exc).__name__, str(exc)[:160])
                try:
                    await send_response(writer, 400, {"error": "invalid request"},
                                        timeout_ms=self.write_timeout_ms)
                except BaseException:
                    pass
                return

            try:
                await self.application(request, stream, writer)
            except BaseException as exc:
                # A route may already have started the response. Never append
                # a second HTTP response to the same stream.
                self.last_error = "application %s: %s" % (
                    type(exc).__name__, str(exc)[:160])
        finally:
            self.active_connections -= 1
            await close_writer(writer, self.close_timeout_ms)

    async def start(self, host="0.0.0.0", port=80):
        self.server = await asyncio.start_server(
            self._handle, host, port, backlog=self.max_connections)
        return self.server

    def status(self):
        return {"active_connections": self.active_connections,
                "max_connections": self.max_connections,
                "last_error": self.last_error}
