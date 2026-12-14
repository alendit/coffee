"""Bounded shot query helpers and recording response streaming."""

import json

try:
    from .connection_core import (
        MAX_SHOT_QUERY_OFFSET,
        MAX_SHOT_RECORDING_CHUNK_BYTES,
        MAX_SHOT_RECORDING_COLUMNS_PAGE_ITEMS,
        MAX_SHOT_RECORDING_PAGE_BYTES,
        MAX_SHOT_RECORDING_PAGE_ITEMS,
        ProtocolError,
        SHOT_QUERY_TIMEOUT_MS,
        SHOT_RECORDING_BUFFER_BYTES,
        SHOT_RECORDING_GZIP_BATCH_BYTES,
        SHOT_RECORDING_GZIP_BATCH_MAX_BYTES,
        SHOT_RECORDING_PRESSURE_COLUMNS,
        SHOT_RECORDING_SAMPLE_COLUMNS,
        SHOT_RECORDING_SCALE_COLUMNS,
        SHOT_RECORDING_THERMAL_COLUMNS,
        SHOT_RECORDING_TIMEOUT_MS,
        ShotQueryError,
        WRITE_TIMEOUT_MS,
        _CORS,
        _accepts_gzip,
        _error,
        _reply
    )
except ImportError:
    from connection_core import (
        MAX_SHOT_QUERY_OFFSET,
        MAX_SHOT_RECORDING_CHUNK_BYTES,
        MAX_SHOT_RECORDING_COLUMNS_PAGE_ITEMS,
        MAX_SHOT_RECORDING_PAGE_BYTES,
        MAX_SHOT_RECORDING_PAGE_ITEMS,
        ProtocolError,
        SHOT_QUERY_TIMEOUT_MS,
        SHOT_RECORDING_BUFFER_BYTES,
        SHOT_RECORDING_GZIP_BATCH_BYTES,
        SHOT_RECORDING_GZIP_BATCH_MAX_BYTES,
        SHOT_RECORDING_PRESSURE_COLUMNS,
        SHOT_RECORDING_SAMPLE_COLUMNS,
        SHOT_RECORDING_SCALE_COLUMNS,
        SHOT_RECORDING_THERMAL_COLUMNS,
        SHOT_RECORDING_TIMEOUT_MS,
        ShotQueryError,
        WRITE_TIMEOUT_MS,
        _CORS,
        _accepts_gzip,
        _error,
        _reply
    )

try:
    from .connection_waits import (
        _elapsed_ms,
        _monotonic_ms,
        _sleep_ms
    )
except ImportError:
    from connection_waits import (
        _elapsed_ms,
        _monotonic_ms,
        _sleep_ms
    )

try:
    from .http_server import wait_for
except ImportError:
    from http_server import wait_for

def _shot_page_args(query, default_limit, maximum_limit):
    values = []
    for key, default, maximum in (
            ("offset", 0, MAX_SHOT_QUERY_OFFSET),
            ("limit", default_limit, maximum_limit)):
        raw = query.get(key)
        if raw is None:
            value = default
        elif not raw.isdigit():
            raise ProtocolError("shot %s must be a nonnegative integer" % key)
        else:
            value = int(raw)
        if value > maximum or key == "limit" and value < 1:
            raise ProtocolError("shot %s is outside its allowed range" % key)
        values.append(value)
    return values


def _shot_statistics_page_args(query, default_limit, maximum_limit):
    allowed = {"from_utc_us", "to_utc_us", "snapshot_rowid",
               "before_start_utc_us", "before_id", "limit"}
    if set(query) - allowed:
        raise ProtocolError("shot statistics query fields are invalid")

    def integer(key, required=False):
        raw = query.get(key)
        if raw is None:
            if required:
                raise ProtocolError("shot statistics %s is required" % key)
            return None
        if not raw.isdigit():
            raise ProtocolError(
                "shot statistics %s must be a nonnegative integer" % key)
        value = int(raw)
        if value > 0x7fffffffffffffff:
            raise ProtocolError("shot statistics %s is outside its allowed range" % key)
        return value

    from_utc_us = integer("from_utc_us", True)
    to_utc_us = integer("to_utc_us", True)
    if to_utc_us <= from_utc_us:
        raise ProtocolError("shot statistics interval must have positive width")
    limit = integer("limit")
    if limit is None:
        limit = default_limit
    if limit < 1 or limit > maximum_limit:
        raise ProtocolError("shot statistics limit is outside its allowed range")

    snapshot_rowid = integer("snapshot_rowid")
    before_start_utc_us = integer("before_start_utc_us")
    before_id = query.get("before_id")
    has_cursor = before_start_utc_us is not None or before_id is not None
    if has_cursor:
        if snapshot_rowid is None or before_start_utc_us is None or \
                not _valid_shot_id(before_id) or \
                not from_utc_us <= before_start_utc_us < to_utc_us:
            raise ProtocolError("shot statistics cursor is invalid")
    return (from_utc_us, to_utc_us, snapshot_rowid,
            before_start_utc_us, before_id, limit)


