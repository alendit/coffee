import asyncio
import sys
import hashlib
import json
import shutil
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "firmware"))

import coffee_control
import coffee_control_runtime
import lcc_protocol
import machine_data
from firmware.native_transport import NativeTransport
from firmware.workspace import Workspace
from tools.native_protocol import NATIVE_PROTOCOL
from tools.native_events import NATIVE_MACHINE_EVENTS

lcc_protocol.DEFAULT_REGISTRY.native = NATIVE_PROTOCOL


class FakeOwnerSignal:
    """Coalesced wait/wake contract used by ControlService host witnesses."""
    def __init__(self):
        self.condition = threading.Condition()
        self.pending = False
        self.flow_learning_pending = False
        self.gives = 0
        self.takes = 0

    def wake(self):
        with self.condition:
            self.gives += 1
            self.pending = True
            self.condition.notify()

    def wait(self, timeout_ms=None):
        with self.condition:
            if not self.pending:
                timeout = None if timeout_ms is None else timeout_ms / 1000.0
                self.condition.wait(timeout)
            self.pending = False
            flow_learning_pending = self.flow_learning_pending
            self.flow_learning_pending = False
            self.takes += 1
            return flow_learning_pending


class FakeControlDriver:
    def __init__(self):
        self.generation = 0
        self.receipts = {}
        self.observations = []
        self.lost = 0
        self.renewals = 0
        self.closes = 0
        self.published = []
        self.service_requests = []
        self.machine_records = []
        self.machine_lost = 0
        self._native_events = NATIVE_MACHINE_EVENTS
        self.publish_requests = {}
        self.fail_publish_response = False
        self.now_us = 100000
        self.control_open_calls = []
        self.owner_signal = FakeOwnerSignal()

    def control_owner_wake(self):
        self.owner_signal.wake()

    def control_owner_wait(self, timeout_ms=None):
        return self.owner_signal.wait(timeout_ms)

    def control_open(self, session_id, runtime_id, profile_revision, lease_ms,
                     service_session=None):
        self.control_open_calls.append((session_id, service_session))
        return {"session_id": session_id, "run_generation": 7,
                "generation": 0, "lease_ms": lease_ms}

    def control_service(self, session_id, request_id, payload):
        receipt = {"state": "accepted", "request_id": request_id,
                   "generation": 1, "control_result": 0,
                   "duplicate": False}
        self.service_requests.append(bytes(payload))
        self.receipts[request_id] = receipt
        return receipt

    def machine_events(self, after_sequence, limit):
        records = [item for item in self.machine_records
                   if item["sequence"] > after_sequence][:limit]
        return {"newest_sequence": self.machine_records[-1]["sequence"]
                if self.machine_records else after_sequence,
                "lost": 0, "records": records}

    def machine_events_filtered(self, after_sequence, limit, direction_mask,
                                signal_mask, kind_mask, view, baseline_state):
        self._native_events.set_batch(self.machine_records, self.machine_lost)
        return self._native_events.machine_events_filtered(
            after_sequence, limit, direction_mask, signal_mask, kind_mask,
            view, baseline_state)

    def protocol_validate_frame(self, frame_name, frame):
        return NATIVE_PROTOCOL.protocol_validate_frame(frame_name, frame)

    def protocol_decode_frame(self, frame_name, frame):
        return NATIVE_PROTOCOL.protocol_decode_frame(frame_name, frame)

    def protocol_decode_signal(self, signal_name, frame):
        return NATIVE_PROTOCOL.protocol_decode_signal(signal_name, frame)

    def protocol_encode_signal(self, signal_name, value):
        return NATIVE_PROTOCOL.protocol_encode_signal(signal_name, value)

    def protocol_repair_frame(self, frame_name, frame):
        return NATIVE_PROTOCOL.protocol_repair_frame(frame_name, frame)

    def protocol_make_frame(self, frame_name, payload):
        return NATIVE_PROTOCOL.protocol_make_frame(frame_name, payload)

    def snapshot(self):
        return {"temperature_c": 93.0, "sequence": 50,
                "sample_age_ms": 20}

    def control_publish(self, session_id, expected_generation, request_id, payload):
        prior = self.publish_requests.get(request_id)
        if prior is not None:
            prior_generation, prior_payload, prior_receipt = prior
            if expected_generation != prior_generation or bytes(payload) != prior_payload:
                raise ValueError("control request_id conflicts")
            replay = dict(prior_receipt)
            replay["duplicate"] = True
            return replay
        if expected_generation != self.generation:
            raise ValueError("stale generation")
        self.generation += 1
        receipt = {"state": "accepted", "request_id": request_id,
                   "generation": self.generation, "payload_bytes": len(payload),
                   "duplicate": False}
        self.receipts[request_id] = receipt
        self.publish_requests[request_id] = (
            expected_generation, bytes(payload), receipt)
        self.published.append(bytes(payload))
        if self.fail_publish_response:
            self.fail_publish_response = False
            raise RuntimeError("simulated lost publish response")
        return receipt

    def control_inject(self, session_id, direction, frame, request_id, deadline_ms):
        receipt = {"state": "queued", "request_id": request_id,
                   "direction": direction, "deadline_ms": deadline_ms,
                   "frame": bytes(frame)}
        self.receipts[request_id] = receipt
        return receipt

    def control_poll(self, session_id, limit):
        result = self.observations[:limit]
        del self.observations[:len(result)]
        return {"records": result, "lost": self.lost}

    def control_renew(self, session_id, request_id, lease_ms):
        self.renewals += 1
        result = {"state": "accepted", "request_id": request_id,
                  "lease_ms": lease_ms}
        self.receipts[request_id] = result
        return result

    def control_status(self, session_id):
        return {"session_id": session_id, "generation": self.generation,
                "active": True, "expired": False, "now_us": self.now_us,
                "lease_expires_us": self.now_us + 60000000}

    def control_receipt(self, session_id, request_id):
        return self.receipts.get(request_id, {"request_id": request_id,
                                               "state": "unknown"})

    def control_close(self, session_id, request_id):
        self.closes += 1
        result = {"request_id": request_id, "state": "closed"}
        self.receipts[request_id] = result
        return result


class FakeTransport:
    runtime_id = "runtime-a"
    profile_revision = "profile-a"
    protocol_validate_frame = NATIVE_PROTOCOL.protocol_validate_frame
    protocol_decode_frame = NATIVE_PROTOCOL.protocol_decode_frame
    protocol_decode_signal = NATIVE_PROTOCOL.protocol_decode_signal
    protocol_encode_signal = NATIVE_PROTOCOL.protocol_encode_signal
    protocol_repair_frame = NATIVE_PROTOCOL.protocol_repair_frame
    protocol_make_frame = NATIVE_PROTOCOL.protocol_make_frame

    def __init__(self):
        self.driver = FakeControlDriver()
        self._native_events = NATIVE_MACHINE_EVENTS
        self.owner_signal = FakeOwnerSignal()

    def _control_owner_wake(self):
        self.owner_signal.wake()

    def _control_owner_wait(self, timeout_ms=None):
        return self.owner_signal.wait(timeout_ms)

    def service_request(self, session_id, request_id, payload):
        return self.driver.control_service(session_id, request_id, payload)

    def snapshot(self):
        return {"temperature_c": 93.0, "sequence": 50,
                "sample_age_ms": 20}

    def machine_events(self, after_sequence=0, limit=16):
        records = [event for event in self.driver.machine_records
                   if event["sequence"] > after_sequence][:limit]
        return {"newest_sequence": self.driver.machine_records[-1]["sequence"]
                if self.driver.machine_records else after_sequence,
                "lost": 0, "records": records}

    def machine_events_filtered(self, after_sequence, limit, direction_mask,
                                signal_mask, kind_mask, view, baseline_state):
        self._native_events.set_batch(self.driver.machine_records,
                                      self.driver.machine_lost)
        return self._native_events.machine_events_filtered(
            after_sequence, limit, direction_mask, signal_mask, kind_mask,
            view, baseline_state)

    def _require_driver(self):
        return self.driver


def workspace_transport(driver):
    profile = json.loads((ROOT / "firmware/hardware.json").read_text())
    raw = (json.dumps(profile, sort_keys=True, separators=(",", ":")) +
           "\n").encode()
    revision = hashlib.sha256(raw).hexdigest()
    return profile, raw, revision


def _frame(name, seed):
    descriptor = lcc_protocol.frame_descriptor(name)
    payload = bytes((seed + index) & 0x7f
                    for index in range(descriptor["length"] - 2))
    return lcc_protocol.make_frame(name, payload)


def _rule(rule_id, direction, offset, mask, value):
    return {"id": rule_id, "direction": direction, "action": "patch",
            "frame": ("lcc_command" if direction == "lcc_to_gicar"
                      else "gicar_reply"),
            "patch": {offset: (mask, value)}}


def _gicar_machine_event(sequence, button):
    original = bytearray(18)
    original[0] = 0x81
    original[1] = 0x08 if button else 0
    original[17] = sum(original[:17]) & 0x7f
    output = bytearray(original)
    output[1] &= 0xf7
    output[17] = sum(output[:17]) & 0x7f
    return {"sequence": sequence, "frame_id": sequence,
            "kind": "frame", "direction": "gicar_to_lcc",
            "action": "patch" if button else "pass",
            "rx_us": sequence * 1000,
            "original": bytes(original), "output": bytes(output),
            "output_length": 18, "owner_ids": []}


