"""OTA admission and storage acknowledgements, independent of HTTP routing."""
try:
    import uasyncio as asyncio
except ImportError:
    import asyncio

MAX_OTA_HTTP_BATCH_BYTES = 1024 * 1024
OTA_JOB_POLL_INTERVAL_MS = 10
_ACTIVE = False

class ProtocolError(ValueError):
    pass

def busy():
    return _ACTIVE


def _ota_body_length(request):
    raw_length = request.headers.get("content-length")
    if raw_length is None or not raw_length.isdigit():
        raise ProtocolError("Content-Length is required for OTA chunks")
    length = int(raw_length)
    if length < 1 or length > MAX_OTA_HTTP_BATCH_BYTES:
        raise ProtocolError("OTA chunk must be from 1 to %d bytes" %
                            MAX_OTA_HTTP_BATCH_BYTES)
    return length


async def _ota_sleep_ms(milliseconds):
    if hasattr(asyncio, "sleep_ms"):
        await asyncio.sleep_ms(milliseconds)
    else:
        await asyncio.sleep(milliseconds / 1000.0)


class UploadSink:
    def __init__(self, native, transaction_id, offset, backend="legacy"):
        self.native = native
        self.transaction_id = transaction_id
        self.offset = offset
        self.backend = backend

    def start(self, socket_fd, prefix, length):
        if self.backend == "dual_slot":
            receipt = self.native.usb_ota_poc_http_receive_stream(
                self.transaction_id, self.offset, socket_fd, prefix, length)
        else:
            receipt = self.native.ota_upload_stream(
                self.transaction_id, self.offset, socket_fd, prefix, length)
        if not isinstance(receipt.get("job_id"), int) or receipt.get("job_id", 0) <= 0:
            raise RuntimeError("native OTA stream was not admitted")
        return receipt

    async def wait(self, receipt, length):
        cancelled = None
        while True:
            job = self.native.job(receipt["job_id"])
            state = job.get("state")
            if state in ("completed", "failed"):
                break
            try:
                await _ota_sleep_ms(OTA_JOB_POLL_INTERVAL_MS)
            except BaseException as error:
                # The receiver has a native deadline. Join before releasing its
                # socket even if the HTTP coroutine has been cancelled.
                cancelled = error
        if cancelled is not None:
            raise cancelled
        if state == "failed":
            raise RuntimeError(job.get("error") or "native OTA stream failed")
        status = self.native.ota_status(self.transaction_id)
        if status.get("state") != "receiving" or status.get("received") != self.offset + length:
            raise RuntimeError("native OTA stream completed at an unexpected state or offset")


async def receive(transaction_id, offset, request, stream, native):
    global _ACTIVE
    if _ACTIVE:
        raise ProtocolError("another OTA upload batch is already being processed")
    _ACTIVE = True
    try:
        length = _ota_body_length(request)
        status = native.ota_status(transaction_id)
        if status.get("transaction_id") != transaction_id or \
                status.get("state") != "receiving":
            raise ProtocolError("OTA transaction is not receiving data")
        if status.get("received") != offset:
            raise ProtocolError("OTA offset does not match durable device progress")
        size = status.get("size")
        if isinstance(size, bool) or not isinstance(size, int) or \
                offset + length > size:
            raise ProtocolError("OTA batch extends beyond the image size")

        backend = status.get("backend", "legacy")
        await stream.transfer_to(
            UploadSink(native, transaction_id, offset, backend), length)
        received = offset + length
        receipt = {"state": "receiving", "received": received,
                   "bytes": length, "durable": True}
        if backend == "dual_slot":
            receipt["backend"] = backend
        return receipt
    finally:
        _ACTIVE = False