def _valid_shot_id(value):
    return isinstance(value, str) and 1 <= len(value) <= 32 and all(
        "a" <= character <= "z" or "0" <= character <= "9" or
        character in "-_" for character in value)


def _valid_pump_strength_scope(shot_id, idle_generation):
    active = _valid_shot_id(shot_id) and idle_generation is None
    idle = shot_id is None and type(idle_generation) is int and \
        1 <= idle_generation <= 0xffffffff
    return active != idle


def _require_shot_store(native):
    health = native.shot_health()
    if health.get("shot_store_state") == "ready":
        return
    error = health.get("shot_store_error") or ""
    if "integrity" in error:
        raise ShotQueryError("shot_store_integrity_failed",
            "Shot database failed its integrity check. Back up the SD card before attempting recovery.")
    raise ShotQueryError("shot_store_unavailable",
        "Stored recordings are unavailable. " + (error or "Recording storage is not ready."))


def _record_shot_job_timing(profile, job, polls, wait_ms):
    if profile is None:
        return
    profile["native_job_polls"] += polls
    profile["native_wait_ms"] += wait_ms
    for field in ("storage_queue_us", "sqlite_us", "c_json_us",
                  "payload_copy_us"):
        profile[field] += job.get(field, 0)


async def _wait_shot_job(native, receipt, timeout_ms=SHOT_QUERY_TIMEOUT_MS,
                         profile=None):
    job_id = receipt.get("job_id") if isinstance(receipt, dict) else None
    if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
        raise ShotQueryError("shot_query_rejected", "native shot query returned an invalid job id")
    started = _monotonic_ms()
    polls = 0
    while _elapsed_ms(started) < timeout_ms:
        job = native.shot_job(job_id)
        polls += 1
        if not isinstance(job, dict):
            raise ShotQueryError("shot_query_invalid_result", "native shot query returned an invalid receipt")
        state = job.get("state")
        if state == "completed":
            value = job.get("value")
            if not isinstance(value, dict):
                raise ShotQueryError("shot_query_invalid_result", "native shot query returned no decoded value")
            _record_shot_job_timing(profile, job, polls, _elapsed_ms(started))
            return value
        if state == "failed":
            message = job.get("error") or "stored shot query failed"
            if message == "shot does not exist":
                raise ShotQueryError("shot_not_found", message, 404)
            if message == "shot review has changed":
                raise ShotQueryError("review_conflict", message, 409)
            raise ShotQueryError("shot_query_failed", "stored shot query failed")
        if state not in ("queued", "running"):
            raise ShotQueryError("shot_query_invalid_state", "native shot query returned an invalid state")
        remaining = timeout_ms - _elapsed_ms(started)
        await _sleep_ms(min(10, max(1, remaining)))
    raise ShotQueryError("shot_query_timeout", "stored shot query timed out", 504)


