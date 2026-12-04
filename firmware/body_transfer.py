"""Socket ownership for bulk request bodies, independent of their destination."""

async def transfer(stream, sink, length):
    # Only this adapter knows the asyncio reader's native socket representation.
    # start copies the prefetched bytes before returning its asynchronous job.
    prefix = stream.buffer[:length]
    receipt = sink.start(stream.reader.s.fileno(), prefix, length)
    stream.buffer = stream.buffer[len(prefix):]
    # wait keeps the borrowed socket alive until the native receiver is joined,
    # including cancellation, before HTTP's finally block can close/reuse it.
    await sink.wait(receipt, length)