def _lcc_machine_event(sequence, original_lights, output_lights):
    original = bytearray((0x80, 0, original_lights, 0, 0))
    original[4] = sum(original[:4]) & 0x7f
    output = bytearray(original)
    output[2] = output_lights
    output[4] = sum(output[:4]) & 0x7f
    return {"sequence": sequence, "frame_id": sequence, "kind": "frame",
            "direction": "lcc_to_gicar", "action": "patch",
            "rx_us": sequence * 1000, "original": bytes(original),
            "output": bytes(output), "output_length": 5, "owner_ids": []}


class ProtocolTests(unittest.TestCase):
    def test_live_actuator_frames_decode_with_confirmed_mapping(self):
        registry = lcc_protocol.DEFAULT_REGISTRY
        pump = bytes.fromhex("8000170017")
        valve = bytes.fromhex("8000270027")
        for frame in (pump, valve):
            self.assertEqual(lcc_protocol.decode_frame("lcc_command", frame)["bytes"], frame)
        self.assertTrue(registry.decode_signal("brew_path_pump", pump))
        self.assertFalse(registry.decode_signal("brew_path_valve", pump))
        self.assertFalse(registry.decode_signal("brew_path_pump", valve))
        self.assertTrue(registry.decode_signal("brew_path_valve", valve))
        for name in ("brew_path_pump", "brew_path_valve", "light_group"):
            self.assertEqual(registry.signal_descriptor(name)["evidence"], "confirmed")
        for name in ("heater_request", "manometer_light", "hot_water_button"):
            self.assertEqual(registry.signal_descriptor(name)["evidence"], "inferred")

    def test_frames_round_trip_and_reject_checksum_corruption(self):
        for name in ("lcc_command", "gicar_reply"):
            frame = _frame(name, 4)
            self.assertTrue(lcc_protocol.validate_frame(name, frame))
            self.assertEqual(lcc_protocol.decode_frame(name, frame)["bytes"], frame)
            damaged = bytearray(frame)
            damaged[1] ^= 1
            self.assertFalse(lcc_protocol.validate_frame(name, damaged))

    def test_plan_combines_both_directions_and_named_override(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        session = service.open("session-a", "runtime-a", "profile-a")
        gicar_rule = _rule(23, "gicar_to_lcc", 3, 0x04, 0x04)
        first = session.apply([gicar_rule], 0, 1)
        self.assertEqual(first["generation"], 1)
        second = session.set("heater_request", False, 1, 2)
        self.assertEqual(second["generation"], 2)
        self.assertEqual(len(transport.driver.published), 2)
        self.assertTrue(transport.driver.published[-1].startswith(b"CCP1"))
        # The compiled update retained the explicit Gicar rule and added the
        # named LCC bit edit; both descriptors are present in the full plan.
        self.assertEqual(session._rules[0]["id"], 23)
        self.assertFalse(session._signals["heater_request"])
        self.assertEqual(session.status()["generation"], 2)
        self.assertEqual(session.receipt(2)["state"], "accepted")

    def test_service_session_role_is_only_set_by_private_opener(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        service.open("raw-session", "runtime-a", "profile-a")
        service_session = service.manual_control._ensure_service_session()
        self.assertEqual(service_session.session_id, "machine-signals-00000001")
        self.assertEqual(transport.driver.control_open_calls,
                         [("raw-session", None),
                          ("machine-signals-00000001", True)])

    def test_shared_service_claim_program_lifecycle_uses_native_wire(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        claim = service.claim("heater-pid", ["heater_request"],
                              lease_ms=250)
        scheduled = claim.program([{"duration_frames": 1,
            "values": {"heater_request": True}}], hold=True)
        renewed = claim.renew(500)
        cancelled = claim.cancel()
        released = claim.release()
        self.assertEqual([request[4] for request in
                          transport.driver.service_requests], [1, 2, 4, 3, 5])
        self.assertEqual(scheduled["state"], "accepted")
        self.assertEqual(renewed["state"], "accepted")
        self.assertEqual(cancelled["state"], "accepted")
        self.assertEqual(released["state"], "accepted")
        self.assertEqual(transport.driver.renewals, 3)
        self.assertEqual(transport.driver.closes, 1)
        self.assertEqual(service.machine_data.snapshot()["sequence"], 50)
        self.assertEqual(transport.driver.renewals, 3)

    def test_shared_machine_readers_have_independent_edges_and_latest_views(self):
        transport = FakeTransport()
        transport.driver.machine_records = [
            _gicar_machine_event(1, True),
            _gicar_machine_event(2, True),
            _gicar_machine_event(3, False),
            _gicar_machine_event(4, True),
            _gicar_machine_event(5, True),
            _gicar_machine_event(6, False),
            {"kind": "gap", "sequence": 7, "lost": 2,
             "direction": "unknown"},
            _gicar_machine_event(8, True),
            _gicar_machine_event(9, False),
            _gicar_machine_event(10, True),
        ]
        service = coffee_control.ControlService(transport)
        first = service.machine_data.subscribe(after_sequence=0)
        second = service.machine_data.subscribe(after_sequence=0)
        first_batch = first.poll(16)
        second_batch = second.poll(16)
        expected = [("brew_button", "rising", 4),
                    ("brew_button", "falling", 6),
                    ("brew_button", "rising", 10)]
        for batch in (first_batch, second_batch):
            signals = [(item["signal"], item["kind"], item["sequence"])
                       for item in batch["records"]
                       if item.get("kind") in ("rising", "falling")]
            self.assertEqual(signals, expected)
            self.assertTrue(any(item.get("kind") == "gap"
                                for item in batch["records"]))
        snapshot = service.machine_data.snapshot()
        self.assertEqual(snapshot["sequence"], 50)
        self.assertEqual(snapshot["to_lcc"]["frame_id"], 10)
        self.assertTrue(snapshot["to_lcc"]["original"][1] & 0x08)
        self.assertFalse(snapshot["to_lcc"]["output"][1] & 0x08)
        self.assertEqual(transport.driver.renewals, 0)

    def test_busy_snapshot_reads_the_last_complete_event_publication(self):
        service = coffee_control.ControlService(FakeTransport())
        machine_data = service.machine_data
        machine_data._lock.acquire()
        try:
            # Model a drain that has updated one direction but has not yet
            # published its sequence and other direction.
            machine_data._latest["gicar_to_lcc"] = {
                "sequence": 1, "owner_ids": [7]}
            machine_data._latest_sequence = 1
            snapshot = machine_data.snapshot()
        finally:
            machine_data._lock.release()

        self.assertIsNone(snapshot["to_lcc"],
                          "busy readers use the previous complete cache tuple")
        self.assertEqual(snapshot["machine_event_sequence"], 0)
        self.assertEqual(snapshot["machine_event_gaps"], 0)

    def test_snapshot_releases_event_drain_lock_before_native_copy(self):
        class BlockingNative:
            def __init__(self):
                self.value = {"temperature_c": 92.5}
                self.entered = threading.Event()
                self.resume = threading.Event()
                self.block_once = True

            def machine_events(self, cursor, limit):
                return {"records": [], "newest_sequence": cursor, "lost": 0}

            def snapshot(self):
                if self.block_once:
                    self.block_once = False
                    self.entered.set()
                    if not self.resume.wait(1):
                        raise RuntimeError("test did not release native snapshot")
                return self.value

        native = BlockingNative()
        service = machine_data.MachineDataService(native)
        results, errors = [], []

        def take_snapshot():
            try:
                results.append(service.snapshot())
            except Exception as exc:
                errors.append(exc)

        worker = threading.Thread(target=take_snapshot)
        worker.start()
        acquired = False
        try:
            self.assertTrue(native.entered.wait(1),
                            "snapshot did not reach the native provider")
            acquired = service._lock.acquire(0)
            self.assertTrue(acquired,
                            "the event-drain lock must be free during native snapshot")
        finally:
            if acquired:
                service._lock.release()
            native.resume.set()
            worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        results[0]["temperature_c"] = -1
        self.assertEqual(service.snapshot()["temperature_c"], 92.5,
                         "public snapshots remain detached from external providers")

    def test_machine_callbacks_use_registry_views_tail_gaps_and_step_dispatch(self):
        transport = FakeTransport()
        transport.driver.machine_records = [_gicar_machine_event(1, True)]
        service = coffee_control.ControlService(transport)
        original_a = []
        original_b = []
        forwarded = []
        failures = []

        def fail(_event):
            failures.append("called")
            raise RuntimeError("subscriber failure")

        first = service.machine_data.subscribe(callback=original_a.append,
            signals=["brew_button"], kinds=["rising", "falling"])
        second = service.machine_data.subscribe(callback=original_b.append,
            signals=["brew_button"], kinds=["rising", "falling"])
        output = service.machine_data.subscribe(callback=forwarded.append,
            signals=["brew_button"], kinds=["rising", "falling"],
            view="output")
        broken = service.machine_data.subscribe(callback=fail,
            signals=["brew_button"], kinds=["rising"],
            view="original")
        with self.assertRaises(machine_data.MachineDataError):
            service.machine_data.subscribe(signals=["unknown_signal"])
        # Registration starts at the tail; retained held input cannot replay.
        transport.driver.machine_records.extend([
            _gicar_machine_event(2, True),
            _gicar_machine_event(3, False),
            _gicar_machine_event(4, True),
            {"kind": "gap", "sequence": 5, "lost": 2,
             "direction": "unknown"},
            _gicar_machine_event(6, True),
            _gicar_machine_event(7, False),
            _gicar_machine_event(8, True),
        ])
        before = transport.driver.renewals
        status = service.step(16)
        expected_sequences = [4, 8]
        for events in (original_a, original_b):
            self.assertEqual([item["sequence"] for item in events
                              if item["kind"] == "rising"],
                             expected_sequences)
            self.assertTrue(any(item["kind"] == "gap" and
                                item["sequence"] == 5 for item in events))
            self.assertTrue(all(item.get("view", "original") == "original"
                                for item in events))
        self.assertEqual([item["kind"] for item in forwarded], ["gap"])
        self.assertEqual(failures, ["called", "called", "called"])
        self.assertEqual(broken.last_error, "RuntimeError")
        self.assertEqual(status["machine_callbacks"], 7)
        self.assertEqual(transport.driver.renewals, before)
        self.assertEqual(service.machine_data.events(0, 1)["records"][0]["sequence"], 1)
        snapshot = service.machine_data.snapshot()
        self.assertEqual(transport.driver.renewals, before)

        snapshot["to_lcc"]["owner_ids"].append("mutated")
        isolated = service.machine_data.snapshot()
        self.assertNotIn("mutated", isolated["to_lcc"]["owner_ids"],
                         "HTTP snapshots must not expose the coalesced cache")

        second.close()
        first.close()
        output.close()
        broken.close()
        self.assertEqual(service.machine_data._subscriptions, [])

    def test_machine_subscription_frame_signal_change_filters_output_view(self):
        transport = FakeTransport()
        transport.driver.machine_records = [
            _lcc_machine_event(1, 1, 3),
            _gicar_machine_event(2, False),
            _lcc_machine_event(3, 2, 4),
        ]
        service = coffee_control.ControlService(transport)
        subscription = service.machine_data.subscribe(after_sequence=0,
            signals=["light_group"],
            kinds=["frame", "signal", "change"], view="output",
            directions=["lcc_to_gicar"])
        messages = subscription.poll(8)["records"]
        frames = [item for item in messages if item["kind"] == "frame"]
        signals = [item for item in messages if item["kind"] == "signal"]
        changes = [item for item in messages if item["kind"] == "change"]
        self.assertEqual([item["frame"][2] for item in frames], [3, 4])
        self.assertTrue(all(item["view"] == "output" for item in frames))
        self.assertEqual([item["value"] for item in signals], [3, 4])
        self.assertEqual([(item["previous"], item["value"])
                          for item in changes], [(3, 4)])
        subscription.close()

    def test_internal_batch_readers_dispatch_without_poll_lock_releases(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0
                self.releases = 0

            def acquire(self, *args):
                self.acquires += 1
                return self.lock.acquire(*args)

            def release(self):
                self.releases += 1
                self.lock.release()

        transport = FakeTransport()
        transport.driver.machine_records = [
            _gicar_machine_event(1, True),
            _gicar_machine_event(2, False),
            _gicar_machine_event(3, True),
        ]
        service = coffee_control.ControlService(transport)
        delivered_batches = [[], []]
        subscriptions = [service.machine_data._subscribe_batch(
            callback=lambda records, index=index: delivered_batches[index].append(
                [record["sequence"] for record in records]),
            after_sequence=0, signals=["brew_button"], kinds=["frame"])
            for index in range(2)]
        poll_locks = [CountedLock(), CountedLock()]
        state_locks = [CountedLock(), CountedLock()]
        for index, subscription in enumerate(subscriptions):
            subscription._poll_lock = poll_locks[index]
            subscription._state_lock = state_locks[index]

        result = service.machine_data.dispatch(8)

        self.assertEqual(delivered_batches, [[[1, 2, 3]], [[1, 2, 3]]])
        self.assertEqual(result, {"delivered": 6, "subscriptions": 2})
        self.assertEqual([subscription.cursor for subscription in subscriptions],
                         [3, 3])
        for poll_lock, state_lock in zip(poll_locks, state_locks):
            self.assertEqual((poll_lock.acquires, poll_lock.releases), (0, 0))
            self.assertEqual((state_lock.acquires, state_lock.releases), (0, 0))
        for subscription in subscriptions:
            with self.assertRaises(machine_data.MachineDataError) as rejected:
                subscription.poll(8)
            self.assertEqual(rejected.exception.code, "owner_dispatch_only")
        for index, subscription in enumerate(subscriptions):
            subscription.close()
            self.assertEqual((state_locks[index].acquires,
                              state_locks[index].releases), (1, 1),
                             "close retains its rare publication lock")

    def test_internal_batch_close_during_native_read_suppresses_commit(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0
                self.releases = 0

            def acquire(self, *args):
                self.acquires += 1
                return self.lock.acquire(*args)

            def release(self):
                self.releases += 1
                self.lock.release()

        transport = FakeTransport()
        transport.driver.machine_records = [_gicar_machine_event(1, True)]
        service = coffee_control.ControlService(transport)
        entered, release = threading.Event(), threading.Event()
        delivered = []
        errors = []
        original_filtered = transport.machine_events_filtered

        def delayed_filtered(*args):
            entered.set()
            if not release.wait(2):
                raise RuntimeError("test internal poll release timed out")
            return original_filtered(*args)

        transport.machine_events_filtered = delayed_filtered
        subscription = service.machine_data._subscribe_batch(
            callback=delivered.extend, after_sequence=0,
            signals=["brew_button"], kinds=["frame"])
        poll_lock = CountedLock()
        state_lock = CountedLock()
        subscription._poll_lock = poll_lock
        subscription._state_lock = state_lock

        def dispatch():
            try:
                service.machine_data.dispatch(8)
            except Exception as exc:
                errors.append(exc)

        worker = threading.Thread(target=dispatch)
        worker.start()
        self.assertTrue(entered.wait(1), "dispatch did not reach native filter")
        subscription.close()
        release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(subscription.closed)
        self.assertEqual(subscription.cursor, 0,
                         "close before native return prevents cursor commit")
        self.assertEqual(delivered, [],
                         "a closed private reader cannot admit its callback")
        self.assertEqual((poll_lock.acquires, poll_lock.releases), (0, 0))
        self.assertEqual((state_lock.acquires, state_lock.releases), (1, 1),
                         "only close takes the state publication lock")
        self.assertEqual(service.machine_data._subscriptions_snapshot, ())

    def test_dispatch_skips_filtered_polls_until_the_event_ring_advances(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0
                self.releases = 0

            def acquire(self, *args):
                self.acquires += 1
                return self.lock.acquire(*args)

            def release(self):
                self.releases += 1
                self.lock.release()

        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        callbacks = []
        filtered_cursors = []
        event_scan_cursors = []
        original_events = transport.machine_events
        original_filtered = transport.machine_events_filtered

        def count_event_scans(after_sequence, limit):
            event_scan_cursors.append(after_sequence)
            return original_events(after_sequence, limit)

        def count_filtered(*args):
            filtered_cursors.append(args[0])
            return original_filtered(*args)

        transport.machine_events = count_event_scans
        transport.machine_events_filtered = count_filtered
        subscription = service.machine_data.subscribe(after_sequence=0,
            callback=callbacks.append,
            signals=["brew_button"], kinds=["frame"])
        poll_lock = CountedLock()
        state_lock = CountedLock()
        subscription._poll_lock = poll_lock
        subscription._state_lock = state_lock

        service.machine_data.dispatch(8)
        self.assertEqual(filtered_cursors, [],
                         "an unchanged global sequence needs no per-reader poll")
        self.assertEqual(event_scan_cursors, [0])
        self.assertEqual(subscription.cursor, 0)

        transport.driver.machine_records.append(_gicar_machine_event(1, True))
        result = service.machine_data.dispatch(8)
        self.assertEqual(result["delivered"], 1)
        self.assertEqual([event["sequence"] for event in callbacks], [1])
        self.assertEqual(filtered_cursors, [0])
        self.assertEqual(event_scan_cursors, [0, 0])
        self.assertEqual((poll_lock.acquires, poll_lock.releases), (1, 1))
        self.assertEqual((state_lock.acquires, state_lock.releases), (1, 1))

        service.machine_data.dispatch(8)
        self.assertEqual(filtered_cursors, [0],
                         "a completed cursor must not be polled again while idle")
        self.assertEqual(event_scan_cursors, [0, 0, 1],
                         "the scalar gate must advance its independent cursor")
        self.assertEqual((poll_lock.acquires, poll_lock.releases), (1, 1))
        self.assertEqual((state_lock.acquires, state_lock.releases), (1, 1))
        subscription.close()

    def test_dispatch_publishes_scalar_timing_metrics_in_owner_health(self):
        transport = FakeTransport()
        transport.driver.machine_records = [
            _gicar_machine_event(1, False),
            _gicar_machine_event(2, True),
        ]
        service = coffee_control.ControlService(transport)
        batches = [[], []]

        def collect(index):
            def callback(records):
                batches[index].extend(record["sequence"] for record in records)
                if index == 0:
                    time.sleep(0.001)
            return callback

        subscriptions = [service.machine_data._subscribe_batch(
            callback=collect(index), after_sequence=0,
            signals=["brew_button"], kinds=["frame"],
            directions=["gicar_to_lcc"]) for index in range(2)]

        result = service.machine_data.dispatch(8)
        metrics = service.machine_data.dispatch_metrics()

        self.assertEqual(result, {"delivered": 4, "subscriptions": 2})
        self.assertEqual(batches, [[1, 2], [1, 2]])
        self.assertGreater(metrics["native_us"], 0)
        self.assertGreater(metrics["poll_us"], 0)
        self.assertGreater(metrics["callback_us"], 0)
        self.assertEqual(metrics["delivered_records"], 4)
        self.assertEqual(metrics["readers_polled"], 2)
        self.assertEqual(metrics["readers_delivered"], 2)

        health = service.owner_status()
        self.assertEqual(health["machine_dispatch"], metrics)
        health["machine_dispatch"]["delivered_records"] = 99
        self.assertEqual(service.owner_status()["machine_dispatch"]
                         ["delivered_records"], 4,
                         "health callers cannot mutate the owner sample")
        for subscription in subscriptions:
            subscription.close()
        self.assertEqual(service.machine_data.dispatch(8),
                         {"delivered": 0, "subscriptions": 0})
        self.assertEqual(service.machine_data.dispatch_metrics(), {
            "native_us": 0, "poll_us": 0, "callback_us": 0,
            "delivered_records": 0, "readers_polled": 0,
            "readers_delivered": 0})

    def test_concurrent_direct_poll_cannot_overwrite_dispatch_timing(self):
        transport = FakeTransport()
        transport.driver.machine_records = [_gicar_machine_event(1, True)]
        service = coffee_control.ControlService(transport)
        callbacks = []
        entered, release = threading.Event(), threading.Event()
        original_filtered = transport.machine_events_filtered
        errors = []

        def delayed_filtered(*args):
            entered.set()
            if not release.wait(2):
                raise RuntimeError("test filtered poll release timed out")
            return original_filtered(*args)

        transport.machine_events_filtered = delayed_filtered
        subscription = service.machine_data.subscribe(after_sequence=0,
            callback=callbacks.append, signals=["brew_button"],
            kinds=["frame"])

        def dispatch():
            try:
                service.machine_data.dispatch(8)
            except Exception as exc:
                errors.append(exc)

        worker = threading.Thread(target=dispatch)
        worker.start()
        self.assertTrue(entered.wait(1), "dispatch did not reach native filter")
        with self.assertRaises(machine_data.MachineDataError) as busy:
            subscription.poll(8)
        self.assertEqual(busy.exception.code, "subscription_busy")
        release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertEqual([event["sequence"] for event in callbacks], [1])
        metrics = service.machine_data.dispatch_metrics()
        self.assertGreater(metrics["native_us"], 0,
                           "the dispatch-local native timer survives a busy poll")
        self.assertEqual(metrics["delivered_records"], 1)
        subscription.close()

    def test_subscription_close_during_filtered_poll_suppresses_delivery(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        transport.driver.machine_records = [_gicar_machine_event(1, True)]
        entered, release = threading.Event(), threading.Event()
        callbacks = []
        errors = []
        original_filtered = transport.machine_events_filtered

        def delayed_filtered(*args):
            entered.set()
            if not release.wait(2):
                raise RuntimeError("test poll release timed out")
            return original_filtered(*args)

        transport.machine_events_filtered = delayed_filtered
        subscription = service.machine_data.subscribe(after_sequence=0,
            callback=callbacks.append, signals=["brew_button"],
            kinds=["frame"])

        def dispatch():
            try:
                service.machine_data.dispatch(8)
            except Exception as exc:
                errors.append(exc)

        worker = threading.Thread(target=dispatch)
        worker.start()
        self.assertTrue(entered.wait(1), "dispatch did not reach filtered poll")
        subscription.close()
        release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(subscription.closed)
        self.assertEqual(callbacks, [],
                         "a poll that loses the close race cannot publish events")
        self.assertEqual(service.machine_data._subscriptions_snapshot, ())

    def test_callback_can_close_and_replace_its_subscription(self):
        transport = FakeTransport()
        transport.driver.machine_records = [_gicar_machine_event(1, True)]
        service = coffee_control.ControlService(transport)
        old_events = []
        new_events = []
        old = [None]
        new = [None]

        def replace(event):
            old_events.append(event)
            old[0].close()
            new[0] = service.machine_data.subscribe(callback=new_events.append,
                signals=["brew_button"], kinds=["frame"])

        old[0] = service.machine_data.subscribe(after_sequence=0,
            callback=replace, signals=["brew_button"], kinds=["frame"])
        service.machine_data.dispatch(8)
        self.assertEqual([event["sequence"] for event in old_events], [1])
        self.assertEqual(new_events, [],
                         "a subscription added in a callback starts next dispatch")
        self.assertTrue(old[0].closed)
        self.assertEqual(new[0].cursor, 1)

        transport.driver.machine_records.append(_gicar_machine_event(2, False))
        service.machine_data.dispatch(8)
        self.assertEqual([event["sequence"] for event in new_events], [2])
        self.assertEqual([event["sequence"] for event in old_events], [1])
        new[0].close()

    def test_native_transport_exposes_claim_free_cursor_and_service_request(self):
        driver = FakeControlDriver()
        profile, raw, revision = workspace_transport(driver)
        transport = NativeTransport(profile, revision, "runtime-a", driver, raw)
        driver.machine_records = [_gicar_machine_event(1, False)]
        events = transport.machine_events(0, 4)
        self.assertEqual(events["records"][0]["sequence"], 1)
        self.assertEqual(events["records"][0]["direction"], "gicar_to_lcc")
        receipt = transport.service_request("session-a", 1, b"CSG1request")
        self.assertEqual(receipt["state"], "accepted")
        with self.assertRaises(Exception):
            transport.machine_events(-1, 4)

    def test_native_transport_returns_protocol_batch_without_copy(self):
        driver = FakeControlDriver()
        expected = {"brew_button": True, "_sensor_adc": 500}
        driver.protocol_decode_frame = lambda _name, _frame: expected
        profile, raw, revision = workspace_transport(driver)
        transport = NativeTransport(profile, revision, "runtime-a", driver, raw)
        self.assertIs(transport.protocol_decode_frame("gicar_reply", b"frame"),
                      expected)

    def test_native_transport_passes_filtered_batch_through_without_copy(self):
        driver = FakeControlDriver()
        expected = {"records": [], "cursor": 0, "lost": 0,
                    "newest_sequence": 0, "baseline": b"state"}
        calls = []

        def filtered(*args):
            calls.append(args)
            return expected

        driver.machine_events_filtered = filtered
        profile, raw, revision = workspace_transport(driver)
        transport = NativeTransport(profile, revision, "runtime-a", driver, raw)
        result = transport.machine_events_filtered(
            7, 4, 3, 0x7ff, 0x1f, 2, b"input")
        self.assertIs(result, expected)
        self.assertEqual(calls, [(7, 4, 3, 0x7ff, 0x1f, 2, b"input")])

    def test_native_transport_filtered_batch_runs_the_shared_c_processor(self):
        driver = FakeControlDriver()
        driver.machine_records = [_gicar_machine_event(1, False),
                                  _gicar_machine_event(2, True)]
        profile, raw, revision = workspace_transport(driver)
        transport = NativeTransport(profile, revision, "runtime-a", driver, raw)
        batch = transport.machine_events_filtered(
            0, 16, 1 << 1, 1 << 8, 1 << 3, 0, None)
        self.assertEqual([(event["kind"], event["sequence"])
                          for event in batch["records"]], [("rising", 2)])
        self.assertEqual(batch["records"][0]["rx_us"], 2000)

    def test_native_transport_keeps_native_raw_event_objects(self):
        driver = FakeControlDriver()
        record = {"kind": "frame", "sequence": 1}
        driver.machine_events = lambda _cursor, _limit: {
            "newest_sequence": 1, "lost": 0, "records": [record]}
        profile, raw, revision = workspace_transport(driver)
        transport = NativeTransport(profile, revision, "runtime-a", driver, raw)
        self.assertIs(transport.machine_events()["records"][0], record)

    def test_workspace_discovery_drives_open_apply_poll_status_receipt_close(self):
        driver = FakeControlDriver()
        profile, raw, revision = workspace_transport(driver)
        transport = NativeTransport(profile, revision, "runtime-a", driver, raw)
        service = coffee_control.ControlService(transport)
        workspace = Workspace("runtime-a", transport, lambda: {}, profile,
                              revision, control_service=service)
        self.assertIn("control", workspace.framework.describe()["area_names"])
        machine = workspace.framework.area("machine")
        machine_operations = [item["name"] for item in
                              machine.describe("operations")]
        self.assertIn("events", machine_operations)
        self.assertIn("subscribe", machine_operations)
        self.assertIn("signals", machine_operations)
        self.assertIn("machine_data.py", machine.describe("source_refs"))
        driver.machine_records = [_gicar_machine_event(1, True)]
        snapshot = machine.snapshot()
        self.assertEqual(snapshot["sequence"], 50)
        self.assertEqual(snapshot["to_lcc"]["frame_id"], 1)
        self.assertEqual(machine.events(0, 4)["records"][0]["sequence"], 1)
        self.assertEqual(len(machine.signals()["signals"]),
                         len(lcc_protocol.DEFAULT_REGISTRY.signal_names()))
        area = workspace.framework.area("control")
        callback_events = []
        subscription = machine.subscribe(callback=callback_events.append,
            signals=["brew_button"], kinds=["rising"],
            view="original")
        driver.machine_records.extend([
            _gicar_machine_event(2, False),
            _gicar_machine_event(3, True)])
        area.step(16)
        self.assertEqual([(item["kind"], item["sequence"])
                          for item in callback_events], [("rising", 3)])
        subscription.close()
        self.assertEqual(area.limits()["frame_bytes"], 18)
        self.assertEqual(area.limits()["rule_id_history"], 64)
        self.assertEqual(area.limits()["native_receipts"], 16)
        self.assertEqual(area.limits()["machine_subscribers"], 8)
        self.assertIn("open", [item["name"] for item in
                                area.describe("operations")])
        operation_names = [item["name"] for item in area.describe("operations")]
        self.assertNotIn("register_frame", operation_names)
        self.assertNotIn("register_signal", operation_names)
        self.assertIn("coffee_control.py", area.describe("source_refs"))

        session = area.open("session-a", "runtime-a", revision, 1000)
        self.assertEqual(session.apply(
            [_rule(23, "gicar_to_lcc", 3, 0x04, 0x04)], 0, 1)["state"],
            "accepted")
        self.assertEqual(session.set(
            "heater_request", False, 1, 2)["generation"], 2)
        driver.observations = [{"sequence": 1, "rx_us": 99900,
                                "direction": "gicar_to_lcc",
                                "original": b"\x81"}]
        self.assertEqual(session.poll(4)["records"][0]["sequence"], 1)
        self.assertEqual(session.status()["generation"], 2)
        self.assertEqual(session.receipt(1)["state"], "accepted")
        self.assertEqual(session.close(3)["state"], "closed")
        transport.snapshot = lambda: {"target_temperature_c": 90.0}
        service.machine_data.snapshot = lambda: {"target_temperature_c": 101.0}
        self.assertEqual(workspace.config_get()["target_temperature_c"], 101.0)

    def test_python_plan_wire_is_decoded_by_native_core(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(compiler)
        payload, _, _ = coffee_control._compile_plan(
            [_rule(23, "gicar_to_lcc", 3, 0x04, 0x04)],
            {"heater_request": False})
        with tempfile.TemporaryDirectory(prefix="coffee-control-wire-") as directory:
            plan_path = Path(directory) / "plan.bin"
            binary = Path(directory) / "test-control-plan-wire"
            plan_path.write_bytes(payload)
            built = subprocess.run([
                compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(ROOT / "tools/native_transport/test_control_plan_wire.c"),
                str(ROOT / "firmware/native_transport/control_core.c"),
                "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(binary), str(plan_path)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS Python control plan wire matches native decoder",
                          result.stdout)

    def test_python_service_wire_composes_concurrent_native_programs(self):
        compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(compiler)
        registry = lcc_protocol.DEFAULT_REGISTRY
        lights = ["top_brew_led", "bottom_hot_water_led",
                  "middle_steam_led"]
        light_claim, _, light_names = coffee_control._compile_service_claim_request(
            1, lights, 1000, registry)
        light_descriptors = {name: registry.signal_descriptor(name)
                             for name in light_names}
        light_steps = [
            {"duration_frames": 1, "values": {
                "top_brew_led": True,
                "bottom_hot_water_led": False,
                "middle_steam_led": False}},
            {"duration_frames": 1, "values": {
                "top_brew_led": False,
                "bottom_hot_water_led": False,
                "middle_steam_led": True}},
            {"duration_frames": 1, "values": {
                "top_brew_led": False,
                "bottom_hot_water_led": True,
                "middle_steam_led": False}},
        ]
        light_program = coffee_control._compile_service_program_request(
            1, "lcc_to_gicar", light_names, light_descriptors, light_steps,
            repeat=True, registry=registry)
        heater_claim, _, heater_names = coffee_control._compile_service_claim_request(
            2, ["heater_request"], 100, registry)
        heater_descriptors = {name: registry.signal_descriptor(name)
                              for name in heater_names}
        heater_program = coffee_control._compile_service_program_request(
            2, "lcc_to_gicar", heater_names, heater_descriptors,
            [{"duration_frames": 1,
              "values": {"heater_request": True}}],
            hold=True, registry=registry)
        brew_claim, _, brew_names = coffee_control._compile_service_claim_request(
            3, ["brew_button"], 1000, registry)
        brew_descriptors = {name: registry.signal_descriptor(name)
                            for name in brew_names}
        brew_program = coffee_control._compile_service_program_request(
            3, "gicar_to_lcc", brew_names, brew_descriptors,
            [{"duration_frames": 1,
              "values": {"brew_button": True}}],
            registry=registry,
            auto_stop_context={"shot_id": "pinoro-shot",
                               "run_generation": 3,
                               "lifecycle_epoch": 5})

        with tempfile.TemporaryDirectory(prefix="coffee-service-wire-") as directory:
            paths = [Path(directory) / ("request-%d.bin" % i)
                     for i in range(6)]
            for path, payload in zip(paths, (light_claim, light_program,
                                             heater_claim, heater_program,
                                             brew_claim, brew_program)):
                path.write_bytes(payload)
            binary = Path(directory) / "test-control-service-wire"
            built = subprocess.run([
                compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "firmware/native_transport"),
                str(ROOT / "tools/native_transport/test_control_service_wire.c"),
                str(ROOT / "firmware/native_transport/control_core.c"),
                "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(binary)] + [str(path) for path in paths],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS Python signal claims and frame schedule execute natively",
                          result.stdout)

            malformed = bytearray(light_claim)
            malformed[0] ^= 1
            bad_path = Path(directory) / "malformed.bin"
            bad_path.write_bytes(malformed)
            negative = subprocess.run([
                str(binary), str(bad_path), str(paths[1]),
                str(paths[2]), str(paths[3]), str(paths[4]),
                str(paths[5])], capture_output=True, text=True)
            self.assertNotEqual(negative.returncode, 0)
            self.assertIn("did not decode", negative.stderr)

    def test_custom_protocol_registration_is_absent_and_unknown_formats_reject(self):
        registry = lcc_protocol.builtin_registry(NATIVE_PROTOCOL)
        self.assertFalse(hasattr(registry, "register_frame"))
        self.assertFalse(hasattr(registry, "register_signal"))
        self.assertFalse(hasattr(lcc_protocol, "register_frame"))
        self.assertFalse(hasattr(lcc_protocol, "register_signal"))
        with self.assertRaisesRegex(ValueError, "not a built-in"):
            registry.frame_descriptor({"name": "custom_frame"})
        with self.assertRaisesRegex(ValueError, "unknown built-in signal"):
            registry.signal_descriptor("custom_signal")

    def test_replayed_older_publish_does_not_roll_back_local_authored_state(self):
        transport = FakeTransport()
        session = coffee_control.ControlService(transport).open(
            "session-a", "runtime-a", "profile-a")
        first_rules = [_rule(21, "lcc_to_gicar", 1, 0x01, 0x01)]
        newer_rules = [_rule(22, "lcc_to_gicar", 1, 0x02, 0x02)]
        session.apply(first_rules, 0, 1)
        session.apply(newer_rules, 1, 2)
        replay = session.apply(first_rules, 0, 1)
        self.assertTrue(replay["duplicate"])
        self.assertEqual(session.generation, 2)
        self.assertEqual(session._rules[0]["id"], 22)
        self.assertEqual(len(transport.driver.published), 2)

    def test_replayed_publish_reconciles_lost_first_response_when_still_current(self):
        transport = FakeTransport()
        session = coffee_control.ControlService(transport).open(
            "session-a", "runtime-a", "profile-a")
        rules = [_rule(31, "lcc_to_gicar", 1, 0x04, 0x04)]
        transport.driver.fail_publish_response = True
        with self.assertRaises(coffee_control.ControlError):
            session.apply(rules, 0, 1)
        self.assertEqual(session.generation, 0)
        replay = session.apply(rules, 0, 1)
        self.assertTrue(replay["duplicate"])
        self.assertEqual(session.generation, 1)
        self.assertEqual(session._rules[0]["id"], 31)

    def test_local_receipt_cache_stays_bounded_and_native_lookup_is_used(self):
        transport = FakeTransport()
        session = coffee_control.ControlService(transport).open(
            "session-a", "runtime-a", "profile-a")
        for request_id in range(1, 41):
            session.renew(request_id, lease_ms=1000)
        self.assertEqual(len(session._last_receipts), 16)
        self.assertEqual(len(session._receipt_order), 16)
        self.assertNotIn(1, session._last_receipts)
        self.assertEqual(session.receipt(1)["state"], "accepted")
        self.assertLessEqual(len(session._last_receipts), 16)

    def test_overlap_with_explicit_rule_rejects_before_native_publish(self):
        transport = FakeTransport()
        session = coffee_control.ControlService(transport).open(
            "session-a", "runtime-a", "profile-a")
        session.apply([_rule(4, "lcc_to_gicar", 2, 0x08, 0)], 0, 1)
        before = len(transport.driver.published)
        with self.assertRaises(coffee_control.ControlError) as caught:
            session.set("heater_request", True, 1, 2)
        self.assertEqual(caught.exception.code, "override_conflict")
        self.assertEqual(len(transport.driver.published), before)

    def test_named_field_merges_into_matching_patch_and_keeps_fallback(self):
        _, by_direction, _ = coffee_control._compile_plan(
            [_rule(8, "lcc_to_gicar", 1, 0x01, 0x01)],
            {"heater_request": False})
        rules = by_direction["lcc_to_gicar"]
        self.assertEqual([rule["id"] for rule in rules], [8, 0xC001])
        self.assertEqual(rules[0]["edit_mask"][1], 0x01)
        self.assertEqual(rules[0]["edit_value"][1], 0x01)
        self.assertEqual(rules[0]["edit_mask"][2], 0x08)
        self.assertEqual(rules[0]["edit_value"][2], 0)

    def test_invalid_identity_and_injection_are_rejected_before_driver(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        with self.assertRaises(coffee_control.ControlError):
            service.open("session-a", "old-runtime", "profile-a")
        session = service.open("session-a", "runtime-a", "profile-a")
        with self.assertRaises(coffee_control.ControlError):
            session.inject("lcc_to_gicar", b"\x80\x00", 1)
        self.assertEqual(transport.driver.receipts, {})

    def test_poll_reports_sequence_gaps_and_policy_replacement(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        session = service.open("session-a", "runtime-a", "profile-a")
        calls = []

        def first_policy(current, batch):
            calls.append(("first", len(batch["records"])))
            return {"fresh": True}

        def replacement_policy(current, batch):
            calls.append(("replacement", len(batch["records"]), batch["gaps"]))
            return {"fresh": True}

        session.on_policy(first_policy)
        transport.driver.observations = [{"sequence": 1, "rx_us": 10}]
        self.assertEqual(service.step(4)["processed"], 1)
        self.assertEqual(transport.driver.renewals, 1)
        session.on_policy(replacement_policy)
        self.assertEqual(service.step(4)["processed"], 0)
        self.assertEqual(transport.driver.renewals, 1)
        transport.driver.observations = [{"sequence": 3, "rx_us": 30}]
        self.assertEqual(service.step(4)["processed"], 1)
        self.assertEqual(calls[0][0], "first")
        self.assertEqual(calls[1][0], "replacement")
        self.assertEqual(calls[1][2], [{"expected": 2, "actual": 3}])
        self.assertEqual(transport.driver.closes, 1)
        self.assertTrue(session._closed)


    def test_workspace_step_handoff_keeps_async_loop_live_during_policy(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        session = service.open("owner-test", "runtime-a", "profile-a")
        entered = threading.Event()
        release = threading.Event()
        stop = threading.Event()
        owner_ids = []
        callback_ids = []
        callback_waited = []

        def policy(_session, _batch):
            callback_ids.append(threading.get_ident())
            entered.set()
            callback_waited.append(release.wait(2))
            return {"fresh": True}

        session.on_policy(policy)
        transport.driver.observations = [{"sequence": 1, "rx_us": 100000}]
        transport.driver.now_us = 100000
        caller_results = []
        caller_errors = []

        def owner_loop():
            service.owner_started()
            owner_ids.append(threading.get_ident())
            while not stop.is_set():
                if not service.process_owner_request():
                    time.sleep(0.001)

        def workspace_step():
            try:
                caller_results.append(service.step(4))
            except Exception as exc:
                caller_errors.append(exc)

        owner = threading.Thread(target=owner_loop)
        owner.start()
        deadline = time.monotonic() + 1
        while service.owner_status()["state"] != "ready" and \
                time.monotonic() < deadline:
            time.sleep(0.001)
        caller = threading.Thread(target=workspace_step)
        caller.start()

        async def main_loop_heartbeat():
            loop = asyncio.get_running_loop()
            deadline = loop.time() + 1
            while not entered.is_set() and loop.time() < deadline:
                await asyncio.sleep(0.001)
            if not entered.is_set():
                release.set()
                raise AssertionError("policy callback was not reached")
            beats = 0
            for _ in range(5):
                await asyncio.sleep(0.002)
                beats += 1
            release.set()
            return beats

        try:
            beats = asyncio.run(main_loop_heartbeat())
        finally:
            release.set()
            caller.join(1)
            stop.set()
            owner.join(1)
        self.assertGreaterEqual(beats, 5,
                                "the HTTP/touch event loop must run while policy blocks")
        self.assertFalse(caller.is_alive())
        self.assertFalse(owner.is_alive())
        self.assertEqual(caller_errors, [])
        self.assertEqual(caller_results[0]["processed"], 1)
        self.assertEqual(callback_ids, owner_ids,
                         "workspace step must execute policy on the control owner")
        self.assertEqual(callback_waited, [True])

    def _start_waiting_control_owner(self, service):
        started = threading.Event()
        finished = threading.Event()
        result = {}

        def owner():
            service.owner_started()
            service.record_owner_step(123, 900)
            started.set()
            try:
                result["waited"] = service._wait_for_owner_work()
            except BaseException as exc:
                result["error"] = exc
            finally:
                finished.set()

        thread = threading.Thread(target=owner, daemon=True)
        thread.start()
        self.assertTrue(started.wait(1))
        deadline = time.monotonic() + 1
        while not service.owner_status()["idle_waiting"]:
            if finished.is_set() or time.monotonic() >= deadline:
                self.fail("control owner did not enter its idle wait")
            time.sleep(0.001)
        self.assertEqual(service.owner_status()["heartbeat_ms"], 123)
        return thread, result, finished

    def test_idle_owner_wakes_for_each_python_work_producer(self):
        class DeferredClaim:
            owner_id = 7
            _released = False

            def release(self):
                raise RuntimeError("release is deferred to the control owner")

        producers = (
            ("request", lambda service: service.submit_manual_snapshot()),
            ("release", lambda service: service.defer_claim_release(
                DeferredClaim())),
            ("session", lambda service: service.open(
                "wake-session", "runtime-a", "profile-a", 1000)),
            ("callback", lambda service: service.machine_data.subscribe(
                callback=lambda _event: None)),
        )
        for name, produce in producers:
            with self.subTest(producer=name):
                service = coffee_control.ControlService(FakeTransport())
                thread, result, _finished = \
                    self._start_waiting_control_owner(service)
                subscription_lock_held = []
                if name == "callback":
                    wake_owner = service.machine_data._owner_wakeup

                    def wake_after_registration():
                        subscription_lock_held.append(
                            service.machine_data._subscriptions_lock.locked())
                        wake_owner()

                    service.machine_data._owner_wakeup = wake_after_registration
                produced = produce(service)
                thread.join(1)
                self.assertFalse(thread.is_alive())
                self.assertNotIn("error", result)
                self.assertTrue(result["waited"])
                owner_status = service.owner_status()
                self.assertFalse(owner_status["idle_waiting"])
                self.assertEqual(owner_status["heartbeat_ms"], 123)
                if name == "request":
                    self.assertTrue(service._owner_requests_pending)
                elif name == "release":
                    self.assertTrue(service._owner_releases_pending)
                elif name == "session":
                    produced.close(1)
                else:
                    self.assertTrue(service.machine_data._has_dispatch_callbacks)
                    self.assertEqual(subscription_lock_held, [False])
                    produced.close()

    def test_callback_free_cursor_reader_does_not_wake_idle_owner(self):
        service = coffee_control.ControlService(FakeTransport())
        thread, result, _finished = self._start_waiting_control_owner(service)
        subscription = service.machine_data.subscribe(after_sequence=0)
        self.assertFalse(service.machine_data._has_dispatch_callbacks)
        self.assertTrue(service.owner_status()["idle_waiting"])
        self.assertTrue(thread.is_alive())
        subscription.close()
        self.assertTrue(service.owner_status()["idle_waiting"])
        service._notify_owner_work()
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)

    def test_idle_wakeup_recheck_coalesces_bursts_without_losing_requests(self):
        class BarrierSignal:
            def __init__(self):
                self.condition = threading.Condition()
                self.pending = False
                self.entered = threading.Event()
                self.resume = threading.Event()
                self.gives = 0
                self.takes = 0
                self.flow_learning_pending = False

            def wake(self):
                with self.condition:
                    self.gives += 1
                    self.pending = True
                    self.condition.notify()

            def wait(self, timeout_ms=None):
                self.entered.set()
                if not self.resume.wait(1):
                    raise TimeoutError("barrier was not resumed")
                with self.condition:
                    if not self.pending:
                        timeout = None if timeout_ms is None else \
                            timeout_ms / 1000.0
                        self.condition.wait(timeout)
                    self.pending = False
                    self.takes += 1
                    flow_learning_pending = self.flow_learning_pending
                    self.flow_learning_pending = False
                    return flow_learning_pending

        service = coffee_control.ControlService(FakeTransport())
        barrier = BarrierSignal()
        service.transport._control_owner_wake = barrier.wake
        service.transport._control_owner_wait = barrier.wait
        thread, result, _finished = self._start_waiting_control_owner(service)
        self.assertTrue(barrier.entered.wait(1))
        first = service.submit_manual_snapshot()
        second = service.submit_manual_snapshot()
        self.assertEqual(barrier.gives, 2)
        self.assertTrue(barrier.pending)
        barrier.resume.set()
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertEqual(barrier.takes, 1)
        self.assertEqual(service.owner_request_status(first)[0], "queued")
        self.assertEqual(service.owner_request_status(second)[0], "queued")

    def test_deferred_release_wakeup_survives_exception_after_queue_commit(self):
        class DeferredClaim:
            owner_id = 9
            _released = False

            def release(self):
                raise RuntimeError("release failed")

        service = coffee_control.ControlService(FakeTransport())
        thread, result, _finished = self._start_waiting_control_owner(service)
        queue_release = service._queue_claim_release_locked

        def commit_then_raise(claim):
            queue_release(claim)
            raise RuntimeError("failure after release was queued")

        service._queue_claim_release_locked = commit_then_raise
        with self.assertRaisesRegex(RuntimeError, "after release was queued"):
            service.defer_claim_release(DeferredClaim())
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertTrue(service._owner_releases_pending)

    def test_session_callback_attachment_detachment_and_close_wake_owner(self):
        service = coffee_control.ControlService(FakeTransport())
        session = service.open("active-session", "runtime-a", "profile-a", 1000)
        service.transport.owner_signal.wait(0)
        thread, result, _finished = self._start_waiting_control_owner(service)
        session.on_policy(lambda _session, _batch: {})
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertIsNotNone(session._callback)

        thread, result, _finished = self._start_waiting_control_owner(service)
        session.on_policy(None)
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertIsNone(session._callback)

        thread, result, _finished = self._start_waiting_control_owner(service)
        session.close(1)
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertFalse(service.manual_control._sessions)

    def test_removing_last_machine_callback_wakes_owner(self):
        service = coffee_control.ControlService(FakeTransport())
        subscription = service.machine_data.subscribe(
            callback=lambda _event: None)
        service.transport.owner_signal.wait(0)
        thread, result, _finished = self._start_waiting_control_owner(service)
        subscription.close()
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertFalse(service.machine_data._has_dispatch_callbacks)

    def test_output_stop_persistence_completion_wakes_owner(self):
        service = coffee_control.ControlService(FakeTransport())
        token = ("runtime-a", "client-a", "save-1", 0, (True, 0, 500))
        service._output_stop_pending = {"token": token}
        thread, result, _finished = self._start_waiting_control_owner(service)
        self.assertTrue(service.output_stop_persisted(
            token, {"state": "saved"}))
        thread.join(1)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", result)
        self.assertTrue(result["waited"])
        self.assertTrue(service._output_stop_persist_completion_pending)

    def test_flow_learning_status_is_read_only_for_completion_wake(self):
        service = coffee_control.ControlService(FakeTransport())
        service.owner_started()
        service.pump_flow._target_flow_settings_snapshot = lambda: {}
        reads = []
        service.transport.pump_strength_status = lambda: (
            reads.append(True) or {"shot_active": True})

        service.transport.owner_signal.wake()  # unrelated native/Python work
        self.assertTrue(service._wait_for_owner_work())
        service.step(16)
        self.assertEqual(reads, [])

        service.transport.owner_signal.flow_learning_pending = True
        service.transport.owner_signal.wake()
        self.assertTrue(service._wait_for_owner_work())
        self.assertTrue(service.pump_flow._pump_flow_learning_pending)
        service.step(16)
        self.assertEqual(reads, [True])
        self.assertFalse(service.pump_flow._pump_flow_learning_pending)

    def test_failed_flow_completion_read_retries_only_at_pending_deadline(self):
        clock = [1000]
        original_ticks_ms = coffee_control_runtime._ticks_ms
        coffee_control_runtime._ticks_ms = lambda: clock[0]
        try:
            service = coffee_control.ControlService(FakeTransport())
            service.owner_started()
            service.pump_flow._target_flow_settings_snapshot = lambda: {}
            service.pump_flow._pump_flow_learning_pending = True
            reads = []

            def pump_status():
                reads.append(True)
                if len(reads) == 1:
                    raise RuntimeError("temporary status read failure")
                return {"shot_active": True}

            service.transport.pump_strength_status = pump_status
            service.pump_flow._pump_flow_learning_monitor_step()
            self.assertTrue(service.pump_flow._pump_flow_learning_pending)
            self.assertEqual(service.pump_flow._pump_flow_learning_retry_ms, 2000)
            clock[0] = 1500
            self.assertEqual(service._next_owner_wait_timeout_ms(), 500)
            service.pump_flow._pump_flow_learning_monitor_step()
            self.assertEqual(len(reads), 1)
            clock[0] = 2000
            service.pump_flow._pump_flow_learning_monitor_step()
            self.assertEqual(len(reads), 2)
            self.assertFalse(service.pump_flow._pump_flow_learning_pending)
            self.assertIsNone(service.pump_flow._pump_flow_learning_retry_ms)
        finally:
            coffee_control_runtime._ticks_ms = original_ticks_ms

    def test_owner_wait_uses_release_and_calibration_deadlines(self):
        original_ticks_ms = coffee_control_runtime._ticks_ms
        coffee_control_runtime._ticks_ms = lambda: 1000
        try:
            service = coffee_control.ControlService(FakeTransport())
            service.owner_started()
            waits = []

            def control_owner_wait(timeout_ms):
                waits.append(timeout_ms)
                return 0

            service.transport._control_owner_wait = control_owner_wait

            class RetryClaim:
                owner_id = 11
                _released = False

            service._owner_releases = [{"claim": RetryClaim(),
                "attempts": 1, "retry_at_ms": 1060}]
            service._owner_releases_pending = True
            self.assertTrue(service._wait_for_owner_work())
            self.assertEqual(waits[-1], 60)

            service._owner_releases = []
            service._owner_releases_pending = False
            service.pump_flow._pump_flow_calibration = {
                "state": "running", "started_ms": 900,
                "last_lease_renew_ms": 700, "next_ms": 1090,
                "phase": "measuring_pressure", "measure_end_ms": 1040}
            self.assertTrue(service._wait_for_owner_work())
            self.assertEqual(waits[-1], 40)

            service.pump_flow._pump_flow_calibration.update({
                "phase": "venting", "next_ms": 1120,
                "measure_end_ms": 900})
            self.assertTrue(service._wait_for_owner_work())
            self.assertEqual(waits[-1], 120,
                             "an expired phase deadline must not cause spin")
        finally:
            coffee_control_runtime._ticks_ms = original_ticks_ms

    def test_enabled_output_stop_blocks_without_input_or_pending_deadline(self):
        service = coffee_control.ControlService(FakeTransport())
        service.bind_output_stop_scale_provider(lambda: {})
        service.transport.owner_signal.wait(0)
        policy = service._ensure_output_stop()
        self.assertTrue(policy.enabled)
        self.assertIsNone(policy.next_deadline_ms())
        stop = threading.Event()
        cycles = []

        def owner_loop():
            service.owner_started()
            while not stop.is_set():
                service.step(16)
                cycles.append(1)
                service._wait_for_owner_work()

        thread = threading.Thread(target=owner_loop, daemon=True)
        thread.start()
        deadline = time.monotonic() + 1
        while not service.owner_status()["idle_waiting"]:
            if time.monotonic() >= deadline:
                self.fail("enabled output-stop owner did not block")
            time.sleep(0.001)
        time.sleep(0.03)
        self.assertEqual(len(cycles), 1)
        self.assertTrue(thread.is_alive())
        stop.set()
        service._notify_owner_work()
        thread.join(1)
        self.assertFalse(thread.is_alive())

    def test_event_backlog_larger_than_two_batches_drains_then_blocks(self):
        transport = FakeTransport()
        transport.driver.machine_records = [
            _gicar_machine_event(sequence, sequence % 2 == 1)
            for sequence in range(1, 33)]
        transport.driver.observations = [
            {"sequence": sequence, "rx_us": sequence * 1000}
            for sequence in range(1, 41)]
        transport.driver.now_us = 100000
        service = coffee_control.ControlService(transport)

        def paged_machine_events_filtered(after_sequence, limit,
                _direction_mask, _signal_mask, _kind_mask, _view,
                baseline_state):
            records = [event for event in transport.driver.machine_records
                       if event["sequence"] > after_sequence][:limit]
            cursor = records[-1]["sequence"] if records else after_sequence
            return {"records": records, "cursor": cursor, "lost": 0,
                    "baseline": baseline_state}

        transport.machine_events_filtered = paged_machine_events_filtered
        machine_sequences = []
        policy_sequences = []
        service.machine_data.subscribe(
            after_sequence=0,
            callback=lambda event: machine_sequences.append(event["sequence"]),
            signals=["brew_button"], kinds=["frame"],
            directions=["gicar_to_lcc"])
        session = service.open("backlog-session", "runtime-a", "profile-a",
                               1000)

        def record_policy(_session, batch):
            policy_sequences.extend(record["sequence"]
                                    for record in batch["records"])
            return {}

        session.on_policy(record_policy)
        trailing_session = service.open("no-callback-session", "runtime-a",
                                        "profile-a", 1000)
        idle = threading.Event()
        drained = threading.Event()
        stop = threading.Event()
        native_wait = transport._control_owner_wait

        def track_idle(timeout_ms=None):
            idle.set()
            return native_wait(timeout_ms)

        transport._control_owner_wait = track_idle

        def owner():
            service.owner_started()
            while not stop.is_set():
                service.step(16)
                if len(machine_sequences) == 32 and \
                        len(policy_sequences) == 40:
                    drained.set()
                service._wait_for_owner_work()

        thread = threading.Thread(target=owner, daemon=True)
        thread.start()
        try:
            self.assertTrue(drained.wait(2),
                "owner stranded callback/policy batch: machine=%d policy=%d "
                "cursor=%d newest=%d pending=%r session=%s queue=%d" % (
                    len(machine_sequences), len(policy_sequences),
                    service.machine_data._subscriptions_snapshot[0].cursor,
                    service.machine_data._dispatch_sequence,
                    service._owner_step_pending,
                    session._closed,
                    len(transport.driver.observations)))
            self.assertTrue(idle.wait(1),
                            "the owner did not block after draining backlog")
            self.assertEqual(machine_sequences, list(range(1, 33)))
            self.assertEqual(policy_sequences, list(range(1, 41)))
        finally:
            stop.set()
            service._notify_owner_work()
            thread.join(1)
        self.assertFalse(thread.is_alive())
        trailing_session.close(1)

    def test_idle_owner_queues_skip_lock_but_notice_cross_thread_publication(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0

            def acquire(self, *args):
                acquired = self.lock.acquire(*args)
                if acquired:
                    self.acquires += 1
                return acquired

            def release(self):
                self.lock.release()

        service = coffee_control.ControlService(FakeTransport())
        owner_lock = CountedLock()
        service._owner_lock = owner_lock
        service.owner_started()
        owner_lock.acquires = 0

        for _ in range(3):
            self.assertFalse(service.process_owner_release())
            self.assertFalse(service.process_owner_request())
        self.assertEqual(owner_lock.acquires, 0,
                         "empty owner polls must not hand off the queue lock")

        snapshot_runs = []
        service.manual_control._manual_snapshot_direct = \
            lambda: snapshot_runs.append(True) or {}
        requests = []
        producer = threading.Thread(target=lambda: requests.append(
            service.submit_manual_snapshot()))
        producer.start()
        producer.join(1)
        self.assertFalse(producer.is_alive())
        request = requests[0]
        self.assertTrue(service._owner_requests_pending)
        self.assertEqual(service.process_owner_request(), "manual_snapshot")
        state, result, error = service.owner_request_status(request)
        self.assertEqual(state, "complete")
        self.assertIsInstance(result, dict)
        self.assertIsNone(error)
        self.assertEqual(snapshot_runs, [True])

        cancelled = service.submit_manual_snapshot()
        self.assertTrue(service._cancel_owner_request(cancelled))
        self.assertFalse(service._owner_requests_pending)
        self.assertFalse(service.process_owner_request())
        state, _result, error = service.owner_request_status(cancelled)
        self.assertEqual(state, "complete")
        self.assertEqual(error.code, "service_busy")

        owner_lock.acquires = 0
        self.assertFalse(service.process_owner_request())
        self.assertFalse(service.process_owner_release())
        self.assertEqual(owner_lock.acquires, 0)
        self.assertEqual(snapshot_runs, [True],
                         "a completed request cannot be executed twice")

    def test_owner_timing_publishes_coherent_scalars_without_queue_lock(self):
        class CountedLock:
            def __init__(self):
                self.lock = threading.Lock()
                self.acquires = 0

            def acquire(self, *args):
                acquired = self.lock.acquire(*args)
                if acquired:
                    self.acquires += 1
                return acquired

            def release(self):
                self.lock.release()

        service = coffee_control.ControlService(FakeTransport())
        owner_lock = CountedLock()
        service._owner_lock = owner_lock
        service.owner_started()
        owner_lock.acquires = 0

        service.record_owner_step(100, 8000, True, (10, 20, 30, 40), 5000)
        self.assertEqual(owner_lock.acquires, 0,
                         "owner timing publication must not yield each cycle")
        first = service.owner_status()
        self.assertEqual(first["heartbeat_ms"], 100)
        self.assertEqual(first["last_step_us"], 8000)
        self.assertEqual(first["overruns"], 1)
        self.assertEqual(first["cycle_gap_last_us"], 5000)
        self.assertEqual(first["subphase_last_us"], {
            "release": 10, "request": 20, "control_step": 30,
            "brew_temperature": 40})
        first["subphase_last_us"]["release"] = 999
        self.assertEqual(service.owner_status()["subphase_last_us"]["release"], 10,
                         "health snapshots must be mutation isolated")

        service.record_owner_step(110, 2000, False, (1, 2, 3, 4), 8000)
        second = service.owner_status()
        self.assertEqual(second["last_step_us"], 2000)
        self.assertEqual(second["max_step_us"], 8000)
        self.assertEqual(second["cycle_gap_last_us"], 8000)
        self.assertEqual(second["cycle_gap_max_us"], 8000)
        self.assertEqual(second["subphase_max_us"], {
            "release": 10, "request": 20, "control_step": 30,
            "brew_temperature": 40})

    def test_synchronous_workspace_claim_cannot_race_owner_program_state(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        claim = service.claim("owner-heater", ["heater_request"], 500)
        entered, release = threading.Event(), threading.Event()
        active = [0]
        maximum_active = [0]
        calls = []
        tracking_lock = threading.Lock()
        original = transport.service_request

        def tracked_service_request(session_id, request_id, payload):
            with tracking_lock:
                active[0] += 1
                maximum_active[0] = max(maximum_active[0], active[0])
                calls.append(payload[4])
                first = len(calls) == 1
            try:
                if first:
                    entered.set()
                    release.wait(2)
                return original(session_id, request_id, payload)
            finally:
                with tracking_lock:
                    active[0] -= 1

        transport.service_request = tracked_service_request
        errors = []
        def program_call():
            try:
                claim.program([{"duration_frames": 1,
                                "values": {"heater_request": True}}], hold=True)
            except Exception as exc:
                errors.append(exc)

        program = threading.Thread(target=program_call)
        created = []

        def workspace_claim():
            try:
                created.append(service.claim("workspace-light",
                                             ["top_brew_led"], 500))
            except Exception as exc:
                errors.append(exc)

        program.start()
        self.assertTrue(entered.wait(1), "owner program did not reach native service")
        caller = threading.Thread(target=workspace_claim)
        caller.start()
        time.sleep(0.02)
        with tracking_lock:
            self.assertEqual(len(calls), 1,
                             "second control transaction must wait for the first")
            self.assertEqual(maximum_active[0], 1)
        release.set()
        program.join(1)
        caller.join(1)
        self.assertFalse(program.is_alive())
        self.assertFalse(caller.is_alive())
        self.assertEqual(errors, [])
        self.assertEqual(calls, [2, 1], "program and claim retain their wire order")
        self.assertEqual(maximum_active[0], 1)

    def test_session_close_during_dispatch_is_skipped_without_killing_owner(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        session = service.open("close-race", "runtime-a", "profile-a")
        callbacks = []
        session.on_policy(lambda *_args: callbacks.append("called") or
                          {"fresh": True})
        transport.driver.observations = [{"sequence": 1, "rx_us": 100000}]
        transport.driver.now_us = 100000
        entered, release = threading.Event(), threading.Event()
        original_poll = session.poll

        def delayed_poll(limit=coffee_control.MAX_POLL_EVENTS):
            entered.set()
            release.wait(2)
            return original_poll(limit)

        session.poll = delayed_poll
        errors = []
        worker = threading.Thread(target=lambda: self._run_step(
            service, errors))
        worker.start()
        self.assertTrue(entered.wait(1), "dispatch did not reach the reader")
        session.close(1)
        release.set()
        worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(session._closed)
        self.assertEqual(callbacks, [],
                         "a close completed before poll must suppress its callback")

    def test_external_disable_queues_claim_release_for_control_owner(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        claim = service.claim("brew-temperature", ["heater_request"], 500)
        release_thread_ids = []
        original = transport.service_request

        def record_release(session_id, request_id, payload):
            if payload[4] == 5:
                release_thread_ids.append(threading.get_ident())
            return original(session_id, request_id, payload)

        transport.service_request = record_release
        ready, stop, released = (threading.Event() for _ in range(3))
        owner_ids = []

        def owner_loop():
            service.owner_started()
            owner_ids.append(threading.get_ident())
            ready.set()
            while not stop.is_set():
                if service.process_owner_release():
                    released.set()
                    return
                time.sleep(0.001)

        worker = threading.Thread(target=owner_loop)
        worker.start()
        self.assertTrue(ready.wait(1))
        self.assertTrue(service.defer_claim_release(claim))
        self.assertFalse(claim._released,
                         "HTTP-side disable only queues native release")
        self.assertEqual(service.owner_status()["pending_releases"], 1)
        self.assertTrue(released.wait(1))
        stop.set()
        worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertTrue(claim._released)
        self.assertEqual(release_thread_ids, owner_ids)

    @staticmethod
    def _run_step(service, errors):
        try:
            service.step(4)
        except Exception as exc:
            errors.append(exc)

    def test_policy_exception_revokes_session(self):
        transport = FakeTransport()
        service = coffee_control.ControlService(transport)
        session = service.open("session-a", "runtime-a", "profile-a")

        def fail(current, batch):
            raise RuntimeError("policy failed")

        session.on_policy(fail)
        transport.driver.observations = [{"sequence": 1, "rx_us": 10}]
        service.step(4)
        self.assertTrue(session._closed)
        self.assertEqual(session._policy_error, "RuntimeError")
        self.assertEqual(transport.driver.closes, 1)

    def test_stale_observation_cannot_renew_even_if_callback_claims_progress(self):
        transport = FakeTransport()
        transport.driver.now_us = 1000000
        service = coffee_control.ControlService(transport)
        session = service.open("session-a", "runtime-a", "profile-a")
        seen = []

        def stale_policy(current, batch):
            seen.append(batch["input_fresh"])
            return {"fresh": True}

        session.on_policy(stale_policy, input_freshness_ms=100)
        transport.driver.observations = [{"sequence": 1, "rx_us": 10}]
        service.step(4)
        self.assertEqual(seen, [False])
        self.assertEqual(transport.driver.renewals, 0)
        self.assertEqual(session._policy_error, "stale_input")
        self.assertTrue(session._closed)


if __name__ == "__main__":
    unittest.main()