async def _wait_recording_job(native, receipt, timeout_ms, profile=None):
    job_id = receipt.get("job_id") if isinstance(receipt, dict) else None
    if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
        raise ShotQueryError("shot_query_rejected", "native shot query returned an invalid job id")
    started = _monotonic_ms()
    polls = 0
    while _elapsed_ms(started) < timeout_ms:
        job = native.shot_recording_job(job_id)
        if not isinstance(job, dict):
            raise ShotQueryError("shot_query_invalid_result", "native shot query returned an invalid receipt")
        polls += 1
        state = job.get("state")
        if state == "completed":
            if job.get("kind") != "shot":
                raise ShotQueryError("shot_query_invalid_result", "native recording query returned the wrong job kind")
            length = job.get("length")
            if isinstance(length, bool) or not isinstance(length, int) or \
                    not 1 <= length <= MAX_SHOT_RECORDING_PAGE_BYTES:
                raise ShotQueryError("shot_query_invalid_result", "native recording page length is invalid")
            _record_shot_job_timing(profile, job, polls, _elapsed_ms(started))
            return job
        if state == "failed":
            message = job.get("error") or "stored shot query failed"
            if message == "shot does not exist":
                raise ShotQueryError("shot_not_found", message, 404)
            raise ShotQueryError("shot_query_failed", "stored shot query failed")
        if state not in ("queued", "running"):
            raise ShotQueryError("shot_query_invalid_state", "native shot query returned an invalid state")
        remaining = timeout_ms - _elapsed_ms(started)
        await _sleep_ms(min(10, max(1, remaining)))
    raise ShotQueryError("shot_query_timeout", "stored recording timed out", 504)


async def _shot_query_response(writer, native, operation, args, flow_debug_batch=False):
    try:
        _require_shot_store(native)
        receipt = getattr(native, operation)(*args)
        value = await _wait_shot_job(native, receipt)
        if flow_debug_batch:
            # Up to 32 records per HTTP response. Each storage job still reads
            # at most four and yields to the controller while the SD card is busy.
            shot_id, _, limit = args
            for _ in range(7):
                if value["eof"]:
                    break
                offset = value["next_offset"]
                receipt = native.shot_flow_debug_page(shot_id, offset, limit)
                page = await _wait_shot_job(native, receipt)
                if page["shot_id"] != shot_id or page["offset"] != offset:
                    raise ShotQueryError("shot_query_invalid_result", "flow capture page changed")
                value["records"].extend(page["records"])
                value["next_offset"] = page["next_offset"]
                value["eof"] = page["eof"]
    except ShotQueryError as exc:
        await _reply(writer, exc.status, _error(exc.code, exc))
    except Exception as exc:
        code = getattr(exc, "code", "shot_query_failed")
        invalid_codes = ("invalid_shot_page", "invalid_shot_statistics_page",
                         "invalid_shot_sample_page",
                         "invalid_flow_debug_page", "invalid_recipe_id")
        if code in invalid_codes:
            messages = {"invalid_shot_page": "shot page bounds are invalid",
                        "invalid_shot_statistics_page":
                            "shot statistics page bounds are invalid",
                        "invalid_shot_sample_page": "shot sample page bounds are invalid",
                        "invalid_flow_debug_page": "flow debug page bounds are invalid",
                        "invalid_recipe_id": "shot id is invalid"}
            await _reply(writer, 400, _error(code, messages[code]))
        else:
            await _reply(writer, 503,
                         _error("shot_query_failed", "stored shot query is unavailable"))
    else:
        await _reply(writer, 200, value)


