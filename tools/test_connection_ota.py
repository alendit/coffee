"""OTA HTTP contract, native body handoff, and borrowed-socket lifetime."""
import asyncio
import gzip
import json
import random
import unittest
import zlib
from types import SimpleNamespace
from unittest import mock
from firmware import (connection, connection_core, connection_shots,
                      connection_waits, connection_routes_machine,
                      connection_routes_shots, connection_routes_control,
                      connection_routes_workspace, connection_routes_config,
                      connection_routes_ops, ota_upload, http_server)
from firmware import machine_power
from firmware.native_transport import NativeTransport
from firmware.brew_temperature import DEFAULT_TARGET_FLOW_SETTINGS

_REPLY_OWNERS = (connection, connection_core, connection_shots,
                 connection_routes_machine, connection_routes_shots,
                 connection_routes_control, connection_routes_workspace,
                 connection_routes_config, connection_routes_ops)


def _patch_route_replies(test_case, reply):
    for owner in _REPLY_OWNERS:
        patch = mock.patch.object(owner, "_reply", reply)
        patch.start()
        test_case.addCleanup(patch.stop)

class Request:
    def __init__(self, method, path, headers=None):
        self.method, self.path, self.headers = method, path, headers or {}

class Stream(http_server.HTTPStream):
    sockets = {}
    def __init__(self, payload):
        self.payload, self.reads = payload, []
        self.fd = len(self.sockets) + 1
        self.sockets[self.fd] = self
        self.reader = type('Reader', (), {'s': self})()
        self.buffer = b''
    def fileno(self):
        return self.fd
    async def readexactly(self, length):
        self.reads.append(length)
        if len(self.payload) < length:
            raise EOFError()
        result, self.payload = self.payload[:length], self.payload[length:]
        return result

class Native:
    def __init__(self):
        self.calls, self.jobs = [], {}
        self.transaction_id, self.size, self.received = 'a' * 64, 1024 * 1024, 0
        self.fail = False
        self.backend = 'legacy'
        self.state = 'receiving'
        self.poc = {'lookup': 'absent'}
    def ota_upload_begin(self, *args):
        self.calls.append(('begin', args))
        return {'state': 'receiving'}
    def ota_upload_stream(self, tx, offset, fd, prefix, length):
        stream = Stream.sockets[fd]
        self.calls.append(('stream', tx, offset, prefix, length))
        payload = prefix + stream.payload
        stream.reads.append(length - len(prefix))
        job_id = len(self.jobs) + 1
        self.jobs[job_id] = {'polls': 0, 'end': offset + length,
                            'error': self.fail or len(payload) < length}
        return {'state': 'queued', 'job_id': job_id}
    def job(self, job_id):
        job = self.jobs[job_id]
        job['polls'] += 1
        if job['polls'] == 1:
            return {'state': 'running'}
        if job['error']:
            return {'state': 'failed', 'error': 'stream failed'}
        self.received = job['end']
        return {'state': 'completed'}
    def ota_status(self, *args):
        status = {'transaction_id': self.transaction_id, 'received': self.received,
                  'size': self.size, 'state': self.state,
                  'sha256': self.transaction_id, 'release_id': 'b' * 64}
        if self.backend == 'dual_slot':
            status.update(backend=self.backend,
                          generation=self.poc.get('generation', 1), slot=1)
        return status
    def usb_ota_poc_status(self):
        return dict(self.poc)
    def usb_ota_poc_http_receive_begin(self, machine_off, size, sha256, release_id):
        self.calls.append(('poc-begin', machine_off, size, sha256, release_id))
        self.backend = 'dual_slot'
        self.transaction_id, self.size, self.received = sha256, size, 0
        self.state = 'receiving'
        self.poc = {'lookup': 'present', 'state': 'GOOD', 'generation': 2,
                    'good_slot': 0, 'slots': [
                        {'size': 10, 'sha256': 'c' * 64, 'release_id': 'd' * 64},
                        {'size': 0, 'sha256': None, 'release_id': None}]}
        return self.ota_status(sha256)
    def usb_ota_poc_http_receive_stream(self, tx, offset, fd, prefix, length):
        self.calls.append(('poc-stream', tx, offset, prefix, length))
        return self.ota_upload_stream(tx, offset, fd, prefix, length)
    def usb_ota_poc_http_receive_complete(self, tx):
        self.calls.append(('poc-complete', tx))
        self.state = 'staged'
        self.poc['state'] = 'READY'
        self.poc['generation'] += 1
        self.poc['slots'][1] = {'size': self.size, 'sha256': tx,
                                'release_id': 'b' * 64}
        return dict(self.ota_status(tx), state='staged', received=self.size,
                    generation=self.poc['generation'], slot=1)
    def usb_ota_poc_http_receive_abort(self, tx):
        self.calls.append(('poc-abort', tx))
        self.backend = 'dual_slot'
        self.poc['state'] = 'GOOD'
        self.received = 0
        self.state = 'idle'
        return True
    def usb_ota_poc_activate_expected(self, *args):
        self.calls.append(('poc-activate', args))
        return {'state': 'queued', 'job_id': 9}
    def ota_upload_complete(self, *args):
        self.calls.append(('complete', args))
        return {'state': 'verifying'}

class ShotNative:
    def __init__(self):
        self.calls, self.jobs, self.next_id = [], {}, 1
        self.polls = {}
        self.failure = None
        self.pending = False
        self.recording_items = {"samples": [], "scale_events": []}
        self.recording_payloads, self.recording_meta = {}, {}
        self.recording_failures = set()
        self.recording_payload_failure = None
        self.recording_timeline = []
        self.recording_format_requests = []
        self.page_items = []
    def _submit(self, operation, args, value):
        self.calls.append((operation, args))
        job_id = self.next_id
        self.next_id += 1
        self.jobs[job_id] = value
        return {'job_id': job_id, 'state': 'queued'}
    def shot_page(self, offset, limit):
        items = self.page_items[offset:offset + limit]
        next_offset = offset + len(items)
        return self._submit('page', (offset, limit),
                            {'offset': offset, 'next_offset': next_offset,
                             'eof': next_offset >= len(self.page_items),
                             'items': items})
    def shot_statistics_page(self, *args):
        item = {'id': 'shot-1', 'start_utc_us': 1760000000000000,
                'recipe_id': 'espresso', 'recipe_revision': 2,
                'recipe_name': 'Saved revision', 'dry_dose_g': None,
                'final_yield_cg': 0}
        return self._submit('statistics', args, {
            'snapshot_rowid': 7, 'items': [item],
            'next_cursor': {'start_utc_us': item['start_utc_us'],
                            'id': item['id']}})
    def shot_detail(self, shot_id):
        return self._submit('detail', (shot_id,), {'id': shot_id, 'status': 'completed'})
    def shot_samples(self, shot_id, offset, limit):
        return self._submit('samples', (shot_id, offset, limit),
                            {'offset': offset, 'next_offset': offset,
                             'eof': True, 'items': []})
    def shot_scale_events(self, shot_id, offset, limit):
        return self._submit('scale_events', (shot_id, offset, limit),
                            {'offset': offset, 'next_offset': offset,
                             'eof': True, 'items': []})
    def shot_pressure_events(self, shot_id, offset, limit):
        return self._submit('pressure_events', (shot_id, offset, limit),
                            {'offset': offset, 'next_offset': offset + 1,
                             'eof': True, 'items': [{'kind': 'quality',
                             'reason': 'i2c_error', 'i2c_operation': 'read_conversion',
                             'i2c_error_code': 0x107}]})
    def _recording_page(self, operation, shot_id, offset, limit, section,
                        columns=False):
        section_items = self.recording_items.get(section, [])
        items = section_items[offset:offset + limit]
        next_offset = offset + len(items)
        if columns:
            schema = {
                "samples": connection.SHOT_RECORDING_SAMPLE_COLUMNS,
                "thermal_samples": connection.SHOT_RECORDING_THERMAL_COLUMNS,
                "scale_events": connection.SHOT_RECORDING_SCALE_COLUMNS,
                "pressure_events": connection.SHOT_RECORDING_PRESSURE_COLUMNS,
            }[section]
            if section in ("samples", "thermal_samples"):
                items = [[item.get(column) for column in schema]
                         for item in items]
            else:
                items = [[item.get("kind")] +
                         [item.get(column) for column in schema[item.get("kind")]]
                         for item in items]
        page = {'offset': offset, 'next_offset': next_offset,
                'eof': next_offset >= len(section_items),
                'items': items}
        receipt = self._submit(operation, (shot_id, offset, limit), None)
        job_id = receipt['job_id']
        self.recording_timeline.append(
            ("submit", operation, offset, job_id))
        self.recording_payloads[job_id] = json.dumps(
            page, separators=(',', ':')).encode('utf-8')
        self.recording_meta[job_id] = page
        failure = self.recording_payload_failure
        if failure is not None and failure[:2] == (operation, offset):
            self.recording_failures.add((job_id, failure[2]))
        return receipt
    def shot_recording_samples(self, shot_id, offset, limit, columns=False,
                               thermal=False, history=False):
        if thermal:
            self.thermal_history = history
        section = 'thermal_samples' if thermal else 'samples'
        self.recording_format_requests.append((section, columns))
        return self._recording_page('recording_samples', shot_id, offset,
                                    limit, section, columns)
    def shot_recording_scale_events(self, shot_id, offset, limit, columns=False):
        self.recording_format_requests.append(("scale_events", columns))
        return self._recording_page('recording_scale_events', shot_id, offset,
                                    limit, 'scale_events', columns)
    def shot_recording_pressure_events(self, shot_id, offset, limit, columns=False):
        return self._recording_page('recording_pressure_events', shot_id, offset,
                                    limit, 'pressure_events', columns)
    def shot_recording_job(self, job_id):
        if job_id in self.recording_failures:
            return {'id': job_id, 'kind': 'shot', 'state': 'failed',
                    'error': 'scale page unavailable'}
        if self.failure:
            return {'id': job_id, 'kind': 'shot', 'state': 'failed',
                    'error': self.failure}
        if self.pending:
            return {'id': job_id, 'kind': 'shot', 'state': 'queued'}
        polls = self.polls.get(job_id, 0) + 1
        self.polls[job_id] = polls
        if polls == 1:
            return {'id': job_id, 'kind': 'shot', 'state': 'queued'}
        page = self.recording_meta[job_id]
        return {'id': job_id, 'kind': 'shot', 'state': 'completed',
                'bytes': b'', 'length': len(self.recording_payloads[job_id]),
                'next_offset': page['next_offset'], 'eof': page['eof'],
                'storage_queue_us': 1000, 'sqlite_us': 2000,
                'c_json_us': 3000, 'payload_copy_us': 400}
    def shot_recording_job_payload(self, job_id, offset):
        self.recording_timeline.append(("payload", job_id, offset))
        if (job_id, offset) in self.recording_failures:
            raise OSError('injected recording payload read failure')
        return self.recording_payloads[job_id][offset:offset + 4096]
    def shot_health(self):
        return {"shot_store_state": "ready", "shot_store_error": None,
                "shot_admission_dropped": 0}
    def shot_live_summary(self): return {"phase": "idle"}
    def shot_job(self, job_id):
        if self.failure:
            return {'id': job_id, 'state': 'failed', 'error': self.failure}
        if self.pending:
            return {'id': job_id, 'state': 'queued'}
        polls = self.polls.get(job_id, 0) + 1
        self.polls[job_id] = polls
        if polls == 1:
            return {'id': job_id, 'state': 'queued'}
        return {'id': job_id, 'state': 'completed', 'value': self.jobs[job_id]}

