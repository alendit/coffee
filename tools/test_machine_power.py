import json
import threading
import unittest

from firmware import machine_power as power


class MemoryStorage:
    def __init__(self, settings=None, error=None):
        self.settings = settings
        self.error = error

    def load(self):
        if self.settings is None:
            return {"state": "absent"}
        return {"state": "valid", "record": dict(self.settings)}

    def save(self, settings):
        if self.error:
            raise power.MachinePowerError(self.error)
        self.settings = dict(settings)
        return {"state": "saved"}


class FakeNVS:
    def __init__(self, values): self.values = values
    def get_i32(self, key):
        if key not in self.values: raise OSError("missing key")
        return self.values[key]
    def get_blob(self, key, buffer):
        if key not in self.values: raise OSError("missing blob")
        value = self.values[key]
        buffer[:len(value)] = value
        return len(value)
    def set_blob(self, key, value): self.values[key] = bytes(value)
    def set_i32(self, key, value): self.values[key] = int(value)
    def commit(self): return None


class BlockingStorage(MemoryStorage):
    def __init__(self, settings):
        super().__init__(settings)
        self.entered = threading.Event()
        self.release_save = threading.Event()
    def save(self, settings):
        self.entered.set()
        if not self.release_save.wait(2):
            raise power.MachinePowerError("storage_timeout")
        self.settings = dict(settings)


class FakeThread:
    allocate_lock = staticmethod(threading.Lock)

    def __init__(self):
        self.calls = []

    def start_new_thread(self, target, args):
        self.calls.append((target, args))


class FakeSocket:
    def __init__(self, response):
        self.response = response
        self.sent = []
        self.timeout = None
        self.connected = None
        self.closed = False

    def settimeout(self, value):
        self.timeout = value

    def connect(self, address):
        self.connected = address

    def sendall(self, value):
        self.sent.append(value)

    def recv(self, _size):
        value = self.response
        self.response = b""
        return value

    def close(self):
        self.closed = True


class FakeSocketModule:
    SOCK_STREAM = 1

    def __init__(self, responses):
        self.responses = list(responses)
        self.clients = []

    def getaddrinfo(self, host, port, _family, _kind):
        self.destination = (host, port)
        return [(0, self.SOCK_STREAM, 0, "", (host, port))]

    def socket(self):
        client = FakeSocket(self.responses.pop(0))
        self.clients.append(client)
        return client


def settings(**overrides):
    value = dict(power.DEFAULT_SETTINGS)
    value.update({"host": "192.168.178.142",
                  "expected_device_id": "shellyplugsg3-d0cf13db5a20"})
    value.update(overrides)
    return value


def response(value, status=200):
    body = json.dumps(value).encode("utf-8")
    return (b"HTTP/1.1 %d OK\r\nContent-Type: application/json\r\n"
            b"Content-Length: %d\r\nConnection: close\r\n\r\n" %
            (status, len(body))) + body


def native(now_us, **overrides):
    value = {
        "ready": True,
        "read_us": now_us,
        "gicar_known": True,
        "lcc_known": True,
        "timer_known": True,
        "steam_mode_known": True,
        "steam_mode": False,
        "timer_state": 2,
        "brew_button": False,
        "steam_button": False,
        "hot_water_button": False,
        "shot_completed_sequence": 0,
        "telemetry_gap_generation": 1,
        "last_gicar_rx_us": now_us - 100000,
        "last_lcc_rx_us": now_us - 100000,
        "brew_button_rx_us": now_us - 100000,
        "steam_button_rx_us": now_us - 100000,
        "hot_water_button_rx_us": now_us - 100000,
    }
    value.update(overrides)
    return value


def manual(**overrides):
    value = {"available": True, "signals": {},
             "heat": {"mode": "auto", "remaining_ms": 0}}
    value.update(overrides)
    return value