async def _shot_recording_response(writer, native, shot_id,
                                   include_diagnostics=False,
                                   accept_encoding="", columns=False, server=None,
                                   history=False):
    """Stream one complete machine, scale and pressure recording in bounded pages."""
    started = _monotonic_ms()
    profile = None
    if include_diagnostics:
        profile = {"native_jobs": 0, "native_job_polls": 0,
                   "native_wait_ms": 0, "storage_queue_us": 0,
                   "sqlite_us": 0, "c_json_us": 0,
                   "payload_copy_us": 0, "payload_read_ms": 0,
                   "python_json_encode_ms": 0, "writer_drain_ms": 0,
                   "compression_ms": 0, "compressed_bytes": 0,
                   "compression_buffer_high_water_bytes": 0,
                   "compression_batches": 0,
                   "compression_batch_max_bytes": 0,
                   "wire_body_bytes": 0,
                   "sample_pages": 0, "scale_event_pages": 0,
                   "pressure_event_pages": 0,
                   "sample_count": 0, "scale_event_count": 0,
                   "pressure_event_count": 0,
                   "response_body_bytes": 0, "operations": {}}

    gzip_stream = None
    gzip_buffer = None
    gzip_enabled = False
    gzip_pending = []
    gzip_pending_bytes = 0

    no_receipt = object()

    def submit(operation, args):
        remaining = SHOT_RECORDING_TIMEOUT_MS - _elapsed_ms(started)
        if remaining <= 0:
            raise ShotQueryError("shot_query_timeout", "stored recording timed out", 504)
        receipt = getattr(native, operation)(*args)
        if profile is not None:
            profile["native_jobs"] += 1
            profile["operations"][operation] = \
                profile["operations"].get(operation, 0) + 1
        return receipt

    def recording_page_args(offset, limit):
        args = (shot_id, offset, limit)
        return args + (True,) if columns else args

    async def query(operation, args, raw=False, receipt=no_receipt):
        remaining = SHOT_RECORDING_TIMEOUT_MS - _elapsed_ms(started)
        if remaining <= 0:
            raise ShotQueryError("shot_query_timeout", "stored recording timed out", 504)
        if receipt is no_receipt:
            receipt = submit(operation, args)
        if raw:
            return await _wait_recording_job(native, receipt, remaining, profile)
        return await _wait_shot_job(native, receipt, remaining, profile)

    def page_bounds(page, offset, limit):
        next_offset, eof, length = (page.get("next_offset"), page.get("eof"),
                                    page.get("length"))
        if isinstance(next_offset, bool) or not isinstance(next_offset, int) or \
                not offset <= next_offset <= offset + limit or \
                not isinstance(eof, bool) or \
                isinstance(length, bool) or not isinstance(length, int) or \
                not 1 <= length <= MAX_SHOT_RECORDING_PAGE_BYTES or \
                not eof and next_offset == offset:
            raise ShotQueryError("shot_query_invalid_result",
                                 "stored recording returned an invalid page")
        return next_offset - offset, next_offset, eof, length

    pending = []
    pending_bytes = 0

    async def drain():
        tick = _monotonic_ms()
        await wait_for(writer.drain(), WRITE_TIMEOUT_MS)
        if profile is not None:
            profile["writer_drain_ms"] += _elapsed_ms(tick)

    async def send_gzip_batch(final=False):
        nonlocal gzip_pending_bytes
        wrote = False
        if gzip_pending_bytes:
            writer.write(("%x\r\n" % gzip_pending_bytes).encode())
            for payload in gzip_pending:
                writer.write(payload)
            writer.write(b"\r\n")
            if profile is not None:
                profile["wire_body_bytes"] += gzip_pending_bytes
                profile["compression_batches"] += 1
                profile["compression_batch_max_bytes"] = max(
                    profile["compression_batch_max_bytes"],
                    gzip_pending_bytes)
            wrote = True
        if final:
            writer.write(b"0\r\n\r\n")
            wrote = True
        if wrote:
            await drain()
        del gzip_pending[:]
        gzip_pending_bytes = 0

    async def flush(final=False):
        nonlocal pending_bytes, gzip_pending_bytes
        body = b"".join(pending)
        if gzip_stream is not None:
            if body:
                tick = _monotonic_ms()
                gzip_stream.write(body)
                if profile is not None:
                    profile["compression_ms"] += _elapsed_ms(tick)
            if final:
                tick = _monotonic_ms()
                gzip_stream.close()
                if profile is not None:
                    profile["compression_ms"] += _elapsed_ms(tick)
            compressed_length = gzip_buffer.tell()
            gzip_buffer.seek(0)
            compressed = gzip_buffer.read(compressed_length)
            gzip_buffer.seek(0)
            if compressed:
                if len(compressed) > SHOT_RECORDING_GZIP_BATCH_MAX_BYTES:
                    raise ShotQueryError(
                        "shot_query_invalid_result",
                        "compressed recording page exceeds its output bound")
                if gzip_pending_bytes + len(compressed) > \
                        SHOT_RECORDING_GZIP_BATCH_MAX_BYTES:
                    await send_gzip_batch()
                gzip_pending.append(compressed)
                gzip_pending_bytes += len(compressed)
                if profile is not None:
                    profile["compressed_bytes"] += len(compressed)
                    profile["compression_buffer_high_water_bytes"] = max(
                        profile["compression_buffer_high_water_bytes"],
                        gzip_pending_bytes)
        elif body:
            frame = ("%x\r\n" % len(body)).encode() + body + b"\r\n"
            if profile is not None:
                profile["wire_body_bytes"] += len(body)
        else:
            frame = b""
        if gzip_stream is not None:
            if final or gzip_pending_bytes >= SHOT_RECORDING_GZIP_BATCH_BYTES:
                await send_gzip_batch(final)
        else:
            if final:
                frame += b"0\r\n\r\n"
            writer.write(frame)
            await drain()
        del pending[:]
        pending_bytes = 0

    async def chunk(body, atomic=False):
        nonlocal pending_bytes
        if isinstance(body, str):
            body = body.encode()
        if pending_bytes + len(body) > SHOT_RECORDING_BUFFER_BYTES:
            if atomic:
                raise ShotQueryError("shot_query_invalid_result",
                                     "recording page exceeds the stream buffer")
            await flush()
        pending.append(body)
        pending_bytes += len(body)
        if profile is not None:
            profile["response_body_bytes"] += len(body)

    async def make_room_for_recording_page():
        if pending_bytes and pending_bytes + MAX_SHOT_RECORDING_PAGE_BYTES + 256 > \
                SHOT_RECORDING_BUFFER_BYTES:
            await flush()

    def record_error(exc, section):
        value = _error(exc.code, exc)["error"]
        value["section"] = section
        return value

    def record_exception(exc, section):
        if isinstance(exc, ShotQueryError):
            return record_error(exc, section)
        if server is not None:
            server.last_error = "recording %s: %s" % (
                type(exc).__name__, str(exc)[:160])
        return record_error(ShotQueryError(
            "shot_query_failed", "stored recording is unavailable"), section)

    async def stream_page_items(page, offset, next_offset, eof, length,
                                section_count, columnar=False):
        nonlocal pending_bytes
        job_id = page.get("id")
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
            raise ShotQueryError("shot_query_invalid_result",
                                 "stored recording page has no job identity")
        if pending_bytes + length + 256 > SHOT_RECORDING_BUFFER_BYTES:
            raise ShotQueryError("shot_query_invalid_result",
                                 "recording page does not fit the bounded stream buffer")
        pending_start = len(pending)
        pending_bytes_start = pending_bytes
        response_bytes_start = profile["response_body_bytes"] \
            if profile is not None else 0
        end = next_offset
        prefix = (b'{"offset":' + str(offset).encode() +
                  b',"next_offset":' + str(end).encode() +
                  b',"eof":' + (b"true" if eof else b"false") +
                  b',"items":[')
        cursor = 0
        first = True
        try:
            while cursor < length:
                tick = _monotonic_ms()
                payload = native.shot_recording_job_payload(job_id, cursor)
                if profile is not None:
                    profile["payload_read_ms"] += _elapsed_ms(tick)
                expected = min(MAX_SHOT_RECORDING_CHUNK_BYTES, length - cursor)
                if not isinstance(payload, bytes) or len(payload) != expected:
                    raise ShotQueryError("shot_query_invalid_result",
                                         "stored recording payload chunk is invalid")
                if first:
                    if not payload.startswith(prefix):
                        raise ShotQueryError("shot_query_invalid_result",
                                             "stored recording page envelope is invalid")
                    content = payload[len(prefix):]
                    first = False
                else:
                    content = payload
                final = cursor + len(payload) == length
                if final:
                    if not content.endswith(b"]}"):
                        raise ShotQueryError("shot_query_invalid_result",
                                             "stored recording page terminator is invalid")
                    content = content[:-2]
                if content:
                    if section_count == 0 and cursor == 0:
                        expected_item = b"[" if columnar else b"{"
                        if not content.startswith(expected_item):
                            raise ShotQueryError("shot_query_invalid_result",
                                                 "stored recording item is invalid")
                    elif cursor == 0:
                        await chunk(b",", atomic=True)
                    await chunk(content, atomic=True)
                cursor += len(payload)
            if first:
                raise ShotQueryError("shot_query_invalid_result",
                                     "stored recording page is empty")
        except BaseException:
            del pending[pending_start:]
            pending_bytes = pending_bytes_start
            if profile is not None:
                profile["response_body_bytes"] = response_bytes_start
            raise

    try:
        _require_shot_store(native)
        detail = await query("shot_detail", (shot_id,))
        if detail.get("id") != shot_id:
            raise ShotQueryError("shot_query_invalid_result",
                                 "stored recording returned the wrong shot")
    except ShotQueryError as exc:
        await _reply(writer, exc.status, _error(exc.code, exc))
        return
    except Exception as exc:
        if server is not None:
            server.last_error = "recording %s: %s" % (type(exc).__name__, str(exc)[:160])
        await _reply(writer, 503,
                     _error("shot_query_failed", "stored recording is unavailable"))
        return

    sample_prefetch_receipt = no_receipt
    sample_prefetch_error = None
    recording_page_limit = MAX_SHOT_RECORDING_COLUMNS_PAGE_ITEMS if columns else \
        MAX_SHOT_RECORDING_PAGE_ITEMS
    first_sample_limit = min(recording_page_limit,
                             MAX_SHOT_QUERY_OFFSET)
    try:
        sample_prefetch_receipt = submit("shot_recording_samples",
            recording_page_args(0, first_sample_limit))
    except Exception as exc:
        sample_prefetch_error = exc
    scale_prefetch_receipt = no_receipt
    scale_prefetch_error = None

    # Matched device median: columns identity beat gzip (1.525s vs 1.914s).
    if not columns and _accepts_gzip(accept_encoding):
        tick = _monotonic_ms()
        try:
            import deflate
            try:
                import io
            except ImportError:
                import uio as io
            gzip_buffer = io.BytesIO()
            # Matched device page probe: wbits=9 took100ms/2212B versus
            # wbits=12 at454ms/2029B; prefer the faster bounded tradeoff.
            gzip_stream = deflate.DeflateIO(
                gzip_buffer, deflate.GZIP, 9, False)
            if not callable(getattr(gzip_stream, "write", None)):
                raise ValueError("DeflateIO compression is unavailable")
            gzip_enabled = True
        except Exception:
            gzip_stream = None
            gzip_buffer = None
        if profile is not None:
            profile["compression_ms"] += _elapsed_ms(tick)

    headers = ("HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n"
               "Transfer-Encoding: chunked\r\nConnection: close\r\nCache-Control: no-store\r\n" +
               "Vary: Accept-Encoding\r\n" +
               ("Content-Encoding: gzip\r\n" if gzip_enabled else "") +
               "\r\n".join(_CORS) + "\r\n\r\n")
    writer.write(headers.encode())
    encode_started = _monotonic_ms()
    detail_json = json.dumps(detail)
    if profile is not None:
        profile["python_json_encode_ms"] += _elapsed_ms(encode_started)
    if columns:
        await chunk('{"format":"columns-v1","shot":' + detail_json +
            ',"samples":{"columns":' +
            json.dumps(list(SHOT_RECORDING_SAMPLE_COLUMNS)) +
            ',"offset":0,"items":[')
    else:
        await chunk('{"shot":' + detail_json +
                    ',"samples":{"offset":0,"items":[')
    await flush()
    if profile is not None:
        profile["header_body_elapsed_ms"] = _elapsed_ms(started)

    # Pending jobs yield in _wait_recording_job and output yields in drain();
    # ready pages do not need an additional zero-delay scheduling hop.
    sample_error = None
    sample_items = 0
    sample_pages = 0
    while True:
        limit = min(recording_page_limit,
                    MAX_SHOT_QUERY_OFFSET - sample_items)
        if limit < 1:
            sample_error = record_error(ShotQueryError(
                "shot_recording_limit", "stored recording exceeds sample limit"),
                "samples")
            break
        try:
            if sample_prefetch_error is not None:
                raise sample_prefetch_error
            receipt = sample_prefetch_receipt
            if receipt is no_receipt:
                receipt = submit("shot_recording_samples",
                    recording_page_args(sample_items, limit))
            sample_prefetch_receipt = no_receipt
            sample_prefetch_error = None
            await make_room_for_recording_page()
            sample_page = await query("shot_recording_samples",
                recording_page_args(sample_items, limit),
                raw=True, receipt=receipt)
            sample_pages += 1
            count, next_offset, eof, length = page_bounds(
                sample_page, sample_items, limit)

            next_sample_receipt = no_receipt
            next_sample_error = None
            if not eof:
                next_limit = min(recording_page_limit,
                                 MAX_SHOT_QUERY_OFFSET - next_offset)
                if next_limit > 0:
                    try:
                        next_sample_receipt = submit(
                            "shot_recording_samples",
                            recording_page_args(next_offset, next_limit))
                    except Exception as exc:
                        next_sample_error = exc
            elif scale_prefetch_receipt is no_receipt and \
                    scale_prefetch_error is None:
                first_scale_limit = min(recording_page_limit,
                                        MAX_SHOT_QUERY_OFFSET)
                try:
                    scale_prefetch_receipt = submit(
                        "shot_recording_scale_events",
                        recording_page_args(0, first_scale_limit))
                except Exception as exc:
                    scale_prefetch_error = exc

            await stream_page_items(sample_page, sample_items, next_offset,
                                    eof, length, sample_items, columns)
            sample_items = next_offset
            sample_eof = eof
            sample_prefetch_receipt = next_sample_receipt
            sample_prefetch_error = next_sample_error
        except ShotQueryError as exc:
            sample_error = record_error(exc, "samples")
            sample_eof = False
            break
        except Exception as exc:
            sample_error = record_exception(exc, "samples")
            sample_eof = False
            break
        if sample_eof:
            break
        if sample_items >= MAX_SHOT_QUERY_OFFSET:
            sample_error = record_error(ShotQueryError(
                "shot_recording_limit", "stored recording exceeds sample limit"),
                "samples")
            sample_eof = False
            break
    await chunk('],"next_offset":' + str(sample_items) +
                ',"eof":' + ("true" if sample_eof else "false") +
                ('},"scale_events":{"columns":' +
                 json.dumps({key: list(value) for key, value in
                             SHOT_RECORDING_SCALE_COLUMNS.items()}) +
                 ',"offset":0,"items":[' if columns else
                 '},"scale_events":{"offset":0,"items":['))

    scale_error = None
    scale_items = 0
    scale_pages = 0
    scale_eof = False
    while True:
        limit = min(recording_page_limit,
                    MAX_SHOT_QUERY_OFFSET - scale_items)
        if limit < 1:
            scale_error = record_error(ShotQueryError(
                "shot_recording_limit", "stored recording exceeds scale event limit"),
                "scale_events")
            break
        try:
            if scale_prefetch_error is not None:
                raise scale_prefetch_error
            receipt = scale_prefetch_receipt
            if receipt is no_receipt:
                receipt = submit("shot_recording_scale_events",
                                 recording_page_args(scale_items, limit))
            scale_prefetch_receipt = no_receipt
            scale_prefetch_error = None
            await make_room_for_recording_page()
            scale_page = await query("shot_recording_scale_events",
                recording_page_args(scale_items, limit),
                raw=True, receipt=receipt)
            scale_count, next_offset, eof, length = page_bounds(
                scale_page, scale_items, limit)
            scale_pages += 1

            next_scale_receipt = no_receipt
            next_scale_error = None
            if not eof:
                next_limit = min(recording_page_limit,
                                 MAX_SHOT_QUERY_OFFSET - next_offset)
                if next_limit > 0:
                    try:
                        next_scale_receipt = submit(
                            "shot_recording_scale_events",
                            recording_page_args(next_offset, next_limit))
                    except Exception as exc:
                        next_scale_error = exc

            await stream_page_items(scale_page, scale_items, next_offset,
                                    eof, length, scale_items, columns)
            scale_items = next_offset
            scale_eof = eof
            scale_prefetch_receipt = next_scale_receipt
            scale_prefetch_error = next_scale_error
        except ShotQueryError as exc:
            scale_error = record_error(exc, "scale_events")
            scale_eof = False
            break
        except Exception as exc:
            scale_error = record_exception(exc, "scale_events")
            scale_eof = False
            break
        if scale_eof:
            break
    await chunk('],"next_offset":' + str(scale_items) +
                ',"eof":' + ("true" if scale_eof else "false") +
                ('},"pressure_events":{"columns":' +
                 json.dumps({key: list(value) for key, value in
                             SHOT_RECORDING_PRESSURE_COLUMNS.items()}) +
                 ',"offset":0,"items":[' if columns else
                 '},"pressure_events":{"offset":0,"items":['))

    pressure_error = None
    pressure_items = 0
    pressure_pages = 0
    pressure_eof = False
    while True:
        limit = min(recording_page_limit,
                    MAX_SHOT_QUERY_OFFSET - pressure_items)
        if limit < 1:
            pressure_error = record_error(ShotQueryError(
                "shot_recording_limit",
                "stored recording exceeds pressure event limit"),
                "pressure_events")
            break
        try:
            args = recording_page_args(pressure_items, limit)
            receipt = submit("shot_recording_pressure_events", args)
            await make_room_for_recording_page()
            pressure_page = await query("shot_recording_pressure_events",
                args, raw=True, receipt=receipt)
            count, next_offset, eof, length = page_bounds(
                pressure_page, pressure_items, limit)
            pressure_pages += 1
            await stream_page_items(pressure_page, pressure_items, next_offset,
                                    eof, length, pressure_items, columns)
            pressure_items = next_offset
            pressure_eof = eof
        except ShotQueryError as exc:
            pressure_error = record_error(exc, "pressure_events")
            pressure_eof = False
            break
        except Exception as exc:
            pressure_error = record_exception(exc, "pressure_events")
            pressure_eof = False
            break
        if pressure_eof:
            break
    error = sample_error or scale_error or pressure_error
    await chunk('],"next_offset":' + str(pressure_items) +
                ',"eof":' + ("true" if pressure_eof else "false") +
                '},"error":' + json.dumps(error))
    if columns:
        await chunk(',"thermal_samples":{"columns":' +
                    json.dumps(list(SHOT_RECORDING_THERMAL_COLUMNS)) +
                    ',"offset":0,"items":[')
        thermal_items = 0
        thermal_eof = False
        thermal_error = None
        while not thermal_eof:
            limit = min(recording_page_limit,
                        MAX_SHOT_QUERY_OFFSET - thermal_items)
            try:
                args = (shot_id, thermal_items, limit, True, True)
                if history:
                    args += (True,)
                receipt = submit("shot_recording_samples", args)
                await make_room_for_recording_page()
                page = await query("shot_recording_samples", args,
                                   raw=True, receipt=receipt)
                count, next_offset, eof, length = page_bounds(
                    page, thermal_items, limit)
                await stream_page_items(page, thermal_items, next_offset,
                                        eof, length, thermal_items, True)
                thermal_items = next_offset
                thermal_eof = eof
            except Exception as exc:
                thermal_error = record_exception(exc, "thermal_samples")
                break
        await chunk('],"next_offset":' + str(thermal_items) +
                    ',"eof":' + ("true" if thermal_eof else "false") +
                    ',"error":' + json.dumps(thermal_error) + '}')
    if history:
        # Use the immutable revision from this recording. Keep the ordinary
        # columns endpoint complete for analysis and raw downloads.
        await chunk(',"view":"history"')
        recipe = detail.get("recipe") or {}
        if recipe.get("profile_kind") == "stages":
            stages = None
            recipe_id = detail.get("recipe_id")
            revision = detail.get("recipe_revision")
            if recipe_id and type(revision) is int and revision > 0:
                try:
                    pinned = await query("recipe_detail", (recipe_id, revision))
                    if pinned.get("id") == recipe_id and pinned.get("revision") == revision:
                        stages = pinned["profile"]["definition"]["stages"]
                except Exception:
                    # Preserve the recorded stage trace if the revision is unavailable.
                    stages = None
            await chunk(',"stage_definitions":' + json.dumps(stages))
    if profile is not None:
        profile["sample_pages"] = sample_pages
        profile["scale_event_pages"] = scale_pages
        profile["pressure_event_pages"] = pressure_pages
        profile["sample_count"] = sample_items
        profile["scale_event_count"] = scale_items
        profile["pressure_event_count"] = pressure_items
        profile["total_elapsed_ms"] = _elapsed_ms(started)
        profile_json = json.dumps(profile)
        await chunk(',"diagnostics":' + profile_json)
    await chunk('}')
    await flush(final=True)
