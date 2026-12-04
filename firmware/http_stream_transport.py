"""Bounded nonblocking response writes for the typed HTTP controller API."""
try:
    import uasyncio as asyncio
except ImportError:
    import asyncio
import time


def _elapsed_ms(started_ms):
    if hasattr(time, "ticks_diff"):
        return time.ticks_diff(time.ticks_ms(), started_ms)
    return int((time.monotonic() - started_ms) * 1000)


def _now():
    if hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    return time.monotonic()


async def _sleep_one_ms():
    if hasattr(asyncio, "sleep_ms"):
        await asyncio.sleep_ms(1)
    else:
        await asyncio.sleep(0.001)


async def drain_stream(writer, timeout_ms):
    """Flush one Stream buffer without relying on the affected drain path."""
    if not hasattr(writer, "out_buf") or not hasattr(writer, "s"):
        if hasattr(asyncio, "wait_for_ms"):
            return await asyncio.wait_for_ms(writer.drain(), timeout_ms)
        return await asyncio.wait_for(writer.drain(), timeout_ms / 1000.0)

    pending = writer.out_buf
    writer.out_buf = b""
    if not pending:
        return
    view = memoryview(pending)
    offset = 0
    started = _now()
    while offset < len(view):
        try:
            sent = writer.s.send(view[offset:])
            if sent:
                offset += sent
            else:
                await _sleep_one_ms()
        except OSError:
            if _elapsed_ms(started) >= timeout_ms:
                raise
            await _sleep_one_ms()


def install_http_stream_transport(http_server_module=None):
    """Install the bounded stream writer used by HTTP responses."""
    if http_server_module is None:
        import http_server as http_server_module
    http_server_module.drain_writer = drain_stream
    return {"transport": "direct-stream-buffer", "installed": True}