class MachinePowerTests(unittest.TestCase):
    def make_service(self, **overrides):
        saved = settings(**overrides)
        storage = MemoryStorage(saved)
        service = power.MachinePowerService(
            "runtime-a", lambda: None, lambda: None, storage=storage,
            thread_module=FakeThread(), socket_module=FakeSocketModule([]))
        service._started = True
        return service

    def start_session(self, service, now_us=10000000, sequence=0,
                      machine_overrides=None, manual_state=None):
        service.observe_switch_status(True, now_us, sequence)
        current = native(now_us, **(machine_overrides or {}))
        self.assertFalse(service.observe(current, manual_state or manual()))
        return current

    def test_defaults_and_revisioned_persistence_failures(self):
        absent = MemoryStorage()
        service = power.MachinePowerService(
            "runtime-a", lambda: None, lambda: None, storage=absent,
            thread_module=FakeThread())
        self.assertEqual(service.status()["no_shot_minutes"], 60)
        self.assertEqual(service.status()["after_shot_minutes"], 15)
        self.assertTrue(service.status()["enabled"])
        saved = service.configure("runtime-a", 1, {
            "enabled": True, "host": "192.168.178.142",
            "expected_device_id": "shellyplugsg3-d0cf13db5a20",
            "no_shot_minutes": 60, "after_shot_minutes": 15})
        self.assertEqual(saved["revision"], 2)
        self.assertEqual(absent.settings["host"], "192.168.178.142")
        with self.assertRaisesRegex(power.MachinePowerError, "stale_revision"):
            service.configure("runtime-a", 1, {
                "enabled": True, "host": "192.168.178.142",
                "expected_device_id": "shellyplugsg3-d0cf13db5a20",
                "no_shot_minutes": 60, "after_shot_minutes": 15})
        with self.assertRaisesRegex(power.MachinePowerError,
                                    "invalid_device_identity"):
            service.configure("runtime-a", 2, {
                "enabled": True, "host": "192.168.178.142",
                "expected_device_id": "bad",
                "no_shot_minutes": 60, "after_shot_minutes": 15})

        failed = self.make_service()
        failed.storage.error = "storage_write_failed"
        with self.assertRaisesRegex(power.MachinePowerError,
                                    "storage_write_failed"):
            failed.configure("runtime-a", 1, {
                "enabled": True, "host": "192.168.178.142",
                "expected_device_id": "shellyplugsg3-d0cf13db5a20",
                "no_shot_minutes": 60, "after_shot_minutes": 15})
        self.assertEqual(failed.status()["revision"], 1)
        self.assertFalse(failed.status()["settings_busy"])

    def test_settings_save_is_outside_lock_and_concurrent_revision_is_busy(self):
        storage = BlockingStorage(settings())
        service = power.MachinePowerService(
            "runtime-a", lambda: None, lambda: None, storage=storage,
            thread_module=FakeThread())
        result = []
        candidate = {"enabled": True, "host": "192.168.178.142",
            "expected_device_id": "shellyplugsg3-d0cf13db5a20",
            "no_shot_minutes": 61, "after_shot_minutes": 15}
        writer = threading.Thread(target=lambda: result.append(
            service.configure("runtime-a", 1, candidate)))
        writer.start()
        self.assertTrue(storage.entered.wait(1))
        self.assertEqual(service.note_interaction("runtime-a"),
                         {"accepted": True})
        with self.assertRaisesRegex(power.MachinePowerError, "settings_busy"):
            service.configure("runtime-a", 1, candidate)
        self.assertTrue(service.status()["settings_busy"])
        storage.release_save.set()
        writer.join(1)
        self.assertFalse(writer.is_alive())
        self.assertEqual(result[0]["revision"], 2)
        self.assertFalse(service.status()["settings_busy"])

    def test_nvs_record_round_trips_enabled_host_identity_and_both_limits(self):
        values = {}
        storage = power.MachinePowerSettingsStorage(
            nvs_factory=lambda: FakeNVS(values))
        record = settings(enabled=False, no_shot_minutes=73,
                          after_shot_minutes=19, revision=12)
        self.assertEqual(storage.save(record), {"state": "saved"})
        loaded = storage.load()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["record"], record)

    def test_device_identity_and_switch_state_use_bounded_rpc(self):
        sockets = FakeSocketModule([
            response({"id": "shellyplugsg3-d0cf13db5a20", "auth_en": False}),
            response({"output": True}),
        ])
        service = power.MachinePowerService(
            "runtime-a", lambda: None, lambda: None,
            storage=MemoryStorage(settings()), thread_module=FakeThread(),
            socket_module=sockets)
        self.assertTrue(service._device_status(settings()))
        self.assertEqual(sockets.destination, ("192.168.178.142", 80))
        self.assertIn(b"GET /rpc/Shelly.GetDeviceInfo HTTP/1.1",
                      sockets.clients[0].sent[0])
        self.assertIn(b"GET /rpc/Switch.GetStatus?id=0 HTTP/1.1",
                      sockets.clients[1].sent[0])
        self.assertTrue(all(client.closed for client in sockets.clients))

        mismatch = FakeSocketModule([
            response({"id": "different-plug", "auth_en": False}),
        ])
        service._socket = mismatch
        with self.assertRaisesRegex(power.MachinePowerError,
                                    "device_identity_mismatch"):
            service._device_status(settings())
        self.assertEqual(len(mismatch.clients), 1)

    def test_no_shot_cutoff_observes_sixty_minutes_and_warming_is_not_a_gate(self):
        service = self.make_service(no_shot_minutes=60)
        start = 10000000
        self.start_session(service, start,
                           machine_overrides={"timer_state": 1})
        before = start + 60 * 60000000 - 1
        service.observe_switch_status(True, before, 0)
        self.assertFalse(service.observe(native(before, timer_state=1), manual()))
        self.assertEqual(service.status()["remaining_seconds"], 1)
        due = before + 1
        service.observe_switch_status(True, due, 0)
        self.assertFalse(service.observe(native(due, timer_state=1), manual()))
        self.assertEqual(service.status()["state"], "pending")
        ready = due + power.CUTOFF_PENDING_US
        service.observe_switch_status(True, ready, 0)
        self.assertTrue(service.observe(native(ready, timer_state=1), manual()))
        self.assertEqual(service.status()["blocking_reason"], "cutoff_ready")

    def test_completed_shot_sequence_latches_a_shot_without_ui_start_sample(self):
        service = self.make_service()
        start = 20000000
        self.start_session(service, start, sequence=7)
        completed = start + 1000000
        service.observe_switch_status(True, completed, 8)
        self.assertFalse(service.observe(native(
            completed, shot_completed_sequence=8, timer_state=2), manual()))
        self.assertTrue(service.status()["shot_seen"])
        self.assertEqual(service.status()["remaining_seconds"], 900)
        due = completed + 15 * 60000000
        service.observe_switch_status(True, due, 8)
        self.assertFalse(service.observe(native(
            due, shot_completed_sequence=8, timer_state=2), manual()))
        self.assertEqual(service.status()["state"], "pending")

    def test_active_physical_manual_and_mode_states_block_cutoff(self):
        cases = (
            {"timer_state": power.TIMER_SHOT},
            {"timer_state": power.TIMER_CLEANING},
            {"brew_button": True},
            {"steam_button": True},
            {"hot_water_button": True},
            {"steam_mode": True},
        )
        for overrides in cases:
            with self.subTest(overrides=overrides):
                service = self.make_service()
                now_us = 30000000
                service.observe_switch_status(True, now_us, 0)
                self.assertFalse(service.observe(native(now_us, **overrides),
                                                 manual()))
                self.assertEqual(service.status()["blocking_reason"],
                                 "machine_in_use")
        service = self.make_service()
        now_us = 31000000
        service.observe_switch_status(True, now_us, 0)
        active_manual = manual(signals={
            "steam_button": {"mode": "on", "remaining_ms": 5000}},
            heat={"mode": "auto", "remaining_ms": 0})
        self.assertFalse(service.observe(native(now_us), active_manual))
        self.assertEqual(service.status()["blocking_reason"], "machine_in_use")
        self.assertFalse(service.observe(native(now_us + 1),
            manual(available=False)))
        self.assertEqual(service.status()["blocking_reason"],
                         "manual_state_unknown")

    def test_persistent_last_shot_timer_allows_cutoff_and_resumed_water_resets_quiet_window(self):
        service = self.make_service()
        start = 35000000
        self.start_session(service, start, machine_overrides={
            "timer_state": power.TIMER_LAST_SHOT})
        self.assertTrue(service.status()["shot_seen"])
        water_start = start + 5 * 60000000
        service.observe_switch_status(True, water_start, 0)
        self.assertFalse(service.observe(native(water_start,
            timer_state=power.TIMER_LAST_SHOT, hot_water_button=True), manual()))
        self.assertEqual(service.status()["blocking_reason"], "machine_in_use")

        water_end = start + 7 * 60000000
        service.observe_switch_status(True, water_end, 0)
        self.assertFalse(service.observe(native(water_end,
            timer_state=power.TIMER_LAST_SHOT, hot_water_button=False), manual()))
        self.assertEqual(service.status()["remaining_seconds"], 900)
        due = water_end + 15 * 60000000 - 1
        service.observe_switch_status(True, due, 0)
        self.assertFalse(service.observe(native(
            due, timer_state=power.TIMER_LAST_SHOT), manual()))
        self.assertEqual(service.status()["remaining_seconds"], 1)
        due += 1
        service.observe_switch_status(True, due, 0)
        self.assertFalse(service.observe(native(
            due, timer_state=power.TIMER_LAST_SHOT), manual()))
        ready = due + power.CUTOFF_PENDING_US
        service.observe_switch_status(True, ready, 0)
        self.assertTrue(service.observe(native(
            ready, timer_state=power.TIMER_LAST_SHOT), manual()))

    def test_stale_and_gapped_inputs_block_and_renew_the_safe_baseline(self):
        service = self.make_service()
        start = 40000000
        self.start_session(service, start)
        stale = start + 61 * 60000000
        service.observe_switch_status(True, stale, 0)
        snapshot = native(stale,
                          hot_water_button_rx_us=stale - 600000)
        self.assertFalse(service.observe(snapshot, manual()))
        self.assertEqual(service.status()["blocking_reason"],
                         "native_telemetry_stale")
        recovered = stale + 250000
        service.observe_switch_status(True, recovered, 0)
        self.assertFalse(service.observe(native(
            recovered, telemetry_gap_generation=2), manual()))
        self.assertEqual(service._session_start_us, recovered)
        self.assertEqual(service.status()["remaining_seconds"], 3600)

    def test_activity_cancels_pending_cutoff_before_re_evaluation(self):
        service = self.make_service()
        start = 50000000
        self.start_session(service, start)
        due = start + 60 * 60000000
        service.observe_switch_status(True, due, 0)
        self.assertFalse(service.observe(native(due), manual()))
        self.assertEqual(service.status()["state"], "pending")
        service.note_interaction("runtime-a", "browser")
        self.assertEqual(service.status()["state"], "waiting")
        ready = due + power.CUTOFF_PENDING_US
        service.observe_switch_status(True, ready, 0)
        self.assertFalse(service.observe(native(ready), manual()))
        self.assertEqual(service.status()["state"], "pending")

    def test_post_shot_activity_restarts_the_quiet_window(self):
        service = self.make_service()
        start = 60000000
        self.start_session(service, start, sequence=4)
        shot_end = start + 1000000
        service.observe_switch_status(True, shot_end, 5)
        service.observe(native(shot_end, shot_completed_sequence=5), manual())
        service.note_interaction("runtime-a", "browser")
        interaction = shot_end + 1000000
        service.observe_switch_status(True, interaction, 5)
        self.assertFalse(service.observe(native(
            interaction, shot_completed_sequence=5), manual()))
        self.assertEqual(service.status()["remaining_seconds"], 900)

    def test_switch_off_then_on_starts_a_fresh_session(self):
        service = self.make_service()
        start = 70000000
        self.start_session(service, start, sequence=3)
        service._shot_seen = True
        off = start + 1000000
        service.observe_switch_status(False, off)
        self.assertFalse(service.status()["shot_seen"])
        on = off + 500000
        service.observe_switch_status(True, on, 9)
        self.assertFalse(service.status()["shot_seen"])
        self.assertEqual(service._session_start_us, on)
        self.assertEqual(service._shot_sequence, 9)

    def test_off_uses_explicit_switch_set_and_reconciles_status(self):
        service = self.make_service()
        start = 80000000
        self.start_session(service, start)
        due = start + 60 * 60000000
        service.observe_switch_status(True, due, 0)
        self.assertFalse(service.observe(native(due), manual()))
        ready = due + power.CUTOFF_PENDING_US
        service.observe_switch_status(True, ready, 0)
        self.assertTrue(service.observe(native(ready), manual()))
        signature = service._pending_signature
        service.machine_snapshot = lambda: native(ready)
        service.manual_snapshot = lambda: manual()
        service._socket = FakeSocketModule([
            response({"id": "shellyplugsg3-d0cf13db5a20"}),
            response({"output": True}),
            response({"was_on": True}),
            response({"id": "shellyplugsg3-d0cf13db5a20"}),
            response({"output": False}),
        ])
        service._perform_cutoff(settings(), signature)
        set_requests = [client.sent[0] for client in service._socket.clients
                        if b"Switch.Set" in client.sent[0]]
        self.assertEqual(len(set_requests), 1)
        self.assertIn(b"POST /rpc/Switch.Set HTTP/1.1", set_requests[0])
        self.assertIn(b'"on": false', set_requests[0])
        self.assertFalse(service.status()["output"])
        self.assertEqual(service.status()["last_result"],
                         {"state": "completed"})

    def test_activity_rejects_another_runtime(self):
        service = self.make_service()
        with self.assertRaisesRegex(power.MachinePowerError, "stale_runtime"):
            service.note_interaction("old-runtime")

    def test_button_uses_the_verified_switch_with_idle_cutoff_disabled(self):
        identity = response({"id": "shellyplugsg3-d0cf13db5a20"})
        for on in (True, False):
            with self.subTest(on=on):
                service = self.make_service(enabled=False)
                service.machine_snapshot = lambda: native(90000000)
                service.manual_snapshot = manual
                service._socket = FakeSocketModule([
                    identity, response({"output": not on}),
                    response({"was_on": not on}), identity, response({"output": on}),
                ])
                service.request_switch(on)
                self.assertEqual(service._socket.clients, [])
                self.assertTrue(service._worker_step())
                self.assertEqual(len(service._socket.clients), 5)
                request = service._socket.clients[2].sent[0]
                self.assertIn(b"POST /rpc/Switch.Set HTTP/1.1", request)
                self.assertEqual(json.loads(request.split(b"\r\n\r\n", 1)[1]),
                                 {"id": 0, "on": on})
                self.assertIs(service.status()["output"], on)
                self.assertEqual(service.status()["last_result"], {"state": "completed"})
                self.assertFalse(service._worker_step())

    def test_configured_service_starts_exactly_one_bounded_worker(self):
        service = self.make_service()
        self.assertTrue(service.start())
        self.assertTrue(service.start())
        self.assertEqual(len(service._thread.calls), 1)
        self.assertEqual(service.status()["worker_status"], "starting")

    def test_provider_order_takes_native_snapshot_after_manual_owner_wait(self):
        current = {"value": native(90000000)}
        def manual_after_wait():
            current["value"] = native(91000000, steam_button=True)
            return manual()
        service = power.MachinePowerService(
            "runtime-a", lambda: dict(current["value"]), manual_after_wait,
            storage=MemoryStorage(settings()), thread_module=FakeThread())
        snapshot, manual_state = service._read_providers()
        self.assertEqual(snapshot["read_us"], 91000000)
        self.assertTrue(snapshot["steam_button"])
        self.assertTrue(manual_state["available"])

    def test_worker_rechecks_native_activity_after_shelly_status_wait(self):
        service = self.make_service()
        start = 100000000
        self.start_session(service, start)
        due = start + 60 * 60000000
        service._switch_output = True
        service._switch_status_us = due
        service._session_start_us = start
        service._last_interaction_us = start
        service._pending_deadline_us = due
        service._pending_signature = (service._settings["revision"],
            service._activity_generation, service._session_generation, 1)
        current = {"value": native(due)}
        service.machine_snapshot = lambda: dict(current["value"])
        service.manual_snapshot = lambda: manual()
        def delayed_status(_settings):
            current["value"] = native(due + 1000000, steam_button=True)
            return True
        service._device_status = delayed_status
        off_attempts = []
        service._perform_cutoff = lambda *_args: off_attempts.append(True)
        service._switch_poll_ms = None

        self.assertTrue(service._worker_step())
        self.assertEqual(off_attempts, [])
        self.assertEqual(service.status()["blocking_reason"], "machine_in_use")


if __name__ == "__main__":
    unittest.main()