class OtaConnectionTests(unittest.TestCase):
    def setUp(self):
        self.native, self.replies = Native(), []
        ota_upload._ACTIVE = False
        Stream.sockets.clear()
        async def reply(writer, status, value):
            self.replies.append((status, value))
        _patch_route_replies(self, reply)
    def request(self, length, offset=0, token=True):
        return Request('PUT', '/v1/ota/uploads/%s/chunk' % self.native.transaction_id,
                       {'authorization': 'Bearer secret-token' if token else 'bad',
                        'content-length': str(length), 'x-ota-offset': str(offset)})
    def run_request(self, request, payload=b'', prefix=b'', native=None):
        stream = Stream(payload); stream.buffer = prefix
        asyncio.run(connection._application(request, stream, object(), 'secret-token',
                                            native or self.native,
                                            lambda: {}, None))
        return stream
    def json_request(self, method, path, body, native=None):
        payload = json.dumps(body, separators=(',', ':')).encode()
        request = Request(method, path, {
            'authorization': 'Bearer secret-token',
            'content-type': 'application/json',
            'content-length': str(len(payload)),
        })
        self.run_request(request, payload, native=native)
        return self.replies[-1]
    def run_shot_request(self, path, native=None, token=False):
        native = native or ShotNative()
        request = Request('GET', path, {'authorization': 'Bearer secret-token'} if token else {})
        async def no_sleep(_):
            return None
        with mock.patch.object(connection_shots, '_sleep_ms', no_sleep), \
                mock.patch.object(connection_waits, '_sleep_ms', no_sleep):
            asyncio.run(connection._application(request, Stream(b''), object(),
                'secret-token', native, lambda: {}, None))
        return native

    def run_recording_request(self, path, native, headers=None):
        class Writer:
            def __init__(self):
                self.parts, self.drains = [], 0
                self.response_headers, self.wire_body = {}, b''
                self.wire_chunk_sizes = []
                self.sleep_calls = []
            def write(self, value): self.parts.append(value)
            async def drain(self): self.drains += 1
        writer = Writer()
        request = Request('GET', path, headers or {})
        async def no_sleep(milliseconds):
            writer.sleep_calls.append(milliseconds)
        with mock.patch.object(connection_shots, '_sleep_ms', no_sleep), \
                mock.patch.object(connection_waits, '_sleep_ms', no_sleep):
            asyncio.run(connection._application(request, Stream(b''), writer,
                'secret-token', native, lambda: {}, None))
        raw = b''.join(writer.parts)
        response_head, body = raw.split(b'\r\n\r\n', 1)
        writer.response_headers = {
            line.split(b':', 1)[0].decode().lower():
                line.split(b':', 1)[1].strip().decode()
            for line in response_head.split(b'\r\n')[1:] if b':' in line}
        decoded = bytearray()
        while True:
            line, body = body.split(b'\r\n', 1)
            size = int(line, 16)
            if size == 0: break
            writer.wire_chunk_sizes.append(size)
            decoded.extend(body[:size])
            body = body[size + 2:]
        writer.wire_body = bytes(decoded)
        if writer.response_headers.get('content-encoding') == 'gzip':
            decoded = gzip.decompress(writer.wire_body)
        return writer, json.loads(bytes(decoded))

    def run_scale_request(self, method, path, scale_service, body=None,
                          token=False):
        payload = b"" if body is None else json.dumps(body).encode("utf-8")
        headers = {"content-length": str(len(payload))} if body is not None else {}
        if token:
            headers["authorization"] = "Bearer secret-token"
        request = Request(method, path, headers)
        asyncio.run(connection._application(request, Stream(payload), object(),
            "secret-token", self.native, lambda: {},
            scale_service=scale_service))
    def test_authentication_precedes_socket_handoff(self):
        stream = self.run_request(self.request(100, token=False), b'x' * 100)
        self.assertEqual(self.replies[-1][0], 401)
        self.assertEqual(stream.reads, [])
        self.assertEqual(self.native.calls, [])

    def test_scale_routes_are_typed_public_and_do_not_open_generic_workspace(self):
        class Scale:
            def __init__(self): self.calls = []; self.requests = []
            def action(self, runtime_id, client_id, request_id, action,
                       candidate_id=None, scan_generation=None):
                self.requests.append((runtime_id, client_id, request_id, action,
                                      candidate_id, scan_generation))
                if action not in ("start", "scan", "select", "tare"):
                    error = ValueError("unsupported scale action")
                    error.code = "invalid_action"
                    raise error
                if action == "select" and scan_generation != 9:
                    error = RuntimeError("stale selection")
                    error.code = "stale_candidate"
                    raise error
                self.calls.append((runtime_id, client_id, request_id, action,
                                   candidate_id, scan_generation))
                return {"state": "completed", "runtime_id": runtime_id,
                        "client_id": client_id, "request_id": request_id,
                        "action": action}
            def reconcile_action(self, runtime_id, client_id, request_id):
                return {"state": "completed", "runtime_id": runtime_id,
                        "client_id": client_id, "request_id": request_id,
                        "action": "tare"}

        scale = Scale()
        body = {"runtime_id": "runtime-test", "client_id": "client-a",
                "request_id": "request-a", "action": "start"}
        self.run_scale_request("POST", "/v1/scale/actions", scale, body)
        self.assertEqual(self.replies[-1][0], 200)
        self.assertEqual(self.replies[-1][1]["action"], "start")
        self.assertEqual(len(scale.calls), 1)

        smuggled = dict(body, code="return workspace.area('control')")
        self.run_scale_request("POST", "/v1/scale/actions", scale, smuggled)
        self.assertEqual(self.replies[-1][0], 400)
        self.assertEqual(len(scale.calls), 1)
        self.assertEqual(len(scale.requests), 1, "extra arbitrary fields never reach the scale adapter")
        unsupported = dict(body, action="workspace")
        self.run_scale_request("POST", "/v1/scale/actions", scale, unsupported)
        self.assertEqual(self.replies[-1][0], 400)
        self.assertEqual(len(scale.calls), 1, "another operation is rejected without execution")
        self.assertEqual(len(scale.requests), 2)

        selection = dict(body, request_id="request-b", action="select",
                         candidate_id=0, scan_generation=8)
        self.run_scale_request("POST", "/v1/scale/actions", scale, selection)
        self.assertEqual(self.replies[-1][0], 409)
        self.assertEqual(len(scale.calls), 1, "a stale candidate does not execute")
        reconcile_path = "/v1/scale/requests/request-a?client_id=client-a&runtime_id=runtime-test"
        self.run_scale_request("GET", reconcile_path, scale)
        self.assertEqual(self.replies[-1][0], 200)
        self.assertEqual(self.replies[-1][1]["action"], "tare")

        self.run_scale_request("POST", "/v1/workspace/requests", scale,
                               {"request_id": "x", "code": "1"})
        self.assertEqual(self.replies[-1][0], 401)
        self.assertEqual(len(scale.calls), 1)
        for generic_path in ("/v1/workspace/jobs/1",
                             "/v1/workspace/requests/request-a?runtime_id=runtime-test",
                             "/v1/workspace/results/result-a"):
            self.run_scale_request("GET", generic_path, scale)
            self.assertEqual(self.replies[-1][0], 401, generic_path)

    def test_dual_slot_begin_requires_machine_off_and_returns_sha_identity(self):
        digest = 'c' * 64
        self.native.poc = {'lookup': 'present', 'state': 'GOOD',
                           'generation': 1, 'good_slot': 0, 'slots': []}
        body = {'transaction_id': 'f' * 64, 'size': 20,
                'sha256': digest, 'release_id': 'b' * 64}
        code, _ = self.json_request('POST', '/v1/ota/uploads', body)
        self.assertEqual(code, 400)
        self.assertFalse(any(call[0] == 'poc-begin' for call in self.native.calls))

        body['machine_off'] = True
        code, receipt = self.json_request('POST', '/v1/ota/uploads', body)
        self.assertEqual(code, 202)
        self.assertEqual(receipt['backend'], 'dual_slot')
        self.assertEqual(receipt['transaction_id'], digest)
        self.assertEqual(self.native.calls[-1],
                         ('poc-begin', True, 20, digest, 'b' * 64))

    def test_dual_slot_chunks_and_complete_use_native_writer(self):
        digest = 'c' * 64
        self.native.poc = {'lookup': 'present', 'state': 'GOOD',
                           'generation': 1, 'good_slot': 0, 'slots': []}
        self.json_request('POST', '/v1/ota/uploads', {
            'transaction_id': 'f' * 64, 'size': 4, 'sha256': digest,
            'release_id': 'b' * 64, 'machine_off': True,
        })
        request = self.request(4)
        self.run_request(request, b'abcd')
        self.assertTrue(any(call[0] == 'poc-stream' for call in self.native.calls))
        self.assertEqual(self.replies[-1][1]['backend'], 'dual_slot')
        code, receipt = self.json_request(
            'POST', '/v1/ota/uploads/%s/complete' % digest, {})
        self.assertEqual(code, 202)
        self.assertEqual(receipt['state'], 'activating')
        self.assertTrue(any(call == ('poc-complete', digest)
                            for call in self.native.calls))
        self.assertEqual(self.native.calls[-1],
                         ('poc-activate', (True, 3, 1, 4, digest, 'b' * 64)))

    def test_dual_slot_http_flow_uses_real_native_transport_adapter(self):
        digest = 'c' * 64
        self.native.poc = {'lookup': 'present', 'state': 'GOOD',
                           'generation': 1, 'good_slot': 0, 'slots': []}
        transport = NativeTransport({}, 'a' * 64, 'runtime-test',
                                    native_driver=self.native)
        code, receipt = self.json_request('POST', '/v1/ota/uploads', {
            'transaction_id': 'f' * 64, 'size': 4, 'sha256': digest,
            'release_id': 'b' * 64, 'machine_off': True,
        }, native=transport)
        self.assertEqual(code, 202)
        self.assertEqual(receipt['transaction_id'], digest)

        self.run_request(self.request(4), b'abcd', native=transport)
        self.assertEqual(self.replies[-1][0], 202)
        self.assertTrue(any(call[0] == 'poc-stream'
                            for call in self.native.calls))

        code, ready = self.json_request(
            'POST', '/v1/ota/uploads/%s/complete' % digest, {}, native=transport)
        self.assertEqual(code, 202)
        self.assertEqual(ready['state'], 'activating')
        self.assertTrue(any(call[0] == 'poc-activate'
                            for call in self.native.calls))

    def test_dual_slot_activation_binds_expected_ready_generation(self):
        digest = 'c' * 64
        self.native.backend = 'dual_slot'
        self.native.transaction_id = digest
        self.native.state = 'staged'
        self.native.size = 4
        self.native.received = 4
        self.native.poc = {'lookup': 'present', 'state': 'READY',
                           'generation': 8, 'good_slot': 0, 'slots': [
                               {'size': 10, 'sha256': 'a' * 64, 'release_id': '1' * 64},
                               {'size': 4, 'sha256': digest, 'release_id': 'b' * 64}]}
        body = {'transaction_id': digest, 'machine_off': True,
                'expected_generation': 8, 'expected_slot': 1, 'size': 4,
                'sha256': digest, 'release_id': 'b' * 64}
        code, receipt = self.json_request('POST', '/v1/ota/activate', body)
        self.assertEqual(code, 202)
        self.assertEqual(receipt['state'], 'queued')
        self.assertEqual(self.native.calls[-1],
                         ('poc-activate', (True, 8, 1, 4, digest, 'b' * 64)))
        body['expected_generation'] = 7
        code, error = self.json_request('POST', '/v1/ota/activate', body)
        self.assertEqual(code, 409)
        self.assertEqual(error['error']['code'], 'ota_candidate_changed')
        self.assertEqual(sum(call[0] == 'poc-activate' for call in self.native.calls), 1)

    def test_dual_slot_corrupt_authority_never_falls_back_to_legacy(self):
        self.native.poc = {'lookup': 'corrupt'}
        code, error = self.json_request('POST', '/v1/ota/uploads', {
            'transaction_id': 'f' * 64, 'size': 20,
            'sha256': 'c' * 64, 'release_id': 'b' * 64,
            'machine_off': True,
        })
        self.assertEqual(code, 503)
        self.assertEqual(error['error']['code'], 'ota_authority_unavailable')
        self.assertFalse(any(call[0] == 'begin' for call in self.native.calls))

    def test_one_mib_is_one_native_handoff_with_prefetched_body(self):
        body = bytes(range(256)) * 4096
        stream = self.run_request(self.request(len(body)), body[237:], body[:237])
        self.assertEqual(self.replies[-1], (202, {'state': 'receiving', 'received': len(body),
                                                'bytes': len(body), 'durable': True}))
        self.assertEqual(stream.buffer, b'')
        self.assertEqual(len(self.native.jobs), 1)
        self.assertEqual(self.native.calls[0][3], body[:237])
    def test_bad_bounds_rejected_before_socket_handoff(self):
        for length, offset in [(1024 * 1024 + 1, 0), (12, 1), (0, 0)]:
            stream = self.run_request(self.request(length, offset), b'x')
            self.assertEqual(self.replies[-1][0], 400)
            self.assertEqual(stream.reads, [])
        self.assertEqual(self.native.calls, [])
    def test_failed_or_interrupted_body_is_not_acknowledged(self):
        self.native.backend = 'dual_slot'
        self.run_request(self.request(100), b'short')
        self.assertEqual(self.replies[-1][0], 503)
        self.assertEqual(self.native.received, 0)
        self.assertFalse(ota_upload.busy())
        self.native.fail = True
        self.run_request(self.request(100), b'x' * 100)
        self.assertEqual(self.replies[-1][0], 503)
        self.assertEqual(self.native.state, 'receiving')
        self.native.fail = False
        self.run_request(self.request(100), b'x' * 100)
        self.assertEqual(self.replies[-1][0], 202)
        self.assertEqual(self.native.received, 100)
    def test_cancellation_joins_native_reader_before_socket_release(self):
        async def run():
            sink = ota_upload.UploadSink(self.native, self.native.transaction_id, 0)
            receipt = sink.start(Stream(b'x').fd, b'', 1)
            async def cancelled_sleep(_):
                raise asyncio.CancelledError()
            with mock.patch.object(ota_upload, '_ota_sleep_ms', cancelled_sleep):
                with self.assertRaises(asyncio.CancelledError):
                    await sink.wait(receipt, 1)
            self.assertEqual(self.native.received, 1)
        asyncio.run(run())
    def test_concurrent_body_and_control_do_not_overlap(self):
        async def run():
            first, second = Stream(b'x'), Stream(b'x')
            begin = Request('POST', '/v1/ota/uploads', {'authorization': 'Bearer secret-token'})
            complete = Request('POST', '/v1/ota/uploads/%s/complete' % self.native.transaction_id,
                               {'authorization': 'Bearer secret-token'})
            await asyncio.gather(*[
                connection._application(r, s, object(), 'secret-token', self.native, lambda: {}, None)
                for r, s in [(self.request(1), first), (self.request(1), second),
                             (begin, Stream(b'')), (complete, Stream(b''))]])
        asyncio.run(run())
        self.assertEqual(sorted(s for s, _ in self.replies), [202, 400, 503, 503])
        self.assertEqual(len(self.native.calls), 1)

    def test_public_bounded_shot_reads_wait_for_native_jobs(self):
        native = self.run_shot_request('/v1/shots?offset=8&limit=4')
        self.assertEqual(self.replies[-1], (200,
            {'offset': 8, 'next_offset': 8, 'eof': True, 'items': []}))
        self.assertEqual(native.calls, [('page', (8, 4))])
        self.assertEqual(native.polls, {1: 2}, 'the handler polls its queued native query')
        native = self.run_shot_request('/v1/shots/shot-1')
        self.assertEqual(self.replies[-1], (200,
            {'id': 'shot-1', 'status': 'completed'}))
        self.assertEqual(native.calls, [('detail', ('shot-1',))])
        native = self.run_shot_request('/v1/shots/shot-1/samples?offset=16&limit=8')
        self.assertEqual(self.replies[-1], (200,
            {'offset': 16, 'next_offset': 16, 'eof': True, 'items': []}))
        self.assertEqual(native.calls, [('samples', ('shot-1', 16, 8))])
        native = self.run_shot_request(
            '/v1/shots/shot-1/scale-events?offset=16&limit=8')
        self.assertEqual(self.replies[-1], (200,
            {'offset': 16, 'next_offset': 16, 'eof': True, 'items': []}))
        self.assertEqual(native.calls, [('scale_events', ('shot-1', 16, 8))])
        native = self.run_shot_request(
            '/v1/shots/shot-1/pressure-events?offset=29&limit=1')
        self.assertEqual(self.replies[-1][0], 200)
        self.assertEqual(native.calls, [('pressure_events', ('shot-1', 29, 1))])
        self.assertEqual(self.replies[-1][1]['items'][0]['i2c_error_code'], 0x107)

    def test_shot_statistics_pages_use_the_public_route_and_fixed_cursor(self):
        from_utc_us = 1760000000000000
        to_utc_us = 1760604800000000
        path = ('/v1/shots/statistics?from_utc_us=%d&to_utc_us=%d&limit=2' %
                (from_utc_us, to_utc_us))
        native = self.run_shot_request(path)
        expected = {
            'snapshot_rowid': 7,
            'items': [{
                'id': 'shot-1', 'start_utc_us': 1760000000000000,
                'recipe_id': 'espresso', 'recipe_revision': 2,
                'recipe_name': 'Saved revision', 'dry_dose_g': None,
                'final_yield_cg': 0,
            }],
            'next_cursor': {
                'start_utc_us': 1760000000000000, 'id': 'shot-1',
            },
        }
        self.assertEqual(self.replies[-1], (200, expected))
        self.assertEqual(native.calls, [('statistics', (
            from_utc_us, to_utc_us, None, None, None, 2))])

        continuation = self.run_shot_request(
            '/v1/shots/statistics?from_utc_us=%d&to_utc_us=%d&'
            'snapshot_rowid=7&before_start_utc_us=1760000000000000&'
            'before_id=shot-1&limit=2' % (from_utc_us, to_utc_us))
        self.assertEqual(continuation.calls, [('statistics', (
            from_utc_us, to_utc_us, 7, 1760000000000000, 'shot-1', 2))])

    def test_public_review_preserves_zero_and_rejects_invalid_scores_before_storage(self):
        native = ShotNative()
        path = "/v1/shots/shot-1/review"
        native.shot_review = lambda *args: native._submit("review", args, {"revision": 1})
        body = dict(revision=0, overall=4.5, sweetness=0, smoothness=None,
                    acidity=5, notes="Crème\ncaramel")
        def put(value):
            payload = json.dumps(value).encode()
            self.run_request(Request("PUT", path, {"content-length": str(len(payload))}),
                             payload, native=native)
            return self.replies[-1][0]
        self.run_shot_request(path, native)
        self.assertEqual(put(body), 200)
        self.assertEqual(native.calls, [("review", ("shot-1",)), ("review",
            ("shot-1", 0, 9, 0, None, 10, body["notes"]))])
        for overrides in ({"overall": 0.25}, {"sweetness": True}, {"acidity": 6},
                          {"modifier": ["milk", "sugar"]}, {"modifier": "other"},
                          {"notes": "é" * 193}, {"notes": "\x00"}, {"revision": -1}):
            self.assertEqual(put(dict(body, **overrides)), 400)
        self.assertEqual(len(native.calls), 2)
        for choice in ("cappuccino", "americano", "milk", "sugar", None):
            self.assertEqual(put(dict(body, modifier=choice)), 200)
            self.assertEqual(native.calls[-1][1][-1], choice)
        native.failure = "shot review has changed"
        self.assertEqual(put(body), 409)

    def test_shot_statistics_query_rejects_incomplete_or_unbounded_pages(self):
        for path in (
                '/v1/shots/statistics?to_utc_us=20',
                '/v1/shots/statistics?from_utc_us=20&to_utc_us=20',
                '/v1/shots/statistics?from_utc_us=-1&to_utc_us=20',
                '/v1/shots/statistics?from_utc_us=0&to_utc_us=20&limit=9',
                '/v1/shots/statistics?from_utc_us=0&to_utc_us=20&'
                'snapshot_rowid=5&before_start_utc_us=10',
                '/v1/shots/statistics?from_utc_us=0&to_utc_us=20&'
                'snapshot_rowid=5&before_start_utc_us=10&before_id=Invalid'):
            native = self.run_shot_request(path)
            self.assertEqual(self.replies[-1][0], 400, path)
            self.assertEqual(native.calls, [], path)

    def test_shot_flow_debug_is_dedicated_bounded_and_shot_bound(self):
        class FlowDebugNative(ShotNative):
            size = 5
            def shot_flow_debug_page(self, shot_id, offset, limit):
                end = min(self.size, offset + limit)
                page = {"shot_id": shot_id, "offset": offset,
                        "next_offset": end, "eof": end == self.size,
                        "records": [{"sequence": sequence, "version": 1,
                                     "payload_hex": "00"} for sequence in range(offset, end)]}
                return self._submit("flow_debug_page",
                                    (shot_id, offset, limit), page)

        native = FlowDebugNative()
        path = "/v1/shots/shot-a/flow-debug?offset=4&limit=3"
        self.run_shot_request(path, native)
        expected = {"shot_id": "shot-a", "offset": 4,
                    "next_offset": 5, "eof": True,
                    "records": [{"sequence": 4, "version": 1,
                                 "payload_hex": "00"}]}
        self.assertEqual(self.replies[-1], (200, expected))
        self.assertEqual(native.calls,
            [("flow_debug_page", ("shot-a", 4, 3))])
        invalid = FlowDebugNative()
        self.run_shot_request("/v1/shots/shot-a/flow-debug?limit=5", invalid)
        self.assertEqual(self.replies[-1][0], 400)
        self.assertEqual(invalid.calls, [])

        native = FlowDebugNative()
        native.size = 41
        records = []
        for offset, end in ((0, 32), (32, 41)):
            self.run_shot_request("/v1/shots/shot-a/flow-debug?batch=1&limit=4&offset=" + str(offset), native)
            status, page = self.replies[-1]
            self.assertEqual((status, page["offset"], page["next_offset"], page["eof"]),
                             (200, offset, end, end == native.size))
            records.extend(row["sequence"] for row in page["records"])
        self.assertEqual(records, list(range(41)))
        self.assertEqual(native.calls, [("flow_debug_page", ("shot-a", offset, 4))
                                       for offset in range(0, 41, 4)])

    def test_shot_page_returns_native_timestamps_without_detail_reads(self):
        native = ShotNative()
        native.page_items = [
            {'id': 'shot-%d' % index,
             'start_utc_us': None if index == 3 else 1760000000000000 + index}
            for index in range(8)]

        self.run_shot_request('/v1/shots?offset=0&limit=8', native)

        self.assertEqual(self.replies[-1], (200, {
            'offset': 0, 'next_offset': 8, 'eof': True,
            'items': native.page_items,
        }))
        self.assertEqual(native.calls, [('page', (0, 8))])

    def test_recording_response_streams_complete_machine_and_scale_pages_once(self):
        native = ShotNative()
        native.recording_items = {
            "samples": [{"sample_index": index} for index in range(81)],
            "scale_events": [{"event_sequence": index + 1}
                             for index in range(81)]}
        writer, result = self.run_recording_request(
            '/v1/shots/shot-1/recording?profile=1', native)
        self.assertEqual(result["shot"]["id"], "shot-1")
        self.assertEqual(len(result["samples"]["items"]), 81)
        self.assertEqual(result["samples"]["items"][-1]["sample_index"], 80)
        self.assertTrue(result["samples"]["eof"])
        self.assertEqual(len(result["scale_events"]["items"]), 81)
        self.assertEqual(result["scale_events"]["items"][-1]["event_sequence"], 81)
        self.assertTrue(result["scale_events"]["eof"])
        self.assertIsNone(result["error"])
        self.assertEqual(result["diagnostics"]["sample_pages"], 2)
        self.assertEqual(result["diagnostics"]["scale_event_pages"], 2)
        self.assertGreater(writer.drains, 0)
        self.assertEqual([call for call in native.calls if call[0] in
            ("recording_samples", "recording_scale_events")], [
                ("recording_samples", ("shot-1", 0, 80)),
                ("recording_samples", ("shot-1", 80, 80)),
                ("recording_scale_events", ("shot-1", 0, 80)),
                ("recording_scale_events", ("shot-1", 80, 80))])
        timeline = native.recording_timeline

        def submit_position(operation, offset):
            return next(index for index, event in enumerate(timeline)
                        if event[:3] == ("submit", operation, offset))

        def job_for(operation, offset):
            return next(event[3] for event in timeline
                        if event[:3] == ("submit", operation, offset))

        def first_payload_position(job_id):
            return next(index for index, event in enumerate(timeline)
                        if event[:2] == ("payload", job_id))

        self.assertLess(submit_position("recording_samples", 80),
            first_payload_position(job_for("recording_samples", 0)),
            "next machine page is admitted before current-page payload reads")
        self.assertLess(submit_position("recording_scale_events", 0),
            first_payload_position(job_for("recording_samples", 80)),
            "scale page is admitted while the last machine page is being read")
        self.assertLess(submit_position("recording_scale_events", 80),
            first_payload_position(job_for("recording_scale_events", 0)),
            "next scale page is admitted before current-page payload reads")
        _, normal = self.run_recording_request(
            '/v1/shots/shot-1/recording', ShotNative())
        self.assertNotIn("diagnostics", normal,
                         "timings stay opt-in on the normal response")

    def test_recording_columns_stays_identity_when_gzip_is_advertised(self):
        sample = {
            "sample_index": 2, "interval_start_us": 1000,
            "interval_end_us": 2000, "cycle_count": 5,
            "temperature_mean_c": None, "display_offset_c": 0.0,
            "temperature_observations": 0, "heat_percent": None,
            "heater_observations": 0, "pump_strength_percent": None,
            "quality_flags": 1,
        }
        scale_sample = {
            "event_sequence": 5, "kind": "sample", "received_us": 2000,
            "connection_generation": 3, "scale_sequence": 8,
            "address_type": 1, "address": "01:02:03:04:05:06",
            "quality_flags": 0, "loss_first_received_us": None,
            "loss_last_received_us": None, "weight_cg": 0,
            "filtered_weight_cg": 0, "reported_flow_cg_s": 0,
            "scale_timer_ms": 0, "display_unit_code": 0,
            "battery_percent": 0, "smoothing": 0, "raw_byte_18": 0,
        }
        scale_quality = {
            "event_sequence": 6, "kind": "quality", "received_us": 3000,
            "connection_generation": 3, "scale_sequence": 0,
            "address_type": 1, "address": "01:02:03:04:05:06",
            "quality_flags": 8, "loss_first_received_us": None,
            "loss_last_received_us": None, "reason": "gap", "count": 2,
            "request_id": 0, "detail_status": -1,
        }

        def make_native():
            native = ShotNative()
            native.recording_items = {"samples": [sample],
                "scale_events": [scale_sample, scale_quality],
                "thermal_samples": [{"trace_index": 0, "at_us": 900,
                    "phase": 2, "sensor_temperature_milli_c": 104000,
                    "display_offset_milli_c": 10000}]}
            return native

        path = "/v1/shots/shot-1/recording?format=columns"
        plain_native = make_native()
        plain_writer, plain = self.run_recording_request(path, plain_native)
        deflate_module, deflate_calls = self.fake_deflate_module()
        gzip_native = make_native()
        with mock.patch.dict("sys.modules", {"deflate": deflate_module}):
            gzip_writer, compressed = self.run_recording_request(path,
                gzip_native, {"accept-encoding": "gzip"})

        sample_columns = list(connection.SHOT_RECORDING_SAMPLE_COLUMNS)
        scale_columns = {key: list(value) for key, value in
                         connection.SHOT_RECORDING_SCALE_COLUMNS.items()}
        self.assertEqual(plain["format"], "columns-v1")
        self.assertEqual(plain["samples"]["columns"], sample_columns)
        self.assertEqual(plain["samples"]["items"],
                         [[sample[key] for key in sample_columns]])
        self.assertEqual(plain["scale_events"]["columns"], scale_columns)
        self.assertEqual(plain["scale_events"]["items"], [
            ["sample"] + [scale_sample[key] for key in scale_columns["sample"]],
            ["quality"] + [scale_quality[key] for key in scale_columns["quality"]],
        ])
        self.assertIsNone(plain["samples"]["items"][0][4])
        self.assertEqual(len(plain["scale_events"]["items"][1]),
                         len(scale_columns["quality"]) + 1)
        self.assertEqual(plain, compressed,
                         "columns identity preserves names, rows, nulls and kind shapes")
        self.assertEqual(plain_native.recording_format_requests,
                         [("samples", True), ("scale_events", True),
                          ("thermal_samples", True)])
        self.assertEqual(gzip_native.recording_format_requests,
                         [("samples", True), ("scale_events", True),
                          ("thermal_samples", True)])
        self.assertTrue(plain["thermal_samples"]["eof"])
        self.assertEqual(plain["thermal_samples"]["items"][0][:3], [0, 900, 2])
        self.assertNotIn("content-encoding", plain_writer.response_headers)
        self.assertNotIn("content-encoding", gzip_writer.response_headers)
        self.assertEqual(gzip_writer.response_headers.get("vary"),
                         "Accept-Encoding")
        self.assertEqual(deflate_calls["created"], 0,
                         "compact columns skip the measured CPU-heavy compressor")

    def test_history_includes_only_the_recorded_profile_revision(self):
        class ProfileShot(ShotNative):
            def shot_detail(self, shot_id):
                return self._submit("detail", (shot_id,), {
                    "id": shot_id, "recipe_id": "custom", "recipe_revision": 3,
                    "recipe": {"profile_kind": "stages"}})

            def recipe_detail(self, recipe_id, revision):
                return self._submit("recipe_detail", (recipe_id, revision), {
                    "id": recipe_id, "revision": self.returned_revision,
                    "profile": {"definition": {"stages": [{"name": "Fill"}]}}})

        path = "/v1/shots/shot-1/recording?format=columns"
        for revision in (3, 4):
            native = ProfileShot()
            native.returned_revision = revision
            _, result = self.run_recording_request(path + "&view=history", native)
            self.assertTrue(native.thermal_history)
            self.assertIn(("recipe_detail", ("custom", 3)), native.calls)
            self.assertEqual(result["view"], "history")
            self.assertEqual(result["stage_definitions"],
                             [{"name": "Fill"}] if revision == 3 else None)
        native = ProfileShot()
        _, full = self.run_recording_request(path, native)
        self.assertFalse(native.thermal_history)
        self.assertNotIn("view", full)
        self.assertNotIn(("recipe_detail", ("custom", 3)), native.calls)

    def test_recording_columns_pages_thermal_independently_and_keeps_empty_trace(self):
        native = ShotNative()
        native.recording_items = {
            "samples": [{"sample_index": index,
                         "interval_start_us": 1000 + index * 1000,
                         "interval_end_us": 2000 + index * 1000,
                         "cycle_count": 5, "temperature_mean_c": 95.0,
                         "display_offset_c": 0.0,
                         "temperature_observations": 5,
                         "heat_percent": 50.0, "heater_observations": 4,
                         "pump_strength_percent": 100,
                         "quality_flags": 0}
                        for index in range(2)],
            "scale_events": [],
            "thermal_samples": [{
                "trace_index": index, "at_us": index * 1000,
                "phase": 2, "close_reason": 0, "lost_before": 0,
                "sensor_temperature_milli_c": 104000 + index,
                "display_offset_milli_c": 10000,
            } for index in range(300)],
        }
        writer, result = self.run_recording_request(
            "/v1/shots/shot-1/recording?format=columns", native)

        thermal = result["thermal_samples"]
        self.assertEqual(result["samples"]["next_offset"], 2)
        self.assertEqual(thermal["columns"],
                         list(connection.SHOT_RECORDING_THERMAL_COLUMNS))
        self.assertEqual(thermal["next_offset"], 300)
        self.assertTrue(thermal["eof"])
        self.assertIsNone(thermal["error"])
        self.assertEqual([row[0] for row in thermal["items"]], list(range(300)),
                         "thermal page concatenation preserves every independent trace index")
        self.assertEqual([args[1:] for operation, args in native.calls
                          if operation == "recording_samples"],
                         [(0, 256), (0, 256), (256, 256)],
                         "machine and thermal series advance independent page cursors")
        thermal_submissions = [event for event in native.recording_timeline
                               if event[:2] == ("submit", "recording_samples")][-2:]
        self.assertEqual([event[2] for event in thermal_submissions], [0, 256])
        for _, _, _, job_id in thermal_submissions:
            length = len(native.recording_payloads[job_id])
            self.assertGreater(length, 4096,
                               "thermal page crosses the production payload chunk size")
            self.assertEqual([event[2] for event in native.recording_timeline
                              if event[:2] == ("payload", job_id)],
                             list(range(0, length, 4096)))
        self.assertGreater(writer.drains, 0)

        empty_native = ShotNative()
        _, empty = self.run_recording_request(
            "/v1/shots/shot-1/recording?format=columns", empty_native)
        self.assertEqual(empty["thermal_samples"]["columns"],
                         list(connection.SHOT_RECORDING_THERMAL_COLUMNS))
        self.assertEqual(empty["thermal_samples"]["items"], [])
        self.assertTrue(empty["thermal_samples"]["eof"])
        self.assertIsNone(empty["thermal_samples"]["error"])
        self.assertIsNone(empty["error"])

    def test_recording_columns_partial_page_failure_keeps_valid_json(self):
        native = ShotNative()
        native.recording_items = {
            "samples": [{
                "sample_index": index,
                "interval_start_us": 18446744073709551000 + index,
                "interval_end_us": 18446744073709552000 + index,
                "cycle_count": 5, "temperature_mean_c": 123456.0,
                "display_offset_c": 234567.0, "temperature_observations": 5,
                "heat_percent": 99.0, "heater_observations": 255,
                "pump_strength_percent": 100, "quality_flags": 0xffffffff,
            } for index in range(81)],
            "scale_events": [{"event_sequence": 1, "kind": "quality",
                "received_us": 1, "connection_generation": 1,
                "scale_sequence": 0, "address_type": 1,
                "address": "01:02:03:04:05:06", "quality_flags": 0,
                "loss_first_received_us": None, "loss_last_received_us": None,
                "reason": "gap", "count": 1, "request_id": 0,
                "detail_status": 0}],
        }
        native.recording_payload_failure = ("recording_samples", 0, 4096)
        _, result = self.run_recording_request(
            "/v1/shots/shot-1/recording?format=columns", native)

        self.assertEqual(result["format"], "columns-v1")
        self.assertEqual(result["samples"]["columns"],
                         list(connection.SHOT_RECORDING_SAMPLE_COLUMNS))
        self.assertFalse(result["samples"]["eof"])
        self.assertEqual(result["samples"]["next_offset"], 0)
        self.assertEqual(result["samples"]["items"], [])
        self.assertTrue(result["scale_events"]["eof"])
        self.assertEqual(result["scale_events"]["items"], [[
            "quality", 1, 1, 1, 0, 1, "01:02:03:04:05:06", 0,
            None, None, "gap", 1, 0, 0]])
        self.assertEqual(result["error"]["section"], "samples")

    def test_recording_columns_partial_payload_keeps_valid_incomplete_envelope(self):
        sample_columns = connection.SHOT_RECORDING_SAMPLE_COLUMNS
        native = ShotNative()
        native.recording_items = {
            "samples": [{
                "sample_index": index, "interval_start_us": 18446744073709551000 + index,
                "interval_end_us": 18446744073709552000 + index,
                "cycle_count": 5, "temperature_mean_c": 123456.0,
                "display_offset_c": 234567.0, "temperature_observations": 5,
                "heat_percent": 99.0, "heater_observations": 255,
                "pump_strength_percent": 100, "quality_flags": 0xffffffff,
            } for index in range(81)],
            "scale_events": [{"event_sequence": 1, "kind": "quality",
                "received_us": 1, "connection_generation": 1,
                "scale_sequence": 0, "address_type": 1,
                "address": "01:02:03:04:05:06", "quality_flags": 0,
                "loss_first_received_us": None, "loss_last_received_us": None,
                "reason": "gap", "count": 1, "request_id": 0,
                "detail_status": 0}],
        }
        native.recording_payload_failure = ("recording_samples", 0, 4096)

        _, result = self.run_recording_request(
            "/v1/shots/shot-1/recording?format=columns", native)

        self.assertEqual(result["format"], "columns-v1")
        self.assertEqual(result["samples"]["columns"], list(sample_columns))
        self.assertFalse(result["samples"]["eof"])
        self.assertEqual(result["samples"]["next_offset"], 0)
        self.assertEqual(result["samples"]["items"], [])
        self.assertTrue(result["scale_events"]["eof"])
        self.assertEqual(result["scale_events"]["items"],
                         [["quality", 1, 1, 1, 0, 1,
                           "01:02:03:04:05:06", 0, None, None,
                           "gap", 1, 0, 0]])
        self.assertEqual(result["error"]["section"], "samples")

    def test_ready_recording_pages_do_not_force_zero_delay_yields(self):
        class ReadyShotNative(ShotNative):
            def shot_job(self, job_id):
                return {"id": job_id, "state": "completed",
                        "value": self.jobs[job_id]}

            def shot_recording_job(self, job_id):
                page = self.recording_meta[job_id]
                return {"id": job_id, "kind": "shot", "state": "completed",
                        "bytes": b"", "length": len(self.recording_payloads[job_id]),
                        "next_offset": page["next_offset"], "eof": page["eof"]}

        native = ReadyShotNative()
        native.recording_items = {
            "samples": [{"sample_index": index} for index in range(111)],
            "scale_events": [{"event_sequence": index + 1}
                             for index in range(535)]}
        writer, result = self.run_recording_request(
            "/v1/shots/shot-1/recording?profile=1", native)

        self.assertTrue(result["samples"]["eof"])
        self.assertEqual(len(result["samples"]["items"]), 111)
        self.assertTrue(result["scale_events"]["eof"])
        self.assertEqual(len(result["scale_events"]["items"]), 535)
        self.assertIsNone(result["error"])
        self.assertEqual(writer.sleep_calls, [],
                         "ready pages yield only at natural native waits or writer drains")
        self.assertEqual(result["diagnostics"]["native_jobs"], 11)
        self.assertEqual(result["diagnostics"]["native_job_polls"], 11)

    def test_recording_gzip_is_negotiated_and_preserves_the_json_body(self):
        deflate_module, deflate_calls = self.fake_deflate_module()
        native = ShotNative()
        native.recording_items = {
            "samples": [{"sample_index": index} for index in range(81)],
            "scale_events": [{"event_sequence": index + 1,
                              "padding": "x" * 300}
                             for index in range(81)]}
        plain_native = ShotNative()
        plain_native.recording_items = native.recording_items
        with mock.patch.dict("sys.modules", {"deflate": deflate_module}):
            gzip_writer, gzip_result = self.run_recording_request(
                "/v1/shots/shot-1/recording?profile=1", native,
                {"accept-encoding": "br, GZIP;q=0.7"})
            plain_writer, plain_result = self.run_recording_request(
                "/v1/shots/shot-1/recording?profile=1", plain_native, {})

        self.assertEqual(gzip_result["shot"]["id"], "shot-1")
        self.assertEqual(gzip_result["samples"]["items"],
                         plain_result["samples"]["items"])
        self.assertEqual(gzip_result["scale_events"]["items"],
                         native.recording_items["scale_events"])
        self.assertTrue(gzip_result["samples"]["eof"])
        self.assertTrue(gzip_result["scale_events"]["eof"])
        self.assertIsNone(gzip_result["error"])
        self.assertEqual(gzip_writer.response_headers.get("content-encoding"),
                         "gzip")
        self.assertEqual(gzip_writer.response_headers.get("vary"),
                         "Accept-Encoding")
        self.assertEqual(gzip_writer.response_headers.get("transfer-encoding"),
                         "chunked")
        self.assertNotIn("content-encoding", plain_writer.response_headers)
        self.assertEqual(plain_writer.response_headers.get("vary"),
                         "Accept-Encoding")
        self.assertLess(len(gzip_writer.wire_body), len(plain_writer.wire_body))
        self.assertEqual(len(gzip_writer.wire_chunk_sizes), 1,
                         "sub-8 KiB page output stays coalesced until the final flush")
        self.assertGreater(deflate_calls["created"], 0)
        self.assertEqual(deflate_calls["wbits"], 9)
        diagnostics = gzip_result["diagnostics"]
        self.assertIn("compression_ms", diagnostics)
        self.assertIn("compressed_bytes", diagnostics)
        self.assertGreater(diagnostics["compressed_bytes"], 0)

    def test_recording_gzip_batches_are_bounded_for_full_trace(self):
        deflate_module, deflate_calls = self.fake_deflate_module()
        native = ShotNative()
        alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"

        def padding(seed):
            source = random.Random(seed)
            return "".join(source.choice(alphabet) for _ in range(240))

        native.recording_items = {
            "samples": [{"sample_index": index} for index in range(111)],
            "scale_events": [{"event_sequence": index + 1,
                              "padding": padding(index)}
                             for index in range(535)]}
        with mock.patch.dict("sys.modules", {"deflate": deflate_module}):
            writer, result = self.run_recording_request(
                "/v1/shots/shot-1/recording?profile=1", native,
                {"accept-encoding": "gzip"})

        self.assertTrue(result["samples"]["eof"])
        self.assertEqual(len(result["samples"]["items"]), 111)
        self.assertTrue(result["scale_events"]["eof"])
        self.assertEqual(len(result["scale_events"]["items"]), 535)
        self.assertEqual(result["scale_events"]["items"],
                         native.recording_items["scale_events"])
        self.assertIsNone(result["error"])
        self.assertGreaterEqual(len(writer.wire_chunk_sizes), 2)
        self.assertLessEqual(
            max(writer.wire_chunk_sizes),
            connection.SHOT_RECORDING_GZIP_BATCH_MAX_BYTES)
        diagnostics = result["diagnostics"]
        self.assertLessEqual(
            diagnostics["compression_buffer_high_water_bytes"],
            connection.SHOT_RECORDING_GZIP_BATCH_MAX_BYTES)
        self.assertGreater(diagnostics["compression_buffer_high_water_bytes"], 0)
        self.assertEqual(deflate_calls["wbits"], 9)

    def test_recording_makes_room_for_pressure_after_scale(self):
        native = ShotNative()
        native.recording_items["scale_events"] = [
            {"event_sequence": i, "padding": "s" * 300} for i in range(80)]
        pressure = [{"event_sequence": i, "padding": "p" * 300}
                    for i in range(160)]
        native.recording_items["pressure_events"] = pressure
        _, result = self.run_recording_request("/v1/shots/shot-1/recording", native)
        self.assertIsNone(result["error"])
        self.assertTrue(result["pressure_events"]["eof"])
        self.assertEqual(result["pressure_events"]["items"], pressure)

    def test_recording_gzip_q_zero_uses_identity_even_with_wildcard(self):
        deflate_module, deflate_calls = self.fake_deflate_module()
        native = ShotNative()
        with mock.patch.dict("sys.modules", {"deflate": deflate_module}):
            writer, result = self.run_recording_request(
                "/v1/shots/shot-1/recording", native,
                {"accept-encoding": "gzip;q=0, *;q=1"})
        self.assertEqual(result["shot"]["id"], "shot-1")
        self.assertNotIn("content-encoding", writer.response_headers)
        self.assertEqual(writer.response_headers.get("vary"), "Accept-Encoding")
        self.assertEqual(deflate_calls["created"], 0)

    @staticmethod
    def fake_deflate_module():
        calls = {"created": 0}

        class DeflateIO:
            def __init__(self, stream, format, wbits, close):
                if format != 1 or close:
                    raise ValueError("unexpected test compressor options")
                self.stream = stream
                self.compressor = zlib.compressobj(wbits=16 + wbits)
                calls["created"] += 1
                calls["wbits"] = wbits

            def write(self, data):
                encoded = self.compressor.compress(data)
                if encoded:
                    self.stream.write(encoded)
                return len(data)

            def close(self):
                encoded = self.compressor.flush()
                if encoded:
                    self.stream.write(encoded)

        return SimpleNamespace(GZIP=1, DeflateIO=DeflateIO), calls

    def test_recording_response_marks_a_failed_scale_tail_incomplete(self):
        native = ShotNative()
        native.recording_items = {
            "samples": [{"sample_index": index} for index in range(65)],
            "scale_events": [{"event_sequence": index + 1}
                             for index in range(130)]}
        def fail_second_scale_page(shot_id, offset, limit):
            receipt = original_scale_query(shot_id, offset, limit)
            if offset == 80:
                native.recording_failures.add(receipt["job_id"])
            return receipt
        original_scale_query = native.shot_recording_scale_events
        native.shot_recording_scale_events = fail_second_scale_page
        _, result = self.run_recording_request(
            '/v1/shots/shot-1/recording', native)
        self.assertTrue(result["samples"]["eof"])
        self.assertFalse(result["scale_events"]["eof"])
        self.assertEqual(len(result["scale_events"]["items"]), 80)
        self.assertEqual(result["error"]["section"], "scale_events")
        self.assertEqual(result["error"]["message"], "stored shot query failed")

    def test_recording_payload_chunk_failure_rolls_back_partial_page_json(self):
        native = ShotNative()
        native.recording_items = {
            "samples": [{"sample_index": 1}],
            "scale_events": [{"event_sequence": index,
                              "padding": "x" * 120}
                             for index in range(64)]}
        native.recording_payload_failure = (
            "recording_scale_events", 0, 4096)
        _, result = self.run_recording_request(
            '/v1/shots/shot-1/recording', native)
        self.assertTrue(result["samples"]["eof"])
        self.assertEqual(result["samples"]["items"], [{"sample_index": 1}])
        self.assertFalse(result["scale_events"]["eof"])
        self.assertEqual(result["scale_events"]["next_offset"], 0)
        self.assertEqual(result["scale_events"]["items"], [],
                         "failed native chunks are removed before closing the JSON page")
        self.assertEqual(result["error"]["section"], "scale_events")

    def test_recording_prefetch_failure_keeps_incomplete_json_and_is_not_replayed(self):
        native = ShotNative()
        native.recording_items = {
            "samples": [{"sample_index": index, "padding": "x" * 120}
                        for index in range(81)],
            "scale_events": [{"event_sequence": 1}]}
        native.recording_payload_failure = ("recording_samples", 0, 4096)

        _, result = self.run_recording_request(
            "/v1/shots/shot-1/recording?profile=1", native)

        self.assertFalse(result["samples"]["eof"])
        self.assertEqual(result["samples"]["next_offset"], 0)
        self.assertEqual(result["samples"]["items"], [],
                         "the partial first page is rolled back")
        self.assertTrue(result["scale_events"]["eof"])
        self.assertEqual(result["scale_events"]["items"], [{"event_sequence": 1}])
        self.assertEqual(result["error"]["section"], "samples")
        diagnostics = result["diagnostics"]
        self.assertEqual(diagnostics["operations"].get(
            "shot_recording_samples"), 2)
        self.assertEqual(diagnostics["operations"].get(
            "shot_recording_scale_events"), 1)
        self.assertEqual(diagnostics["native_jobs"],
                         sum(diagnostics["operations"].values()),
                         "job metrics count each admitted request, including unused prefetch")

        timeline = native.recording_timeline
        sample_zero_job = next(event[3] for event in timeline
            if event[:3] == ("submit", "recording_samples", 0))
        sample_next_job = next(event[3] for event in timeline
            if event[:3] == ("submit", "recording_samples", 80))
        next_submit = next(index for index, event in enumerate(timeline)
            if event[:3] == ("submit", "recording_samples", 80))
        current_payload = next(index for index, event in enumerate(timeline)
            if event[:2] == ("payload", sample_zero_job))
        self.assertLess(next_submit, current_payload)
        self.assertEqual(sum(1 for event in timeline
            if event[:3] == ("submit", "recording_samples", 80)), 1)
        self.assertNotIn(("payload", sample_next_job, 0), timeline,
                         "a prefetched job can remain unused after current-page failure")

    def test_shot_read_bounds_authentication_errors_and_timeout(self):
        for path in ('/v1/shots?offset=-1', '/v1/shots?limit=9',
                     '/v1/shots/Invalid', '/v1/shots/shot-1/samples?limit=17',
                     '/v1/shots/shot-1/scale-events?limit=17',
                     '/v1/shots/shot-1/pressure-events?limit=17'):
            native = self.run_shot_request(path)
            self.assertEqual(self.replies[-1][0], 400, path)
            self.assertEqual(native.calls, [], path)

        unauthorized = Request('POST', '/v1/workspace/requests',
                                {'content-length': '2'})
        asyncio.run(connection._application(unauthorized, Stream(b'{}'), object(),
            'secret-token', ShotNative(), lambda: {}, None))
        self.assertEqual(self.replies[-1][0], 401,
                         'arbitrary workspace execution remains authenticated')

        failed = ShotNative(); failed.failure = 'shot does not exist'
        self.run_shot_request('/v1/shots/missing', failed)
        self.assertEqual(self.replies[-1][0], 404)
        self.assertEqual(self.replies[-1][1]['error']['message'], 'shot does not exist')

        failed = ShotNative(); failed.failure = 'sqlite /private/coffee.sqlite: locked'
        self.run_shot_request('/v1/shots/shot-1', failed)
        self.assertEqual(self.replies[-1][0], 503)
        self.assertEqual(self.replies[-1][1]['error']['message'],
                         'stored shot query failed')
        self.assertNotIn('/private/coffee.sqlite', str(self.replies[-1]))

        pending = ShotNative(); pending.pending = True
        with mock.patch.object(connection_shots, 'SHOT_QUERY_TIMEOUT_MS', 0):
            self.run_shot_request('/v1/shots?limit=1', pending)
        self.assertEqual(self.replies[-1][0], 504)
        self.assertEqual(self.replies[-1][1]['error']['code'], 'shot_query_timeout')


class TaskViewAndWakeRouteTests(unittest.TestCase):
    def setUp(self):
        self.replies = []
        async def reply(_writer, status, value):
            self.replies.append((status, value))
        _patch_route_replies(self, reply)

    class View:
        runtime_id = 'runtime-a'
        def __init__(self): self.actions = []; self.pump_actions = []
        def action(self, action, enabled=None, recipe_id=None, revision=None,
                   pump_strength_percent=None, expected_shot_id=None,
                   expected_idle_generation=None):
            if action.startswith("pump_strength_"):
                self.pump_actions.append((action, pump_strength_percent,
                    expected_shot_id, expected_idle_generation))
                return True
            self.actions.append((action, enabled, recipe_id, revision))
            return True
        def status(self, packed_traces=False):
            return {'view': 'ready', 'recipe': {'name': 'Morning'}}

    class Wake:
        def __init__(self): self.urls = []; self.requests = []
        def configure(self, method, url): self.urls.append((method, url))
        def status(self): return {'configured': bool(self.urls), 'method': 'POST'}
        def request(self, runtime_id, request_id):
            self.requests.append((runtime_id, request_id))
            return {'request_id': request_id, 'state': 'queued'}

    class MachinePower:
        def __init__(self):
            self.settings = None
            self.activities = []
            self.busy = False
        def status(self):
            return {"runtime_id": "runtime-a", "configured": True,
                "enabled": True, "host": "192.168.1.8",
                "expected_device_id": "shellyplugsg3-001122334455",
                "no_shot_minutes": 60, "after_shot_minutes": 15,
                "revision": 4, "state": "waiting", "output": True}
        def configure(self, runtime_id, revision, settings):
            if self.busy:
                error = RuntimeError("settings busy")
                error.code = "settings_busy"
                raise error
            self.settings = (runtime_id, revision, settings)
            value = dict(self.status())
            value["revision"] = 5
            return value
        def note_interaction(self, runtime_id, source):
            self.activities.append((runtime_id, source))
            return {"accepted": True}

    def invoke(self, method, path, body=None, token=False, task_view=None, wake=None,
               machine_power_service=None, native=None, workspace=None,
               brew_temperature=None, control_service=None,
               scale_service=None, display_ui=None,
               preferences_service=None):
        payload = b'' if body is None else json.dumps(body).encode()
        headers = {'content-length': str(len(payload))}
        if token:
            headers['authorization'] = 'Bearer secret-token'
        request = Request(method, path, headers)
        asyncio.run(connection._application(request, Stream(payload), object(),
            'secret-token', native or Native(), lambda: {'runtime_id': 'runtime-a'},
            workspace, brew_temperature=brew_temperature,
            task_view=task_view, wake_service=wake,
            machine_power_service=machine_power_service,
            control_service=control_service, scale_service=scale_service,
            display_ui=display_ui,
            preferences_service=preferences_service))
        return self.replies[-1]

    def test_authentication_precedes_privileged_routes_and_unknown_methods(self):
        for method, path in (
                ("GET", "/v1/discovery"), ("POST", "/v1/workspace/requests"),
                ("GET", "/v1/ota/status"), ("POST", "/v1/ota/uploads"),
                ("POST", "/v1/config/temperature-learning/reset"),
                ("POST", "/v1/display/captures"),
                ("GET", "/v1/display/captures/id/range"),
                ("POST", "/v1/scale/actions/other"), ("POST", "/v1/shots"),
                ("POST", "/v1/pump-interface")):
            with self.subTest(method=method, path=path):
                self.assertEqual(self.invoke(method, path)[0], 401)
        self.assertEqual(self.invoke("POST", "/v1/pump-interface", token=True)[0], 404)
        self.assertEqual(self.invoke("DELETE", "/v1/config", token=True)[0], 405)

    def test_display_settings_are_public_revision_fenced_and_graph_accepts_pressure_bit(self):
        class Display:
            def __init__(self): self.requests = []
            def display_rotation_status(self):
                return {"runtime_id": "runtime-a", "rotation": 1,
                    "revision": 4, "state": "valid", "applied_rotation": 1}
            def display_rotation_request(self, request_id, rotation, revision,
                                         runtime_id):
                self.requests.append((request_id, rotation, revision, runtime_id))
                return {"request_id": request_id, "rotation": rotation,
                    "state": "queued", "expected_revision": revision}

        display = Display()
        self.assertEqual(self.invoke("GET", "/v1/display/settings",
            preferences_service=display), (200, display.display_rotation_status()))
        self.assertEqual(self.invoke("PUT", "/v1/display/settings", {
            "runtime_id": "runtime-a", "request_id": "rotate-1",
                  "expected_revision": 4, "rotation": 1},
            preferences_service=display),
            (202, {"request_id": "rotate-1", "rotation": 1,
                  "state": "queued", "expected_revision": 4}))
        self.assertEqual(display.requests, [("rotate-1", 1, 4, "runtime-a")])
        self.assertEqual(self.invoke("PUT", "/v1/display/settings", {
            "runtime_id": "runtime-a", "request_id": "rotate-invalid",
            "expected_revision": 4, "rotation": True},
            preferences_service=display)[0], 400)
        self.assertEqual(len(display.requests), 1)

        class GraphSettings:
            def __init__(self): self.masks = []
            def graph_settings_snapshot(self):
                return {"runtime_id": "runtime-a", "mask": 0x1f,
                        "revision": 0, "state": "valid"}
            def submit_graph_mask_update(self, request_id, mask, revision, runtime_id):
                self.masks.append(mask)
                return {"request_id": request_id, "mask": mask,
                        "state": "completed", "revision": revision + 1}

        graph = GraphSettings()
        self.assertEqual(self.invoke("GET", "/v1/graph-settings",
            preferences_service=graph)[0], 200)
        self.assertEqual(self.invoke("PUT", "/v1/graph-settings", {
            "runtime_id": "runtime-a", "request_id": "pressure-line",
            "expected_revision": 0, "mask": 0x10},
            preferences_service=graph)[0], 200)
        self.assertEqual(graph.masks, [0x10])
        self.assertEqual(self.invoke("PUT", "/v1/graph-settings", {
            "runtime_id": "runtime-a", "request_id": "bad-mask",
            "expected_revision": 0, "mask": 0x20},
            preferences_service=graph)[0], 400)
        self.assertEqual(graph.masks, [0x10])

    def test_display_settings_use_preferences_service_without_workspace(self):
        class Preferences:
            def display_rotation_status(self):
                return {"runtime_id": "runtime-a", "rotation": 2,
                        "revision": 7, "state": "valid",
                        "applied_rotation": 1,
                        "display_geometry": {
                            "rotation": 1, "width": 240, "height": 320,
                            "generation": 4, "pending": False, "error": 0}}

            def display_rotation_request(self, request_id, rotation,
                                         revision, runtime_id):
                return {"request_id": request_id, "rotation": rotation,
                        "expected_revision": revision, "runtime_id": runtime_id,
                        "state": "queued"}

        preferences = Preferences()
        status, value = self.invoke("GET", "/v1/display/settings",
            preferences_service=preferences)
        self.assertEqual(status, 200)
        self.assertEqual(value["applied_rotation"], 1)
        self.assertEqual(value["display_geometry"], {
            "rotation": 1, "width": 240, "height": 320,
            "generation": 4, "pending": False, "error": 0})
        self.assertEqual(self.invoke("PUT", "/v1/display/settings", {
            "runtime_id": "runtime-a", "request_id": "fallback-rotation",
            "expected_revision": 7, "rotation": 2},
            preferences_service=preferences), (202, {
                "request_id": "fallback-rotation", "rotation": 2,
                "expected_revision": 7, "runtime_id": "runtime-a",
                "state": "queued"}))
        missing = self.invoke("GET", "/v1/display/settings",
                              brew_temperature=object(),
                              preferences_service=None)
        self.assertEqual((missing[0], missing[1]["error"]["code"]),
                         (503, "display_settings_unavailable"))

    def test_uart_capture_is_public_and_accepts_only_an_explicit_boolean(self):
        class CaptureNative:
            enabled = False
            calls = []
            def uart_capture_settings(self, enabled=None):
                self.calls.append(enabled)
                if enabled is not None:
                    self.enabled = enabled
                return {"enabled": self.enabled, "error": None}

        native = CaptureNative()
        self.assertEqual(self.invoke("GET", "/v1/uart-capture", native=native),
                         (200, {"enabled": False, "error": None}))
        self.assertEqual(self.invoke("PUT", "/v1/uart-capture", {"enabled": True},
                                     native=native)[1]["enabled"], True)
        self.assertEqual(self.invoke("PUT", "/v1/uart-capture", {"enabled": False},
                                     native=native)[1]["enabled"], False)
        for body in ({}, {"enabled": 1}, {"enabled": None}, {"enabled": "false"},
                     {"enabled": True, "code": "anything"}):
            count = len(native.calls)
            self.assertEqual(self.invoke("PUT", "/v1/uart-capture", body,
                                         native=native)[0], 400)
            self.assertEqual(len(native.calls), count)

    def test_flow_debug_capture_settings_are_public_and_boolean_checked(self):
        class CaptureNative:
            enabled = False
            calls = []
            def flow_debug_capture_settings(self, enabled=None):
                self.calls.append(enabled)
                if enabled is not None:
                    self.enabled = enabled
                return {"enabled": self.enabled, "decision_capacity": 640,
                        "command_capacity": 640, "storage_errors": 0}

        native = CaptureNative()
        self.assertEqual(self.invoke("GET", "/v1/flow-debug-capture", native=native),
            (200, {"enabled": False, "decision_capacity": 640,
                   "command_capacity": 640, "storage_errors": 0}))
        self.assertEqual(self.invoke("PUT", "/v1/flow-debug-capture",
            {"enabled": True}, native=native)[1]["enabled"], True)
        self.assertEqual(self.invoke("PUT", "/v1/flow-debug-capture",
            {"enabled": False}, native=native)[1]["enabled"], False)
        for body in ({}, {"enabled": 1}, {"enabled": None},
                     {"enabled": "true"},
                     {"enabled": True, "extra": 1}):
            count = len(native.calls)
            self.assertEqual(self.invoke("PUT", "/v1/flow-debug-capture",
                body, native=native)[0], 400)
            self.assertEqual(len(native.calls), count)

    def test_pump_interface_routes_are_bounded_public_and_idle_fenced(self):
        class PumpNative:
            def __init__(self): self.calls = []
            def pump_strength_status(self):
                self.calls.append(("status",))
                return {"idle_generation": 7, "shot_active": False,
                        "selected_interface_mode": "uart",
                        "interface_mode": "uart"}
            def pump_interface_select(self, mode, expected_idle_generation):
                self.calls.append(("select", mode, expected_idle_generation))
                if expected_idle_generation != 7:
                    error = RuntimeError("stale idle generation")
                    error.code = "pump_interface_busy"
                    raise error
                return True

        native = PumpNative()
        self.assertEqual(self.invoke("GET", "/v1/pump-interface",
            native=native), (200, {"status": {
                "idle_generation": 7, "shot_active": False,
                "selected_interface_mode": "uart", "interface_mode": "uart"}}))
        self.assertEqual(self.invoke("PUT", "/v1/pump-interface",
            {"mode": "i2c", "expected_idle_generation": 7}, native=native),
            (202, {"accepted": True}))
        self.assertEqual(native.calls[-1], ("select", "i2c", 7))

        self.assertEqual(self.invoke("PUT", "/v1/pump-interface",
            {"mode": "i2c", "expected_idle_generation": 6}, native=native)[0], 409)
        self.assertEqual(native.calls[-1], ("select", "i2c", 6))
        self.assertEqual(self.invoke("PUT", "/v1/pump-interface",
            {"mode": "i2c", "expected_idle_generation": 7, "code": "x"},
            native=native)[0], 400)
        self.assertEqual(native.calls[-1], ("select", "i2c", 6),
                         "extra fields must not reach the bounded adapter")
        self.assertEqual(self.invoke("PUT", "/v1/pump-interface",
            {"mode": "ble", "expected_idle_generation": 7}, native=native)[0], 400)
        self.assertEqual(native.calls[-1], ("select", "i2c", 6))

    def test_recipe_saves_use_public_bounded_native_operations(self):
        calls = []
        driver = SimpleNamespace(
            recipe_create=lambda *args: calls.append(('create', args)) or 41,
            recipe_revise=lambda *args: calls.append(('revise', args)) or 42,
            job=lambda job_id: {'job_id': job_id, 'state': 'completed',
                'kind': 'recipe', 'bytes': b'{"recipe":{"id":"morning","revision":2}}'})
        native = NativeTransport({}, 'a' * 64, 'runtime-a', native_driver=driver)
        body = {'runtime_id': 'runtime-a', 'action': 'create', 'recipe_id': 'morning',
                'name': 'Morning', 'coffee_kind': 'espresso', 'coffee_beans': 'House',
                'coffee_weight_g': 18, 'grind_number': 9, 'grind_letter': 'E',
                'target_time_s': 28, 'target_output_g': 36,
                'target_temperature_c': 94, 'pump_strength_percent': 0,
                'preinfusion_enabled': True, 'preinfusion_start_percent': 26,
                'preinfusion_target_pressure_mbar': 3500,
                'bloom_duration_s': 5.0,
                'pressurized_bloom_duration_s': 4.0}
        status, receipt = self.invoke('POST', '/v1/recipes', body, native=native)
        self.assertEqual(status, 202)
        self.assertEqual(receipt['job_id'], 41)
        self.assertEqual(calls[-1], ('create',
            ('morning', 'Morning', 'espresso', 'House', 18, 9, 'E', 28, 36, 94, 0,
             True, 26, 3500, 5.0, 4.0)))
        revised = dict(body, action='revise', expected_revision=1,
                       pump_strength_percent=100)
        status, receipt = self.invoke('POST', '/v1/recipes', revised, native=native)
        self.assertEqual(status, 202)
        self.assertEqual(calls[-1][0], 'revise')
        self.assertEqual(calls[-1][1][:2], ('morning', 1))
        self.assertEqual(calls[-1][1][11], 100)
        self.assertEqual(calls[-1][1][-1], 4.0)
        status, job = self.invoke('GET',
            '/v1/recipes/jobs/42?runtime_id=runtime-a', native=native)
        self.assertEqual(status, 200)
        self.assertEqual(job['value']['recipe']['revision'], 2)
        self.assertNotIn('bytes', job)
        json.dumps(job)
        legacy = dict(body, recipe_id='morning-legacy', action='create')
        legacy.pop('preinfusion_enabled')
        legacy.pop('preinfusion_start_percent')
        legacy.pop('preinfusion_target_pressure_mbar')
        legacy.pop('bloom_duration_s')
        legacy.pop('pressurized_bloom_duration_s')
        status, receipt = self.invoke('POST', '/v1/recipes', legacy, native=native)
        self.assertEqual(status, 202)
        self.assertEqual(calls[-1][0], 'create')
        self.assertEqual(calls[-1][1][-1], 0.0)
        for invalid in (dict(body, runtime_id='previous'), dict(body, code='arbitrary'),
                        dict(body, action='execute'), dict(body, pump_strength_percent=True),
                        dict(body, coffee_weight_g=-1), dict(revised, expected_revision=0)):
            status, _ = self.invoke('POST', '/v1/recipes', invalid, native=native)
            self.assertIn(status, (400, 409))
        self.assertEqual(len(calls), 3, 'invalid requests never reach storage')
        self.assertEqual(self.invoke('GET',
            '/v1/recipes/jobs/42?runtime_id=previous', native=native)[0], 409)
        self.assertEqual(self.invoke('POST', '/v1/workspace/requests',
            {'code': 'arbitrary'}, native=native)[0], 401)

    def test_stage_recipe_review_and_save_keep_selection_separate(self):
        calls = []
        staged = {"id": "sample", "revision": 3, "name": "Sample", "profile_kind": "stages"}
        selected = {"id": "morning", "revision": 1}
        definition = {"version": 1, "stages": [
            {"name": "Fill", "pump": {"target": "water_flow", "end": 4.0},
             "exits": [{"axis": "stage_water", "op": "gte", "value": 65,
                        "action": "advance"}]}], "finish": []}
        profile = {"definition": definition, "original": "Original source"}
        driver = SimpleNamespace(
            recipe_page=lambda *args: calls.append(("page", args)) or 10,
            recipe_detail=lambda *args: calls.append(("detail", args)) or 11,
            recipe_profile_save=lambda *args: calls.append(("save", args)) or 12,
            recipe_selected=lambda: selected,
            job=lambda job_id: {"job_id": job_id, "state": "completed", "kind": "recipe",
                "bytes": json.dumps(dict(staged, profile=profile)).encode()})
        native = NativeTransport({}, "a" * 64, "runtime-a", native_driver=driver)
        route = "/v1/recipes?runtime_id=runtime-a"
        self.assertEqual(self.invoke("GET", route + "&offset=8&limit=4", native=native),
                         (202, {"job_id": 10, "state": "queued"}))
        self.assertEqual(calls[-1], ("page", (8, 4, False, True)))
        self.assertEqual(self.invoke("GET", route + "&recipe_id=sample&revision=3", native=native),
                         (202, {"job_id": 11, "state": "queued"}))
        self.assertEqual(calls[-1], ("detail", ("sample", 3)))
        receipt_route = "/v1/recipes/jobs/11?runtime_id=runtime-a"
        self.assertEqual(self.invoke("GET", receipt_route, native=native)[1]["value"]["profile"],
                         profile)
        body = {"runtime_id": "runtime-a", "action": "revise", "recipe_id": "sample",
                "expected_revision": 3, "name": "Sample", "profile": profile}
        self.assertEqual(self.invoke("POST", "/v1/recipes", body, native=native),
                         (202, {"job_id": 12, "state": "queued"}))
        operation, arguments = calls[-1]
        self.assertEqual((operation, arguments[:3]), ("save", ("sample", 3, "Sample")))
        self.assertEqual(arguments[-3], 1)
        self.assertGreater(len(arguments[-2]), 2000)
        self.assertEqual(json.loads(arguments[-1]), profile)
        self.assertEqual(self.invoke("POST", "/v1/recipes", dict(body, profile={
            "definition": dict(definition, version=99)}), native=native)[0], 400)
        self.assertEqual(self.invoke("GET", route + "&selected=1", native=native),
                         (200, {"recipe": selected}))
        self.assertEqual([action for action, _ in calls], ["page", "detail", "save"])

    def test_view_reads_and_dashboard_actions_are_public(self):
        view = self.View()
        self.assertEqual(self.invoke('GET', '/v1/task-view', task_view=view)[0], 200)
        navigated = self.invoke('POST', '/v1/task-view/actions',
            {'runtime_id': 'runtime-a', 'action': 'right'}, task_view=view)
        self.assertEqual(navigated[0], 200)
        self.assertEqual(view.actions, [('right', None, None, None)])
        accepted = self.invoke('POST', '/v1/task-view/actions',
            {'runtime_id': 'runtime-a', 'action': 'override', 'enabled': False},
            token=True, task_view=view)
        self.assertEqual(accepted[0], 200)
        self.assertEqual(view.actions[-1], ('override', False, None, None))
        selected = self.invoke('POST', '/v1/task-view/actions',
            {'runtime_id': 'runtime-a', 'action': 'select_recipe',
             'recipe_id': 'light', 'revision': 2}, token=True, task_view=view)
        self.assertEqual(selected[0], 200)
        self.assertEqual(view.actions[-1], ('select_recipe', None, 'light', 2))
        idle_override = self.invoke('POST', '/v1/task-view/actions',
            {'runtime_id': 'runtime-a', 'action': 'pump_strength_override',
             'percent': 0, 'expected_shot_id': None,
             'expected_idle_generation': 7}, token=True, task_view=view)
        self.assertEqual(idle_override[0], 200)
        self.assertEqual(view.pump_actions[-1],
            ('pump_strength_override', 0, None, 7))
        active_reset = self.invoke('POST', '/v1/task-view/actions',
            {'runtime_id': 'runtime-a', 'action': 'pump_strength_reset',
             'expected_shot_id': 'shot-live',
             'expected_idle_generation': None}, token=True, task_view=view)
        self.assertEqual(active_reset[0], 200)
        self.assertEqual(view.pump_actions[-1],
            ('pump_strength_reset', None, 'shot-live', None))
        invalid_scope = self.invoke('POST', '/v1/task-view/actions',
            {'runtime_id': 'runtime-a', 'action': 'pump_strength_override',
             'percent': 101, 'expected_shot_id': 'shot-live',
             'expected_idle_generation': 7}, token=True, task_view=view)
        self.assertEqual(invalid_scope[0], 400)

    def test_wake_config_and_action_responses_never_echo_the_webhook_url(self):
        wake = self.Wake()
        url = 'http://homeassistant.local/api/webhook/private-value'
        self.assertEqual(self.invoke('GET', '/v1/wake', wake=wake)[0], 200)
        configured = self.invoke('PUT', '/v1/wake',
            {'method': 'POST', 'url': url}, wake=wake)
        self.assertEqual(configured[0], 200)
        self.assertEqual(wake.urls, [('POST', url)])
        self.assertNotIn(url, str(configured[1]))
        queued = self.invoke('POST', '/v1/wake',
            {'runtime_id': 'runtime-a', 'request_id': 'wake-1'},
            wake=wake)
        self.assertEqual(queued, (202, {'request_id': 'wake-1', 'state': 'queued'}))
        self.assertEqual(wake.requests, [('runtime-a', 'wake-1')])

    def test_machine_power_settings_and_activity_are_public_typed_routes(self):
        power = self.MachinePower()
        loaded = self.invoke("GET", "/v1/power", machine_power_service=power)
        self.assertEqual(loaded[0], 200)
        self.assertEqual(loaded[1]["revision"], 4)
        self.assertEqual(connection._live_state_json_value({
            "machine_power": loaded[1]})["machine_power"], loaded[1])
        saved = self.invoke("PUT", "/v1/power", {
            "runtime_id": "runtime-a", "revision": 4, "enabled": True,
            "host": "192.168.1.8",
            "expected_device_id": "shellyplugsg3-001122334455",
            "no_shot_minutes": 60, "after_shot_minutes": 15},
            machine_power_service=power)
        self.assertEqual(saved[0], 200)
        self.assertEqual(power.settings[0:2], ("runtime-a", 4))
        power.busy = True
        busy = self.invoke("PUT", "/v1/power", {
            "runtime_id": "runtime-a", "revision": 5, "enabled": True,
            "host": "192.168.1.8",
            "expected_device_id": "shellyplugsg3-001122334455",
            "no_shot_minutes": 60, "after_shot_minutes": 15},
            machine_power_service=power)
        self.assertEqual(busy[0], 409)
        activity = self.invoke("POST", "/v1/power/activity",
            {"runtime_id": "runtime-a"}, machine_power_service=power)
        self.assertEqual(activity, (200, {"accepted": True}))
        self.assertEqual(power.activities, [("runtime-a", "browser")])

    def test_public_power_settings_accept_ascii_shelly_id_and_reject_unicode(self):
        class Storage:
            def __init__(self): self.saves = []
            def load(self): return {"state": "absent"}
            def save(self, settings): self.saves.append(dict(settings))

        storage = Storage()
        service = machine_power.MachinePowerService(
            "runtime-a", lambda: None, lambda: None, storage=storage)
        valid = self.invoke("PUT", "/v1/power", {
            "runtime_id": "runtime-a", "revision": 1, "enabled": True,
            "host": "192.168.1.8",
            "expected_device_id": "shellyplugsg3-0200000000a3",
            "no_shot_minutes": 60, "after_shot_minutes": 15},
            machine_power_service=service)
        self.assertEqual(valid[0], 200)
        self.assertEqual(storage.saves[0]["expected_device_id"],
                         "shellyplugsg3-0200000000a3")

        for device_id in ("shellyplugsg3-0200000000a3é",
                          "shellyplugsg3-0200000000a3!"):
            with self.subTest(device_id=device_id):
                invalid = self.invoke("PUT", "/v1/power", {
                    "runtime_id": "runtime-a", "revision": 2,
                    "enabled": True, "host": "192.168.1.8",
                    "expected_device_id": device_id,
                    "no_shot_minutes": 60, "after_shot_minutes": 15},
                    machine_power_service=service)
                self.assertEqual(invalid[0], 400)
        self.assertEqual(len(storage.saves), 1)

    def test_output_stop_update_uses_revisioned_runout_and_delay(self):
        calls = []
        class Control:
            def output_stop_update(self, *args):
                calls.append(args)
                result = {'enabled': True, 'target_g': None,
                        'runout_g': args[5] if len(args) > 5 else 0.0,
                        'delay_ms': args[6] if len(args) > 6 else 500}
                if len(args) > 2 and args[2] == "stop-pending":
                    result["result"] = {"state": "pending"}
                return result
        control_service = Control()
        body = {'runtime_id': 'runtime-a', 'client_id': 'client-a',
                'request_id': 'stop-1', 'expected_revision': 0,
                'enabled': True, 'runout_g': 6.0, 'delay_ms': 750}
        payload = json.dumps(body).encode()
        request = Request('POST', '/v1/auto-stop',
                          {'content-length': str(len(payload))})
        asyncio.run(connection._application(request, Stream(payload), object(),
            'secret-token', Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1], (200,
            {'enabled': True, 'target_g': None,
             'runout_g': 6.0, 'delay_ms': 750}))
        self.assertEqual(calls, [
            ("runtime-a", "client-a", "stop-1", 0, True, 6.0, 750, False)])

        legacy_body = {key: value for key, value in body.items()
                       if key not in ("runout_g", "delay_ms")}
        legacy_body["request_id"] = "stop-legacy"
        payload = json.dumps(legacy_body).encode()
        request = Request('POST', '/v1/auto-stop',
                          {'content-length': str(len(payload))})
        asyncio.run(connection._application(request, Stream(payload), object(),
            'secret-token', Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 200)
        self.assertEqual(calls[-1],
            ("runtime-a", "client-a", "stop-legacy", 0, True, None, None, False))

        pending_body = dict(body, request_id="stop-pending")
        payload = json.dumps(pending_body).encode()
        request = Request('POST', '/v1/auto-stop',
                          {'content-length': str(len(payload))})
        asyncio.run(connection._application(request, Stream(payload), object(),
            'secret-token', Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 202,
                         "async persistence returns a pending receipt")

        invalid_settings = dict(legacy_body, request_id="stop-null",
                                runout_g=None)
        payload = json.dumps(invalid_settings).encode()
        request = Request('POST', '/v1/auto-stop',
                          {'content-length': str(len(payload))})
        asyncio.run(connection._application(request, Stream(payload), object(),
            'secret-token', Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 400)
        self.assertEqual(self.replies[-1][1]["error"]["code"],
                         "invalid_output_stop_settings")

        body['target_g'] = 36.0
        payload = json.dumps(body).encode()
        request = Request('POST', '/v1/auto-stop',
                          {'content-length': str(len(payload))})
        asyncio.run(connection._application(request, Stream(payload), object(),
            'secret-token', Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 400,
                         "recipe output is the only stop threshold source")
        self.assertEqual(len(calls), 3)

        discovery = SimpleNamespace(workspace_id="workspace-a",
            runtime_id="runtime-a", limits={},
            framework=SimpleNamespace(describe=lambda: {}), status=lambda: {})
        request = Request('GET', '/v1/discovery', {
            'authorization': 'Bearer secret-token'})
        asyncio.run(connection._application(request, Stream(b''), object(),
            'secret-token', Native(), lambda: {}, discovery))
        output_stop = self.replies[-1][1]["output_stop"]
        self.assertTrue(output_stop["enabled_default"])
        self.assertEqual(output_stop["settings_persistence"],
                         "stored across restarts; defaults used when no record exists")
        self.assertIn("202 pending", output_stop["update_receipt"])
        self.assertIn("runout_g", output_stop["request_fields"])
        self.assertIn("delay_ms", output_stop["request_fields"])

    def test_target_flow_api_is_revision_fenced_and_discovered(self):
        calls = []
        calibration_calls = []
        snapshot = {"available": True, "runtime_id": "runtime-a",
                    "enabled": True, "delay_ms": 2750, "revision": 0,
                    "settings": dict(DEFAULT_TARGET_FLOW_SETTINGS),
                    "state": "waiting_for_shot", "reason": "waiting_for_shot",
                    "settings_persistence_state": "default",
                    "settings_persistence":
                        "stored across restarts; defaults used when no record exists"}
        class Control:
            def pump_flow_snapshot(self, include_requests=True):
                return dict(snapshot)
            def pump_flow_update(self, *args):
                if args[3] != snapshot["revision"]:
                    error = RuntimeError("stale target-flow revision")
                    error.code = "stale_revision"
                    raise error
                calls.append(args)
                snapshot.update({"enabled": args[4]["enabled"],
                                 "delay_ms": args[4]["delay_ms"],
                                 "settings": dict(args[4]),
                                 "revision": snapshot["revision"] + 1,
                                 "settings_persistence_state": "pending"})
                result = dict(snapshot)
                result["request_id"] = args[2]
                result["requests"] = [{"client_id": args[1],
                    "request_id": args[2], "state": "pending"}]
                result["result"] = {"state": "pending",
                                    "native_state": "accepted"}
                return result
            def submit_pump_flow_calibration(self, *args):
                calibration_calls.append(args)
                return {"state": "queued"}
            def owner_request_status(self, request):
                return "complete", {"accepted": True,
                    "calibration": {"state": "running",
                                    "kind": calibration_calls[-1][3]}}, None
            def register_owner_request_waiter(self, _request, _waiter):
                return True
            def owner_request_wait_status(self, request):
                return self.owner_request_status(request)
            def unregister_owner_request_waiter(self, _request, _waiter):
                return None
        control_service = Control()
        request = Request("GET", "/v1/auto-flow", {})
        asyncio.run(connection._application(request, Stream(b""), object(),
            "secret-token", Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 200)
        self.assertTrue(self.replies[-1][1]["enabled"])
        self.assertEqual(self.replies[-1][1]["delay_ms"], 2750)

        state_request = Request("GET", "/v1/state", {})
        asyncio.run(connection._application(state_request, Stream(b""), object(),
            "secret-token", Native(),
            lambda: {"runtime_id": "runtime-a", "machine": {}},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 200)
        self.assertTrue(self.replies[-1][1]["target_flow"]["available"])
        self.assertNotIn("requests", self.replies[-1][1]["target_flow"],
                         "live state carries the bounded flow snapshot without its journal")

        def post_flow(values):
            payload = json.dumps(values, separators=(",", ":")).encode()
            request = Request("POST", "/v1/auto-flow", {
                "content-type": "application/json",
                "content-length": str(len(payload))})
            asyncio.run(connection._application(request, Stream(payload), object(),
                "secret-token", Native(), lambda: {},
                control_service=control_service))
            return self.replies[-1]

        flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        flow_settings.update({"enabled": True, "delay_ms": 750})
        body = {"runtime_id": "runtime-a", "client_id": "browser-a",
                "request_id": "flow-1", "expected_revision": 0,
                "settings": flow_settings}
        response = post_flow(body)
        self.assertEqual(response[0], 202)
        self.assertEqual(response[1]["enabled"], True)
        self.assertEqual(response[1]["delay_ms"], 750)
        self.assertEqual(response[1]["settings"], flow_settings)
        self.assertEqual(response[1]["revision"], 1)
        self.assertEqual(response[1]["settings_persistence_state"], "pending")
        self.assertEqual(response[1]["result"], {
            "state": "pending", "native_state": "accepted"})
        self.assertEqual(calls, [
            ("runtime-a", "browser-a", "flow-1", 0, flow_settings)])

        stale_settings = dict(flow_settings, enabled=False)
        stale = dict(body, request_id="flow-stale", expected_revision=0,
                     settings=stale_settings)
        response = post_flow(stale)
        self.assertEqual(response[0], 409)
        self.assertEqual(response[1]["error"]["code"], "stale_revision")
        self.assertEqual(len(calls), 1)

        calibration_body = {"runtime_id": "runtime-a", "client_id": "browser-a",
                            "request_id": "cal-1", "kind": "flow"}
        payload = json.dumps(calibration_body, separators=(",", ":")).encode()
        calibration_request = Request("POST", "/v1/auto-flow/calibration", {
            "content-type": "application/json",
            "content-length": str(len(payload))})
        asyncio.run(connection._application(calibration_request, Stream(payload),
            object(), "secret-token", Native(), lambda: {},
            control_service=control_service))
        self.assertEqual(self.replies[-1][0], 202)
        self.assertEqual(self.replies[-1][1]["calibration"]["state"], "running")
        self.assertEqual(calibration_calls, [
            ("runtime-a", "browser-a", "cal-1", "flow")])

        invalid_settings = dict(flow_settings,
                                log_flow_observation_noise_sd=1.1)
        invalid = dict(body, request_id="flow-null", settings=invalid_settings)
        response = post_flow(invalid)
        self.assertEqual(response[0], 400)
        self.assertEqual(response[1]["error"]["code"],
                         "invalid_target_flow_settings")
        self.assertEqual(len(calls), 1)

        discovery = SimpleNamespace(workspace_id="workspace-a",
            runtime_id="runtime-a", limits={},
            framework=SimpleNamespace(describe=lambda: {}), status=lambda: {})
        request = Request("GET", "/v1/discovery", {
            "authorization": "Bearer secret-token"})
        asyncio.run(connection._application(request, Stream(b""), object(),
            "secret-token", Native(), lambda: {}, discovery))
        descriptor = self.replies[-1][1]["target_flow"]
        self.assertTrue(descriptor["enabled_default"])
        self.assertEqual(descriptor["delay_default_ms"], 2750)
        self.assertEqual(descriptor["settings_persistence"],
                         "stored across restarts; defaults used when no record exists")
        self.assertIn("result.native_state=accepted",
                      descriptor["update_receipt"])
        self.assertIn("unknown outcomes are not replayed",
                      descriptor["update_receipt"])
        self.assertEqual(descriptor["target_basis"],
                         "selected recipe target_output_g / target_time_s")
        self.assertIn("delay_ms", descriptor["request_fields"])
        self.assertIn("drive_exponent", descriptor["request_fields"])
        self.assertIn("pressure_coefficient_per_bar",
                      descriptor["request_fields"])
        self.assertEqual(descriptor["calibration"],
                         "POST /v1/auto-flow/calibration")
