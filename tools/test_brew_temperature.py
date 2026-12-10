import unittest
import threading
import json
from unittest import mock

from firmware import brew_temperature as brew
from firmware.coffee_control_flow_settings import default_target_flow_learning_state
from tools.native_protocol import NATIVE_PROTOCOL


class FakeClock:
    def __init__(self, milliseconds=1000):
        self.ms = milliseconds

    def now_ms(self):
        return self.ms

    def advance(self, milliseconds):
        self.ms += milliseconds


class FakeStorage:
    def __init__(self, record=None, state="valid", legacy_target=94.0):
        self.record = record or {"revision": 1,
                                 "settings": dict(brew.DEFAULT_SETTINGS)}
        self.state = state
        self.legacy_target = legacy_target
        self.writes = 0
        self.fail = None
        self.steam_enabled = False
        self.preheat_enabled = False

    def load_record(self):
        if self.state == "absent":
            return {"state": "absent"}
        if self.state == "corrupt":
            return {"state": "corrupt", "reason": "test corruption"}
        return {"state": "valid", "record": {
            "revision": self.record["revision"],
            "settings": dict(self.record["settings"])}}

    def read_legacy_target(self):
        return self.legacy_target

    def load_steam_enabled_preference(self):
        return {"state": "valid", "enabled": self.steam_enabled}

    def save_steam_enabled_preference(self, enabled):
        self.steam_enabled = enabled
        return {"state": "saved"}

    def load_preheat_enabled_preference(self):
        return {"state": "valid", "enabled": self.preheat_enabled}

    def save_preheat_enabled_preference(self, enabled):
        self.preheat_enabled = enabled
        return {"state": "saved"}

    def save_record(self, record):
        self.writes += 1
        if self.fail == "known":
            raise brew.BrewTemperatureStorageError(
                "storage_write_failed", "known failure", False)
        if self.fail == "uncertain":
            raise brew.BrewTemperatureStorageError(
                "storage_outcome_unknown", "uncertain failure", True)
        self.record = {"revision": record["revision"],
                       "settings": dict(record["settings"])}
        self.state = "valid"
        return {"state": "saved"}


class ObservedWake:
    """Expose a binary lock's wait edge to tests without changing its behavior."""
    def __init__(self, lock):
        self.lock = lock
        self.condition = threading.Condition()
        self.calls = 0
        self.before_acquire = None
        self.stop = False

    def acquire(self, *args):
        with self.condition:
            self.calls += 1
            callback = self.before_acquire
            self.condition.notify_all()
            if self.stop:
                raise StopWorker()
        if callback is not None:
            callback()
        return self.lock.acquire(*args)

    def release(self):
        return self.lock.release()

    def locked(self):
        return self.lock.locked()

    def wait_for_calls(self, count, timeout=1):
        with self.condition:
            return self.condition.wait_for(lambda: self.calls >= count,
                                           timeout=timeout)

    def stop_worker(self):
        with self.condition:
            self.stop = True
        if self.lock.locked():
            self.lock.release()


class StopWorker(Exception):
    pass


class FakeTransport:
    def __init__(self):
        self.temperature = 100.0
        self.sample_age_ms = 0
        self.sequence = 0
        self.steam_mode = False
        self.steam_mode_known = True
        self.target = 94.0
        self.target_calls = []
        self.jobs = {}
        self.clock = None
        self.timer_state = "ready"
        self.monotonic_us = 1000000
        self.snapshot_error = False

    def snapshot(self):
        if self.snapshot_error:
            raise RuntimeError("native snapshot unavailable")
        now_us = self.clock.now_ms() * 1000 if self.clock is not None else \
            self.monotonic_us
        return {"sensor_temperature_c": self.temperature,
                "temperature_c": self.temperature,
                "sample_age_ms": self.sample_age_ms,
                "sequence": self.sequence,
                "steam_mode": self.steam_mode,
                "steam_mode_known": self.steam_mode_known,
                "steam_mode_source": "assumed_brew_baseline",
                "target_temperature_c": self.target,
                "timer_state": self.timer_state,
                "monotonic_us": now_us}

    def set_target(self, value):
        self.target = float(value)
        job_id = len(self.target_calls) + 1
        self.target_calls.append(float(value))
        self.jobs[job_id] = {"job_id": job_id, "kind": "configuration",
                             "state": "completed",
                             "target_temperature_c": float(value)}
        return {"job_id": job_id, "state": "queued"}

    def job(self, job_id):
        return dict(self.jobs.get(job_id, {"job_id": job_id, "state": "unknown"}))


class FakeClaim:
    def __init__(self, owner, signals, lease_ms):
        self.owner = owner
        self.signals = tuple(signals)
        self.lease_ms = lease_ms
        self.programs = []
        self.renewals = []
        self.released = False
        self.program_pause = None
        self.program_error = None
        self.renew_pause = None

    def program(self, steps, hold=False, **kwargs):
        if self.program_pause is not None:
            entered, release = self.program_pause
            entered.set()
            release.wait(2)
        if self.program_error is not None:
            raise self.program_error
        self.programs.append((steps, hold, kwargs))
        return {"state": "accepted"}

    def renew(self, lease_ms=None):
        if self.renew_pause is not None:
            entered, release = self.renew_pause
            entered.set()
            release.wait(2)
        self.renewals.append(lease_ms)
        return {"state": "accepted"}

    def release(self):
        self.released = True
        return {"state": "released"}


class FakeControl:
    def __init__(self):
        self.claims = []
        self.manual_heater = False
        self.claim_pause = None
        self.defer_release = False
        self.deferred_releases = []
        self.owner_thread_id = None

    def claim(self, name, signals, lease_ms):
        if self.claim_pause is not None:
            entered, release = self.claim_pause
            entered.set()
            release.wait(2)
        if self.manual_heater:
            error = brew.BrewTemperatureError("override_conflict", "heater is owned")
            raise error
        claim = FakeClaim(name, signals, lease_ms)
        self.claims.append(claim)
        return claim

    def defer_claim_release(self, claim):
        if self.defer_release and threading.get_ident() != self.owner_thread_id:
            self.deferred_releases.append(claim)
            return True
        claim.release()
        return True


class FakeSubscription:
    def __init__(self):
        self.closed = False
        self.close_entered = None
        self.close_release = None

    def close(self):
        if self.close_entered is not None:
            self.close_entered.set()
        if self.close_release is not None:
            self.close_release.wait(2)
        self.closed = True
        return None


class FakeMachineData:
    def __init__(self):
        self.subscriptions = []
        self.handles = []
        self._subscribe_pause = None

    def pause_next_subscribe(self):
        entered = threading.Event()
        release = threading.Event()
        self._subscribe_pause = (entered, release)
        return entered, release

    def subscribe(self, **kwargs):
        self.subscriptions.append(kwargs)
        subscription = FakeSubscription()
        self.handles.append(subscription)
        pause = self._subscribe_pause
        self._subscribe_pause = None
        if pause is not None:
            pause[0].set()
            pause[1].wait(2)
        return subscription

    def _subscribe_batch(self, callback, **kwargs):
        kwargs["batch_callback"] = True
        return self.subscribe(callback=callback, **kwargs)


def make_service(storage=None, clock=None, transport=None, control=None,
                 machine_data=None):
    clock = clock or FakeClock()
    transport = transport or FakeTransport()
    transport.clock = clock
    control = control or FakeControl()
    service = brew.BrewTemperatureService(
        control, transport, machine_data=machine_data,
        storage=storage or FakeStorage(), runtime_id="runtime-a",
        clock_ms=clock.now_ms, start_worker=False)
    return service, clock, transport, control


def signal(service, direction, name, value, sequence, rx_us, kind="signal"):
    clock = getattr(service.transport, "clock", None)
    if clock is not None and rx_us > clock.now_ms() * 1000:
        clock.ms = (rx_us + 999) // 1000
    service.ingest_event(direction, {"kind": kind, "sequence": sequence,
        "rx_us": rx_us, "signal": name, "value": value})


def gicar_frame(adc):
    high, remainder = divmod(adc, 256)
    extra = 127 if remainder >= 128 else 0
    low = remainder - (128 if extra else 0)
    payload = bytearray(16)
    payload[7], payload[8], payload[9] = high, low, extra
    return NATIVE_PROTOCOL.protocol_make_frame("gicar_reply", payload)


def gicar_frame_event(adc, sequence, rx_us):
    frame = gicar_frame(adc)
    decoded = NATIVE_PROTOCOL.protocol_decode_frame("gicar_reply", frame)
    return {"kind": "frame", "sequence": sequence, "rx_us": rx_us,
            "view": "original", "frame": frame,
            "sensor_adc": decoded["_sensor_adc"]}


class FakeNVS:
    def __init__(self, state):
        self.state = state

    @staticmethod
    def _check_key(key):
        if len(key.encode("utf-8")) >= 16:
            raise OSError(-0x110e, "ESP_ERR_NVS_KEY_TOO_LONG")

    def get_i32(self, key):
        self._check_key(key)
        if self.state.get("read_unavailable"):
            raise RuntimeError("injected readback unavailable")
        value = self.state.get(key)
        if not isinstance(value, int) or isinstance(value, bool):
            raise OSError("not an integer")
        return value

    def get_blob(self, key, buffer):
        self._check_key(key)
        value = self.state.get(key)
        if not isinstance(value, bytes):
            raise OSError("not a blob")
        if len(value) > len(buffer):
            raise OSError("buffer too small")
        buffer[:len(value)] = value
        return len(value)

    def set_blob(self, key, value):
        self._check_key(key)
        self.state[key] = bytes(value)

    def set_i32(self, key, value):
        self._check_key(key)
        self.state[key] = int(value)

    def commit(self):
        if self.state.pop("unknown_graph_commit", False):
            self.state["read_unavailable"] = True
            raise OSError("injected lost write/readback outcome")
        if self.state.pop("unknown_target_flow_commit", False):
            self.state["read_unavailable"] = True
            raise OSError("injected target-flow write/readback outcome")
        if self.state.pop("fail_after_commit", False):
            raise OSError("lost commit response")


class TargetFlowNVS(FakeNVS):
    """Target-flow fake using the pinned MicroPython/ESP-IDF NVS error codes."""

    def get_i32(self, key):
        if self.state.get("read_unavailable"):
            raise OSError(5, "injected EIO")
        if key not in self.state:
            raise OSError(-0x1102, "ESP_ERR_NVS_NOT_FOUND")
        value = self.state[key]
        if not isinstance(value, int) or isinstance(value, bool):
            raise OSError(-0x1103, "ESP_ERR_NVS_TYPE_MISMATCH")
        return value

    def get_blob(self, key, buffer):
        if self.state.get("read_unavailable"):
            raise OSError(5, "injected EIO")
        if key not in self.state:
            raise OSError(-0x1102, "ESP_ERR_NVS_NOT_FOUND")
        value = self.state[key]
        if not isinstance(value, bytes):
            raise OSError(-0x1103, "ESP_ERR_NVS_TYPE_MISMATCH")
        if len(value) > len(buffer):
            raise OSError(-0x110c, "ESP_ERR_NVS_INVALID_LENGTH")
        buffer[:len(value)] = value
        return len(value)


class NVSStorageTests(unittest.TestCase):
    def test_absent_corrupt_wrong_type_and_valid_records_are_distinct(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        self.assertEqual(storage.load_record(), {"state": "absent"})

        state[brew.SETTINGS_BLOB_KEY] = b"partial"
        self.assertEqual(storage.load_record()["state"], "corrupt")
        state.clear()
        state[brew.SETTINGS_VERSION_KEY] = brew.SETTINGS_VERSION
        state[brew.SETTINGS_BLOB_KEY] = 17
        self.assertEqual(storage.load_record()["state"], "corrupt")

        state.clear()
        record = {"revision": 4, "settings": dict(brew.DEFAULT_SETTINGS)}
        storage.save_record(record)
        loaded = storage.load_record()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["record"], record)

    def test_uncertain_commit_is_reconciled_with_a_fresh_nvs_handle(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        state["fail_after_commit"] = True
        record = {"revision": 2, "settings": dict(brew.DEFAULT_SETTINGS)}
        result = storage.save_record(record)
        self.assertEqual(result, {"state": "saved", "reconciled": True})
        self.assertEqual(storage.load_record()["record"], record)

    def test_enabled_preference_defaults_on_and_round_trips_independently(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        self.assertEqual(storage.load_enabled_preference(),
                         {"state": "absent", "enabled": True})
        storage.save_enabled_preference(False)
        self.assertEqual(storage.load_enabled_preference(),
                         {"state": "valid", "enabled": False})
        self.assertEqual(storage.load_record()["state"], "absent",
                         "the override is independent of numeric PID settings")
        storage.save_enabled_preference(True)
        self.assertEqual(storage.load_enabled_preference(),
                         {"state": "valid", "enabled": True})

    def test_enabled_preference_write_reconciles_an_uncertain_commit(self):
        state = {brew.ENABLED_PREFERENCE_KEY: 0}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        state["fail_after_commit"] = True
        result = storage.save_enabled_preference(True)
        self.assertEqual(result, {"state": "saved", "reconciled": True})
        self.assertEqual(storage.load_enabled_preference()["enabled"], True)

    def test_steam_settings_migrate_v1_and_enabled_preference_is_independent(self):
        legacy = {key: value for key, value in brew.DEFAULT_SETTINGS.items()
                  if not key.startswith(("steam_", "preheat_", "sound_", "display_"))}
        legacy.update({"inlet_temperature_c": 23.0,
                       "heater_power_w": 1200.0, "efficiency": 0.95,
                       "loss_w": 5.0, "feedforward_scale": 1.0})
        state = {
            brew.SETTINGS_VERSION_KEY: 1,
            brew.SETTINGS_BLOB_KEY: json.dumps({
                "version": 1, "revision": 7,
                "settings": legacy,
            }).encode(),
        }
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        loaded = storage.load_record()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["record"]["revision"], 7)
        self.assertEqual(loaded["record"]["settings"]["steam_target_c"], 140.0)
        self.assertNotIn("heater_power_w", loaded["record"]["settings"])
        self.assertEqual(loaded["record"]["settings"]["flow_ml_s"], 2.0)
        self.assertEqual(storage.load_steam_enabled_preference(),
                         {"state": "absent", "enabled": False})
        storage.save_steam_enabled_preference(True)
        self.assertEqual(storage.load_steam_enabled_preference(),
                         {"state": "valid", "enabled": True})
        self.assertEqual(storage.load_enabled_preference()["state"], "absent")
        self.assertEqual(storage.load_preheat_enabled_preference(),
                         {"state": "absent", "enabled": False})
        storage.save_preheat_enabled_preference(True)
        self.assertEqual(storage.load_preheat_enabled_preference(),
                         {"state": "valid", "enabled": True})
        self.assertEqual(storage.load_record()["state"], "valid")

    def test_v5_settings_gain_preheat_defaults_and_enable_stays_off(self):
        legacy = {key: value for key, value in brew.DEFAULT_SETTINGS.items()
                  if not key.startswith(("preheat_", "display_"))}
        blob = json.dumps({"version": 5, "revision": 8,
                           "settings": legacy}).encode()
        self.assertEqual(brew.decode_record(blob)["settings"],
                         brew.DEFAULT_SETTINGS)
        state = {brew.SETTINGS_VERSION_KEY: 5, brew.SETTINGS_BLOB_KEY: blob}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        loaded = storage.load_record()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["record"]["settings"], brew.DEFAULT_SETTINGS)
        self.assertEqual(storage.load_preheat_enabled_preference(),
                         {"state": "absent", "enabled": False})

    def test_legacy_thermal_controls_migrate_without_user_settings(self):
        legacy_v2 = {key: value for key, value in brew.DEFAULT_SETTINGS.items()
                     if not key.startswith(("sound_", "preheat_", "display_"))}
        legacy_v2.update({"inlet_temperature_c": 23.0,
                          "heater_power_w": 1200.0, "efficiency": 0.95,
                          "loss_w": 5.0, "feedforward_scale": 1.0})
        state = {
            brew.SETTINGS_VERSION_KEY: 2,
            brew.SETTINGS_BLOB_KEY: json.dumps({
                "version": 2, "revision": 11,
                "settings": legacy_v2,
            }).encode(),
        }
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        loaded = storage.load_record()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["record"]["revision"], 11)
        self.assertEqual(loaded["record"]["settings"],
                         brew.DEFAULT_SETTINGS)
        storage.save_record(loaded["record"])
        self.assertEqual(state[brew.SETTINGS_VERSION_KEY],
                         brew.SETTINGS_VERSION)

        state[brew.SETTINGS_VERSION_KEY] = 2
        self.assertEqual(storage.load_record()["state"], "corrupt",
                         "NVS version marker and record version must agree")
        legacy_v4 = {key: value for key, value in brew.DEFAULT_SETTINGS.items()
                     if not key.startswith(("preheat_", "display_"))}
        legacy_v4.update({"inlet_temperature_c": 23.0,
                          "heater_power_w": 1200.0, "efficiency": 0.95,
                          "loss_w": 5.0, "feedforward_scale": 1.0,
                          "heat_schedule_enabled": 1, "heat_boost_s": 3.0,
                          "heat_boost_duty": 1.0, "heat_taper_s": 3.0,
                          "heat_trim_limit": 0.15})
        migrated = brew.decode_record(json.dumps({
            "version": 4, "revision": 12, "settings": legacy_v4
        }).encode())
        self.assertEqual(migrated["settings"], brew.DEFAULT_SETTINGS)
        version_four_state = {
            brew.SETTINGS_VERSION_KEY: 4,
            brew.SETTINGS_BLOB_KEY: json.dumps({
                "version": 4, "revision": 12, "settings": legacy_v4
            }).encode(),
        }
        version_four_storage = brew.NVSConfigStorage(
            lambda: FakeNVS(version_four_state))
        version_four_loaded = version_four_storage.load_record()
        self.assertEqual(version_four_loaded["state"], "valid")
        self.assertEqual(version_four_loaded["record"]["settings"],
                         brew.DEFAULT_SETTINGS)
        for name in ("heat_schedule_enabled", "heat_boost_s",
                     "inlet_temperature_c", "heater_power_w",
                     "efficiency", "loss_w", "feedforward_scale"):
            with self.subTest(name=name):
                with self.assertRaises(brew.BrewTemperatureError):
                    brew.validate_settings({name: 1})

    def test_sound_settings_extend_existing_record_and_validate(self):
        old_settings = {key: value for key, value in brew.DEFAULT_SETTINGS.items()
                        if not key.startswith(("sound_", "preheat_", "display_"))}
        old_settings.update({"inlet_temperature_c": 23.0,
            "heater_power_w": 1200.0, "efficiency": 0.95,
            "loss_w": 5.0, "feedforward_scale": 1.0,
            "heat_schedule_enabled": 1, "heat_boost_s": 3.0,
            "heat_boost_duty": 1.0, "heat_taper_s": 3.0,
            "heat_trim_limit": 0.15})
        state = {brew.SETTINGS_VERSION_KEY: 3,
                 brew.SETTINGS_BLOB_KEY: json.dumps({"version": 3, "revision": 12,
                                                    "settings": old_settings}).encode()}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        loaded = storage.load_record()
        self.assertEqual(loaded["state"], "valid")
        record = loaded["record"]
        self.assertEqual(record["settings"]["sound_volume"], 80)
        self.assertEqual(record["settings"]["sound_muted"], 0)
        record["settings"].update(sound_volume=255, sound_muted=1)
        storage.save_record(record)
        self.assertEqual(storage.load_record()["record"], record)
        for key, invalid in (("sound_volume", -1), ("sound_volume", 256),
                             ("sound_volume", 1.5), ("sound_volume", True),
                             ("sound_muted", 2), ("sound_muted", 0.5)):
            with self.subTest(key=key, invalid=invalid), \
                    self.assertRaises(brew.BrewTemperatureError):
                brew.validate_settings({key: invalid})

    def test_steam_target_and_gains_validate_as_raw_settings(self):
        candidate = brew.validate_settings({"steam_target_c": 140.0,
            "steam_kp": 0.3, "steam_ki": 0.02, "steam_kd": 1.0})
        self.assertEqual(candidate["steam_target_c"], 140.0)
        self.assertEqual(brew.boiler_target_c(candidate),
                         candidate["target_temperature_c"] + candidate["e_c"])
        with self.assertRaises(brew.BrewTemperatureError):
            brew.validate_settings({"steam_target_c": 150.1})

    def test_graph_mask_uses_one_versioned_integer_with_zero_and_corrupt_fallback(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        self.assertEqual(storage.load_graph_mask(),
            {"state": "absent", "mask": brew.DEFAULT_GRAPH_MASK})
        self.assertEqual(brew.GRAPH_MASK_KEY, "graph_mask_v2")
        self.assertEqual(storage.save_graph_mask(0),
                         {"state": "saved", "reconciled": False})
        self.assertEqual(state[brew.GRAPH_MASK_KEY], 0)
        self.assertEqual(storage.load_graph_mask(), {"state": "valid", "mask": 0})
        self.assertEqual(storage.load_record()["state"], "absent",
                         "graph visibility is independent of temperature settings")
        self.assertEqual(storage.save_graph_mask(15),
                         {"state": "saved", "reconciled": False})
        with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
            storage.save_graph_mask(32)
        self.assertEqual(caught.exception.code, "invalid_graph_mask")

        state[brew.GRAPH_MASK_KEY] = 32
        self.assertEqual(storage.load_graph_mask(), {
            "state": "corrupt", "mask": brew.DEFAULT_GRAPH_MASK,
            "error": "invalid_graph_mask"})
        state[brew.GRAPH_MASK_KEY] = b"bad"
        self.assertEqual(storage.load_graph_mask(), {
            "state": "corrupt", "mask": brew.DEFAULT_GRAPH_MASK,
            "error": "invalid_graph_mask_type"})

    def test_graph_mask_migrates_legacy_all_lines_and_preserves_subsets(self):
        all_lines = {brew.LEGACY_GRAPH_MASK_KEY: 0x0f}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(all_lines))
        self.assertEqual(storage.load_graph_mask(), {
            "state": "valid", "mask": 0x1f, "migrated": True})
        self.assertEqual(all_lines[brew.GRAPH_MASK_KEY], 0x1f)

        custom_subset = {brew.LEGACY_GRAPH_MASK_KEY: 0x05}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(custom_subset))
        self.assertEqual(storage.load_graph_mask(), {
            "state": "valid", "mask": 0x05, "migrated": True})
        self.assertEqual(custom_subset[brew.GRAPH_MASK_KEY], 0x05)

    def test_graph_mask_readback_reconciles_commit_and_preserves_unknown(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        state["fail_after_commit"] = True
        self.assertEqual(storage.save_graph_mask(4),
                         {"state": "saved", "reconciled": True})
        self.assertEqual(storage.load_graph_mask(), {"state": "valid", "mask": 4})

        state["unknown_graph_commit"] = True
        unknown = storage.save_graph_mask(8)
        self.assertEqual(unknown["state"], "unknown")
        self.assertEqual(unknown["readback"]["state"], "unavailable")

    def test_display_rotation_is_an_independent_versioned_integer(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        self.assertEqual(storage.load_display_rotation(),
            {"state": "absent", "rotation": brew.DEFAULT_DISPLAY_ROTATION})
        self.assertEqual(brew.DISPLAY_ROTATION_KEY, "display_rot_v1")
        self.assertLessEqual(len(brew.DISPLAY_ROTATION_KEY.encode("utf-8")), 15)
        self.assertEqual(storage.save_display_rotation(0),
            {"state": "saved", "reconciled": False})
        self.assertEqual(storage.load_display_rotation(),
                         {"state": "valid", "rotation": 0})
        self.assertEqual(storage.load_record()["state"], "absent",
            "screen rotation stays independent from thermal algorithm settings")
        with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
            storage.save_display_rotation(True)
        self.assertEqual(caught.exception.code, "invalid_display_rotation")
        state[brew.DISPLAY_ROTATION_KEY] = 4
        self.assertEqual(storage.load_display_rotation(), {
            "state": "corrupt", "rotation": brew.DEFAULT_DISPLAY_ROTATION,
            "error": "invalid_display_rotation"})
        state[brew.DISPLAY_ROTATION_KEY] = b"bad"
        self.assertEqual(storage.load_display_rotation(), {
            "state": "corrupt", "rotation": brew.DEFAULT_DISPLAY_ROTATION,
            "error": "invalid_display_rotation_type"})

    def test_display_rotation_commit_readback_reconciles_or_reports_unknown(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        state["fail_after_commit"] = True
        self.assertEqual(storage.save_display_rotation(3),
            {"state": "saved", "reconciled": True})
        self.assertEqual(storage.load_display_rotation(),
                         {"state": "valid", "rotation": 3})
        state["read_unavailable"] = True
        unknown = storage.save_display_rotation(2)
        self.assertEqual(unknown["state"], "unknown")
        self.assertEqual(unknown["readback"]["state"], "unavailable")

    def test_output_stop_settings_have_defaults_absence_and_atomic_round_trip(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        self.assertEqual(storage.load_output_stop_settings(), {"state": "absent"})
        values = {"enabled": False, "runout_cg": 120, "delay_ms": 750}
        self.assertEqual(storage.save_output_stop_settings(values),
                         {"state": "saved", "reconciled": False})
        loaded = storage.load_output_stop_settings()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["settings"], values)
        self.assertEqual(state[brew.OUTPUT_STOP_SETTINGS_VERSION_KEY],
                         brew.OUTPUT_STOP_SETTINGS_VERSION)
        self.assertIsInstance(state[brew.OUTPUT_STOP_SETTINGS_BLOB_KEY], bytes)
        self.assertEqual(storage.load_record()["state"], "absent",
                         "stop settings use an independent NVS record")

    def test_output_stop_settings_detect_partial_wrong_type_and_invalid_records(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        state[brew.OUTPUT_STOP_SETTINGS_BLOB_KEY] = b"partial"
        self.assertEqual(storage.load_output_stop_settings()["state"], "corrupt")
        state.clear()
        state[brew.OUTPUT_STOP_SETTINGS_VERSION_KEY] = b"wrong marker type"
        self.assertEqual(storage.load_output_stop_settings()["state"], "corrupt")
        state.clear()
        state[brew.OUTPUT_STOP_SETTINGS_VERSION_KEY] = \
            brew.OUTPUT_STOP_SETTINGS_VERSION
        state[brew.OUTPUT_STOP_SETTINGS_BLOB_KEY] = b"{}"
        self.assertEqual(storage.load_output_stop_settings()["state"], "corrupt")

    def test_output_stop_settings_reconciles_lost_commit_reply(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(state))
        state["fail_after_commit"] = True
        values = {"enabled": True, "runout_cg": 60, "delay_ms": 1250}
        self.assertEqual(storage.save_output_stop_settings(values),
                         {"state": "saved", "reconciled": True})
        self.assertEqual(storage.load_output_stop_settings()["settings"], values)

    def test_target_flow_settings_default_absence_and_versioned_round_trip(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        self.assertEqual(storage.load_target_flow_settings(), {"state": "absent"})
        self.assertEqual(brew.DEFAULT_TARGET_FLOW_SETTINGS, {
            "enabled": True, "delay_ms": 2750,
            "drive_exponent": 1.7822627,
            "pressure_coefficient_per_bar": 0.1591696,
            "delay_learning_rate": 0.1,
            "log_flow_observation_noise_sd": 0.08,
            "learning_window_shots": 10,
            "max_pressure_mbar": 9000,
            "handoff_pressure_mbar": 4000,
            "flow_curve_cg_s": [],
            "pressure_curve_mbar": []})

        on_settings = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS, delay_ms=1250,
                           drive_exponent=1.4,
                           pressure_coefficient_per_bar=0.4,
                           flow_curve_cg_s=list(range(100, 1100, 100)),
                           pressure_curve_mbar=list(range(1000, 11000, 1000)))
        self.assertEqual(storage.save_target_flow_settings(on_settings),
                         {"state": "saved", "reconciled": False})
        loaded = storage.load_target_flow_settings()
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["settings"], on_settings)
        self.assertEqual(state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY],
                         brew.TARGET_FLOW_SETTINGS_VERSION)
        self.assertIsInstance(state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY], bytes)

        off_settings = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
                            enabled=False, delay_ms=0)
        self.assertEqual(storage.save_target_flow_settings(off_settings),
                         {"state": "saved", "reconciled": False})
        self.assertEqual(storage.load_target_flow_settings()["settings"],
                         off_settings)
        self.assertEqual(storage.load_record()["state"], "absent",
                         "target-flow preferences use an independent record")

    def test_target_flow_legacy_enable_delay_migrates_with_new_defaults(self):
        state = {
            brew.TARGET_FLOW_SETTINGS_VERSION_KEY: 1,
            brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                b'{"version":1,"enabled":false,"delay_ms":875}',
        }
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        loaded = storage.load_target_flow_settings()
        expected = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS, enabled=False)
        self.assertEqual(loaded["state"], "valid")
        self.assertEqual(loaded["settings"], expected)
        self.assertTrue(loaded["legacy"])
        self.assertEqual(storage.save_target_flow_settings(expected),
                         {"state": "saved", "reconciled": False})
        self.assertEqual(state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY],
                         brew.TARGET_FLOW_SETTINGS_VERSION)
        self.assertEqual(storage.load_target_flow_settings()["settings"],
                         expected)

    def test_target_flow_largest_admitted_tables_fit_nvs_bound(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        settings = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
            drive_exponent=1.2345678901234567,
            pressure_coefficient_per_bar=1.9876543210987654,
            log_flow_observation_noise_sd=0.9876543210987654,
            learning_window_shots=10,
            delay_learning_rate=0.8765432109876543,
            flow_curve_cg_s=[2000] * 10,
            pressure_curve_mbar=[12000] * 10)
        self.assertEqual(storage.save_target_flow_settings(settings)["state"],
                         "saved")
        blob = state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY]
        self.assertLessEqual(len(blob), brew.MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES)
        self.assertEqual(storage.load_target_flow_settings()["settings"], settings)

    def test_target_flow_v2_ignores_legacy_ramp_rate_without_tables(self):
        state = {brew.TARGET_FLOW_SETTINGS_VERSION_KEY: 2,
                 brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                    b'{"version":2,"enabled":false,"delay_ms":875,'
                    b'"ramp_rate_percent_per_s":3.5}'}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        loaded = storage.load_target_flow_settings()
        expected = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS, enabled=False)
        self.assertEqual(loaded["settings"], expected)
        self.assertTrue(loaded["legacy"])

    def test_target_flow_v3_migrates_seed_and_preserves_tables(self):
        flow_table = [0, 0, 0, 0, 299, 706, 931, 960, 1053, 995]
        pressure_table = [887, 655, 439, 1331, 1251, 1110, 830,
                          4934, 11170, 11193]
        v3 = {"version": 3, "enabled": False, "delay_ms": 1000,
            "drive_slew_percent_per_s": 3.5, "prediction_gain": 1.4,
            "delay_learning_rate": 0.37, "max_pressure_mbar": 8800,
            "flow_curve_cg_s": flow_table,
            "pressure_curve_mbar": pressure_table}
        state = {brew.TARGET_FLOW_SETTINGS_VERSION_KEY: 3,
                 brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                    brew._json.dumps(v3).encode("utf-8")}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        loaded = storage.load_target_flow_settings()
        expected = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
            enabled=False,
            delay_learning_rate=0.37, max_pressure_mbar=8800,
            flow_curve_cg_s=flow_table, pressure_curve_mbar=pressure_table)
        self.assertEqual(loaded["settings"], expected)
        self.assertTrue(loaded["legacy"])
        self.assertEqual(storage.save_target_flow_settings(expected)["state"],
                         "saved")
        self.assertEqual(state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY], 7)
        restored = storage.load_target_flow_settings()["settings"]
        self.assertEqual(restored["flow_curve_cg_s"], flow_table)
        self.assertEqual(restored["pressure_curve_mbar"], pressure_table)
        self.assertEqual(restored, expected)

    def test_target_flow_v4_preserves_live_means_and_calibration_in_v7(self):
        flow_table = [0, 0, 0, 0, 299, 706, 931, 960, 1053, 995]
        pressure_table = [887, 655, 439, 1331, 1251, 1110, 830,
                          4934, 11170, 11193]
        legacy = {"version": 4, "enabled": True, "delay_ms": 2367,
            "drive_slew_percent_per_s": 2.0,
            "drive_exponent": 2.405033,
            "pressure_coefficient_per_bar": 0.14449547,
            "prediction_learning_rate": 0.05,
            "delay_learning_rate": 0.1, "learning_window_ms": 5000,
            "max_pressure_mbar": 9000,
            "flow_curve_cg_s": flow_table,
            "pressure_curve_mbar": pressure_table}
        state = {brew.TARGET_FLOW_SETTINGS_VERSION_KEY: 4,
                 brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                    brew._json.dumps(legacy).encode("utf-8")}
        class CountingTargetFlowNVS(TargetFlowNVS):
            def commit(self):
                self.state["target_flow_commit_count"] = \
                    self.state.get("target_flow_commit_count", 0) + 1
                super().commit()
        storage = brew.NVSConfigStorage(
            lambda: CountingTargetFlowNVS(state))
        loaded = storage.load_target_flow_settings()
        expected = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
            delay_ms=2367, drive_exponent=2.405033,
            pressure_coefficient_per_bar=0.14449547,
            flow_curve_cg_s=flow_table, pressure_curve_mbar=pressure_table)
        self.assertEqual(loaded["settings"], expected)
        self.assertTrue(loaded["legacy"])
        self.assertEqual(loaded["learning_state"]["mean_drive_exponent"],
                         expected["drive_exponent"])
        self.assertEqual(loaded["learning_state"]["delay_ms"], 2367)
        self.assertEqual(storage.save_target_flow_settings(
            expected, loaded["learning_state"])["state"], "saved")
        self.assertEqual(state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY], 7)
        self.assertEqual(state[brew.TARGET_FLOW_LEARNING_VERSION_KEY], 1)
        self.assertEqual(state["target_flow_commit_count"], 1)
        restored = storage.load_target_flow_settings()
        self.assertEqual(restored["settings"], expected)
        self.assertEqual(restored["learning_state"], loaded["learning_state"])

    def test_target_flow_settings_reject_bad_versions_and_unavailable_reads(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY] = b"partial"
        self.assertEqual(storage.load_target_flow_settings(), {
            "state": "corrupt", "error": "missing_version_marker"})
        original = dict(state)
        with self.assertRaises(brew.BrewTemperatureStorageError):
            storage.save_target_flow_settings(dict(
                brew.DEFAULT_TARGET_FLOW_SETTINGS,
                enabled=False, delay_ms=700))
        self.assertEqual(state, original, "corrupt data is never overwritten")

        state.clear()
        state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY] = b""
        self.assertEqual(storage.load_target_flow_settings()["state"], "corrupt")
        state.clear()
        state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY] = b""
        self.assertEqual(storage.load_target_flow_settings()["state"], "corrupt")
        state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY] = 17
        self.assertEqual(storage.load_target_flow_settings(), {
            "state": "corrupt", "error": "invalid_blob_type"})

        state.clear()
        state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY] = 9
        state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY] = b'{"version":9}'
        self.assertEqual(storage.load_target_flow_settings(), {
            "state": "corrupt", "error": "unsupported_version"})
        state[brew.TARGET_FLOW_SETTINGS_VERSION_KEY] = \
            brew.TARGET_FLOW_SETTINGS_VERSION
        state[brew.TARGET_FLOW_SETTINGS_BLOB_KEY] = b"not json"
        self.assertEqual(storage.load_target_flow_settings()["state"], "corrupt")

        state.clear()
        invalid = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
                       pressure_curve_mbar=[12001] * 10)
        with self.assertRaises(ValueError):
            storage.save_target_flow_settings(invalid)
        self.assertEqual(state, {},
                         "out-of-range tuning is rejected before storage access")
        state["read_unavailable"] = True
        self.assertEqual(storage.load_target_flow_settings()["state"],
                         "unavailable")

    def test_target_flow_settings_reconciles_uncertain_commit_without_replay(self):
        state = {}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        state["fail_after_commit"] = True
        values = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
                      enabled=False, delay_ms=875)
        self.assertEqual(storage.save_target_flow_settings(values), {
            "state": "saved", "reconciled": True})
        self.assertEqual(storage.load_target_flow_settings()["settings"], values)

        unknown_state = {}
        unknown_storage = brew.NVSConfigStorage(
            lambda: TargetFlowNVS(unknown_state))
        unknown_state["unknown_target_flow_commit"] = True
        with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
            unknown_storage.save_target_flow_settings(
                dict(brew.DEFAULT_TARGET_FLOW_SETTINGS, delay_ms=1800))
        self.assertTrue(caught.exception.uncertain)
        self.assertEqual(caught.exception.code,
                         "target_flow_settings_outcome_unknown")
        self.assertEqual(unknown_storage.load_target_flow_settings()["state"],
                         "unavailable")

    def test_target_flow_float_readback_tolerance_preserves_real_failures(self):
        for delta, saved in ((2.9802324e-8, True), (0.01, False)):
            state = {}
            class RoundedNVS(TargetFlowNVS):
                def commit(self):
                    super().commit()
                    key = brew.TARGET_FLOW_LEARNING_BLOB_KEY
                    record = brew._json.loads(self.state[key].decode())
                    record['state']['delay_log_evidence'][13] += delta
                    self.state[key] = brew._json.dumps(record).encode()
            storage = brew.NVSConfigStorage(lambda: RoundedNVS(state))
            settings = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS)
            learning = default_target_flow_learning_state(settings)
            learning['delay_log_evidence'][13] = -0.45668673515319824
            if saved:
                self.assertEqual(storage.save_target_flow_settings(settings, learning)['state'], 'saved')
            else:
                with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
                    storage.save_target_flow_settings(settings, learning)
                self.assertEqual(caught.exception.code, 'target_flow_settings_outcome_unknown')

    def test_v5_preserves_calibration_and_posterior_without_inventing_history(self):
        settings = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
            drive_exponent=2.0926256, pressure_coefficient_per_bar=0.16743764,
            delay_ms=2778, flow_curve_cg_s=[0, 0, 0, 0, 299, 706, 931, 960, 1053, 995],
            pressure_curve_mbar=[887, 655, 439, 1331, 1251, 1110, 830, 4934, 11170, 11193])
        learning = default_target_flow_learning_state(settings)
        learning.update(independent_observations=95, completed_shots=3,
                        covariance_nn=0.026217, covariance_kk=0.000597)
        old = dict(settings, version=5, posterior_process_noise_per_shot=0.0001)
        del old["learning_window_shots"]
        state = {brew.TARGET_FLOW_SETTINGS_VERSION_KEY: 5,
            brew.TARGET_FLOW_SETTINGS_BLOB_KEY: brew._json.dumps(old).encode(),
            brew.TARGET_FLOW_LEARNING_VERSION_KEY: 1,
            brew.TARGET_FLOW_LEARNING_BLOB_KEY: brew._json.dumps(
                {"version": 1, "state": learning}).encode()}
        storage = brew.NVSConfigStorage(lambda: TargetFlowNVS(state))
        loaded = storage.load_target_flow_settings()
        self.assertEqual(loaded["settings"], settings)
        self.assertEqual(loaded["learning_state"], learning)
        self.assertNotIn("learning_archive", loaded)
        storage.save_target_flow_settings(settings, learning)
        restored = storage.load_target_flow_settings()
        archive = brew.flow_learning.decode(restored["learning_archive"], settings)
        self.assertEqual(archive["shots"], [])
        self.assertAlmostEqual(archive["prior"][0], settings["drive_exponent"], places=6)
        self.assertEqual(restored["learning_state"], learning)
        state[brew.TARGET_FLOW_ARCHIVE_BLOB_KEY] = b"invalid"
        self.assertEqual(storage.load_target_flow_settings()["state"], "corrupt")

    def test_target_flow_known_commit_failure_preserves_absent_record(self):
        class TransactionalNVS(TargetFlowNVS):
            def __init__(self, state):
                super().__init__(state)
                self.pending = {}

            def set_blob(self, key, value):
                self.pending[key] = bytes(value)

            def set_i32(self, key, value):
                self.pending[key] = int(value)

            def commit(self):
                self.pending.clear()
                raise OSError("injected pre-commit failure")

        state = {}
        storage = brew.NVSConfigStorage(lambda: TransactionalNVS(state))
        with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
            storage.save_target_flow_settings(
                dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
                     enabled=False, delay_ms=900))
        self.assertEqual(caught.exception.code,
                         "target_flow_settings_write_failed")
        self.assertFalse(caught.exception.uncertain)
        self.assertEqual(storage.load_target_flow_settings(), {"state": "absent"})

    def test_target_flow_eio_is_unavailable_and_cannot_overwrite_saved_off(self):
        class UnreadableNVS(TargetFlowNVS):
            def __init__(self, state):
                super().__init__(state)
                self.writes = []

            def get_i32(self, key):
                raise OSError(5, "injected EIO")

            def get_blob(self, key, buffer):
                raise OSError(5, "injected EIO")

            def set_i32(self, key, value):
                self.writes.append(("i32", key, value))

            def set_blob(self, key, value):
                self.writes.append(("blob", key, bytes(value)))

            def commit(self):
                self.writes.append(("commit",))

        saved_off = dict(brew.DEFAULT_TARGET_FLOW_SETTINGS,
                         enabled=False, delay_ms=900)
        record = {"version": brew.TARGET_FLOW_SETTINGS_VERSION}
        record.update(saved_off)
        state = {
            brew.TARGET_FLOW_SETTINGS_VERSION_KEY:
                brew.TARGET_FLOW_SETTINGS_VERSION,
            brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                brew._json.dumps(record).encode("utf-8"),
        }
        handle = UnreadableNVS(state)
        storage = brew.NVSConfigStorage(lambda: handle)
        self.assertEqual(storage.load_target_flow_settings()["state"],
                         "unavailable")
        with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
            storage.save_target_flow_settings(
                dict(brew.DEFAULT_TARGET_FLOW_SETTINGS))
        self.assertEqual(caught.exception.code,
                         "target_flow_settings_storage_unavailable")
        self.assertEqual(handle.writes, [],
                         "an EIO read cannot be treated as an absent preference")

        class UnreadableBlobNVS(TargetFlowNVS):
            def __init__(self, state):
                super().__init__(state)
                self.writes = []

            def get_blob(self, key, buffer):
                if key == brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                    raise OSError(5, "injected blob EIO")
                return super().get_blob(key, buffer)

            def set_i32(self, key, value):
                self.writes.append(("i32", key, value))

            def set_blob(self, key, value):
                self.writes.append(("blob", key, bytes(value)))

            def commit(self):
                self.writes.append(("commit",))

        saved_record = {"version": brew.TARGET_FLOW_SETTINGS_VERSION}
        saved_record.update(saved_off)
        blob_state = {
            brew.TARGET_FLOW_SETTINGS_VERSION_KEY:
                brew.TARGET_FLOW_SETTINGS_VERSION,
            brew.TARGET_FLOW_SETTINGS_BLOB_KEY:
                brew._json.dumps(saved_record).encode("utf-8"),
        }
        blob_handle = UnreadableBlobNVS(blob_state)
        blob_storage = brew.NVSConfigStorage(lambda: blob_handle)
        self.assertEqual(blob_storage.load_target_flow_settings()["state"],
                         "unavailable")
        with self.assertRaises(brew.BrewTemperatureStorageError) as caught:
            blob_storage.save_target_flow_settings(
                dict(brew.DEFAULT_TARGET_FLOW_SETTINGS))
        self.assertEqual(caught.exception.code,
                         "target_flow_settings_storage_unavailable")
        self.assertEqual(blob_handle.writes, [],
                         "a blob-read EIO cannot be treated as corrupt/absent")


class BrewTemperatureTests(unittest.TestCase):
    def prime_fresh_inputs(self, service, transport, clock):
        signal(service, "gicar", "brew_button", False, 1, 1000000)
        signal(service, "gicar", "steam_button", False, 1, 1000000)
        signal(service, "gicar", "hot_water_button", False, 1, 1000000)
        signal(service, "lcc", "brew_path_pump", False, 2, 1000000)
        signal(service, "lcc", "brew_path_valve", False, 2, 1000000)
        service.ingest_event("gicar", gicar_frame_event(500, 1, 1000000))
        transport.sequence = 1
        service.step(transport.snapshot())

    def start_extraction(self, service, transport, rx_us=1100000,
                         sequence=2, pump=True, valve=True):
        transport.timer_state = "shot"
        signal(service, "gicar", "brew_button", True, sequence, rx_us, "rising")
        signal(service, "lcc", "brew_path_pump", pump, sequence + 1, rx_us + 10000)
        signal(service, "lcc", "brew_path_valve", valve, sequence + 1, rx_us + 10000)
        transport.sequence = sequence
        return service.step(transport.snapshot())

    def test_boot_is_disabled_migration_uses_legacy_and_runtime_enable_is_not_persisted(self):
        storage = FakeStorage(state="absent", legacy_target=96.5)
        service, _clock, _transport, _control = make_service(storage=storage)
        self.assertFalse(service.status()["enabled"])
        self.assertEqual(service.status()["target_temperature_c"], 96.5)
        self.assertEqual(service.initial_target_profile(), 96.5)
        self.assertEqual(service.status()["revision"], 1)
        self.assertEqual(storage.writes, 1)
        service.set_enabled(True)
        self.assertTrue(service.status()["enabled"])
        rebooted, _clock2, _transport2, _control2 = make_service(storage=storage)
        self.assertFalse(rebooted.status()["enabled"])
        self.assertEqual(rebooted.status()["target_temperature_c"], 96.5)

    def test_settings_snapshot_and_config_job_waiters_publish_success_and_failure(self):
        class Waiter:
            def __init__(self):
                self.set_count = 0

            def set(self):
                self.set_count += 1

        service, _clock, _transport, _control = make_service()
        ui_waiter = Waiter()
        service.bind_ui_wakeup(ui_waiter)
        wake_calls = []
        service.bind_asyncio_wake_main_task(
            lambda: wake_calls.append("main"))
        snapshot = service.settings_snapshot()
        self.assertEqual(snapshot["revision"], service.status()["revision"])
        snapshot["settings"]["kp"] = 999
        self.assertNotEqual(service.settings_snapshot()["settings"]["kp"], 999)

        receipt = service.request_update(
            {"kp": 0.25}, snapshot["revision"], "wait-success", "runtime-a")
        duplicate = service.request_update(
            {"kp": 0.25}, snapshot["revision"], "wait-success", "runtime-a")
        self.assertEqual(duplicate["config_job_id"], receipt["config_job_id"])
        success_waiters = (Waiter(), Waiter())
        cancelled_waiter = Waiter()
        for waiter in success_waiters + (cancelled_waiter,):
            self.assertIsNone(service.register_job_waiter(
                receipt["config_job_id"], waiter))
        service.unregister_job_waiter(receipt["config_job_id"], cancelled_waiter)
        service.process_pending()
        self.assertEqual(service.job(receipt["config_job_id"])["state"],
                         "completed")
        self.assertEqual([waiter.set_count for waiter in success_waiters], [1, 1])
        self.assertEqual(cancelled_waiter.set_count, 0)
        self.assertEqual(ui_waiter.set_count, 1)
        self.assertEqual(wake_calls, ["main"])

        storage = FakeStorage()
        storage.fail = "known"
        failed_service, _clock, _transport, _control = make_service(storage=storage)
        failed_wake = Waiter()
        failed_service.bind_asyncio_wake_main_task(
            lambda: wake_calls.append("failed-main"))
        failed = failed_service.request_update(
            {"kp": 0.25}, 1, "wait-failure", "runtime-a")
        self.assertIsNone(failed_service.register_job_waiter(
            failed["config_job_id"], failed_wake))
        failed_service.process_pending()
        self.assertEqual(failed_service.job(failed["config_job_id"])["state"],
                         "failed")
        self.assertEqual(failed_wake.set_count, 1)
        self.assertEqual(wake_calls, ["main", "failed-main"])

    def test_corrupt_python_settings_do_not_install_a_native_target_profile(self):
        storage = FakeStorage(state="corrupt", legacy_target=97.5)
        service, _clock, _transport, _control = make_service(storage=storage)

        self.assertFalse(service.status()["available"])
        self.assertIsNone(service.initial_target_profile())
        self.assertEqual(service.status()["target_temperature_c"], 97.5)
        self.assertEqual(storage.writes, 0,
                         "corrupt settings do not silently migrate or overwrite")

    def test_absent_settings_with_failed_migration_leave_native_fallback_eligible(self):
        storage = FakeStorage(state="absent", legacy_target=96.5)
        storage.fail = "known"
        service, _clock, _transport, _control = make_service(storage=storage)

        self.assertIsNone(service.initial_target_profile())
        self.assertFalse(service.status()["available"])
        self.assertEqual(storage.writes, 1)

    def test_assumed_brew_state_and_pump_bits_without_fresh_start_never_claim(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        signal(service, "lcc", "brew_path_pump", True, 3, 1050000)
        signal(service, "lcc", "brew_path_valve", True, 3, 1050000)
        transport.sequence = 2
        service.step(transport.snapshot())
        self.assertFalse(control.claims)
        self.assertEqual(service.status()["phase"], "armed")

    def test_cleaning_timer_releases_override_and_rearms_next_shot(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        self.assertTrue(service.status()["active"])
        self.assertEqual(len(control.claims), 1)

        transport.timer_state = "cleaning"
        transport.monotonic_us += 100000
        transport.sequence += 1
        status = service.step(transport.snapshot())
        self.assertFalse(status["active"])
        self.assertTrue(control.claims[0].released)
        self.assertEqual(status["reason"], "cleaning_cycle")

        signal(service, "gicar", "brew_button", False, 4,
               transport.monotonic_us + 10000)
        clock.ms += 100
        self.start_extraction(service, transport,
                              rx_us=transport.monotonic_us + 20000,
                              sequence=5)
        self.assertTrue(service.status()["active"])
        self.assertEqual(len(control.claims), 2)

    def test_native_receive_timestamps_reject_queued_data_despite_fresh_callbacks(self):
        clock = FakeClock(800)
        service, _clock, transport, control = make_service(clock=clock)
        service.set_enabled(True)
        transport.timer_state = "shot"
        clock.ms = 2000
        signal(service, "gicar", "brew_button", False, 1, 900000)
        signal(service, "gicar", "steam_button", False, 1, 900000)
        signal(service, "gicar", "hot_water_button", False, 1, 900000)
        service.ingest_event("gicar", gicar_frame_event(500, 1, 900000))
        signal(service, "gicar", "brew_button", True, 2, 1000000, "rising")
        signal(service, "lcc", "brew_path_pump", True, 3, 1000000)
        signal(service, "lcc", "brew_path_valve", True, 3, 1000000)
        transport.sequence = 1
        transport.sample_age_ms = 0
        status = service.step(transport.snapshot())
        self.assertFalse(status["active"])
        self.assertFalse(control.claims)
        self.assertEqual(status["reason"], "stale_gicar")

    def test_disabled_step_refreshes_raw_temperature_and_preserves_native_age(self):
        service, _clock, transport, control = make_service()
        self.assertIsNone(service.status()["sensor_temperature_c"])
        transport.temperature = 97.6
        transport.sample_age_ms = 0
        fresh = service.step(transport.snapshot())
        self.assertEqual(fresh["sensor_temperature_c"], 97.6)
        self.assertEqual(fresh["sample_age_ms"], 0)
        self.assertEqual(fresh["phase"], "disabled")
        self.assertFalse(control.claims)
        self.assertIsNone(service._last_sensor_event_sequence,
                         "off-step telemetry cannot advance policy input state")

        transport.sample_age_ms = 501
        stale = service.step(transport.snapshot())
        self.assertIsNone(stale["sensor_temperature_c"])
        self.assertEqual(stale["sample_age_ms"], 501)
        self.assertEqual(stale["phase"], "disabled")
        self.assertFalse(control.claims)

    def test_snapshot_failure_invalidates_the_previous_sensor_pair_while_disabled(self):
        service, _clock, transport, control = make_service()
        transport.temperature = 97.6
        fresh = service.step(transport.snapshot())
        self.assertEqual((fresh["sensor_temperature_c"], fresh["sample_age_ms"]),
                         (97.6, 0))
        transport.snapshot_error = True
        failed = service.step()
        self.assertIsNone(failed["sensor_temperature_c"])
        self.assertIsNone(failed["sample_age_ms"])
        self.assertEqual(failed["reason"], "snapshot_unavailable")
        self.assertFalse(control.claims)

    def test_owner_step_refreshes_disabled_sensor_without_building_status(self):
        service, _clock, _transport, _control = make_service()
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

        owner_state_lock = CountedLock()
        service._lock = owner_state_lock
        service.status = lambda: self.fail(
            "the owner loop must not build an unused public status copy")

        result = service.owner_step()

        self.assertIsNone(result)
        self.assertEqual(owner_state_lock.acquires, 1,
                         "disabled steps need only the state update handoff")
        self.assertEqual(service._sensor_temperature_c, 100.0,
                         "disabled owner steps must keep the sensor display fresh")

    def test_public_status_settings_are_mutation_isolated(self):
        service, _clock, _transport, _control = make_service()
        snapshot = service.status()
        snapshot["settings"]["kp"] = 999.0
        snapshot["enabled"] = True

        current = service.status()
        self.assertEqual(current["settings"]["kp"], brew.DEFAULT_SETTINGS["kp"])
        self.assertFalse(current["enabled"])

    def test_slow_claim_runs_outside_state_lock_and_stale_generation_releases_it(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        control.claim_pause = (threading.Event(), threading.Event())
        entered, release = control.claim_pause
        transport.timer_state = "shot"
        signal(service, "gicar", "brew_button", True, 2, 1100000, "rising")
        signal(service, "lcc", "brew_path_pump", True, 3, 1110000)
        signal(service, "lcc", "brew_path_valve", True, 3, 1110000)
        transport.sequence = 2
        errors = []
        worker = threading.Thread(target=lambda: self._capture_thread_error(
            errors, service.step, transport.snapshot()))
        worker.start()
        self.assertTrue(entered.wait(1), "native claim operation was not reached")
        status = service.status()
        self.assertTrue(status["enabled"])
        disabled = service.set_enabled(False)
        self.assertFalse(disabled["enabled"])
        release.set()
        worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertEqual(len(control.claims), 1)
        claim = control.claims[0]
        self.assertTrue(claim.released,
                        "a claim completing after disable must be released")
        self.assertEqual(claim.programs, [],
                         "stale generation must not program after claim returns")
        self.assertFalse(service.status()["active"])

    def test_slow_program_runs_outside_state_lock_and_cannot_survive_disable(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        entered, release = threading.Event(), threading.Event()
        claim.program_pause = (entered, release)
        # Force one output transition so the policy owner reaches the native
        # program call outside the BrewTemperature lock.
        service._acquire()
        try:
            service._input_dirty = True
            service._last_program_value = not service._last_program_value
        finally:
            service._release()
        errors = []
        def owner_step():
            control.owner_thread_id = threading.get_ident()
            self._capture_thread_error(errors, service.step,
                                       transport.snapshot())

        worker = threading.Thread(target=owner_step)
        worker.start()
        self.assertTrue(entered.wait(1), "native program operation was not reached")
        status = service.status()
        self.assertTrue(status["enabled"])
        control.defer_release = True
        disabled = service.set_enabled(False)
        self.assertFalse(disabled["enabled"])
        self.assertEqual(control.deferred_releases, [claim])
        release.set()
        worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(claim.released,
                        "the stale program completion must release its claim")
        self.assertFalse(service.status()["active"])

    def test_stale_program_success_cannot_update_a_reenabled_generation(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        entered, release = threading.Event(), threading.Event()
        claim.program_pause = (entered, release)
        service._acquire()
        try:
            service._input_dirty = True
            service._last_program_value = not service._last_program_value
        finally:
            service._release()
        errors = []

        def owner_step():
            control.owner_thread_id = threading.get_ident()
            self._capture_thread_error(errors, service.step,
                                       transport.snapshot())

        worker = threading.Thread(target=owner_step)
        worker.start()
        self.assertTrue(entered.wait(1), "native program operation was not reached")
        control.defer_release = True
        self.assertFalse(service.set_enabled(False)["enabled"])
        transport.timer_state = "ready"
        enabled = service.set_enabled(True)
        self.assertTrue(enabled["enabled"])
        release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(claim.released,
                        "the successful stale program still releases its claim")
        self.assertTrue(service.status()["enabled"])
        self.assertFalse(service.status()["active"])
        self.assertIsNone(service._last_program_value,
                          "an old generation cannot publish program bookkeeping")
        self.assertIsNone(service._last_renew_tick,
                          "an old generation cannot publish renewal bookkeeping")

    def test_stale_program_error_cannot_block_a_reenabled_generation(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        entered, release = threading.Event(), threading.Event()
        claim.program_pause = (entered, release)
        claim.program_error = RuntimeError("injected stale program failure")
        service._acquire()
        try:
            service._input_dirty = True
            service._last_program_value = not service._last_program_value
        finally:
            service._release()
        errors = []

        def owner_step():
            control.owner_thread_id = threading.get_ident()
            self._capture_thread_error(errors, service.step,
                                       transport.snapshot())

        worker = threading.Thread(target=owner_step)
        worker.start()
        self.assertTrue(entered.wait(1), "native program operation was not reached")
        control.defer_release = True
        self.assertFalse(service.set_enabled(False)["enabled"])
        transport.timer_state = "ready"
        enabled = service.set_enabled(True)
        self.assertTrue(enabled["enabled"])
        release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        status = service.status()
        self.assertTrue(status["enabled"])
        self.assertFalse(status["active"])
        self.assertEqual(status["reason"], "waiting_for_brew_start",
                         "an old-generation failure cannot block the new arm")
        self.assertIsNone(service._last_program_value)
        self.assertIsNone(service._last_renew_tick)
        self.assertEqual(control.deferred_releases, [claim],
                         "the disable-owned claim release remains pending")
        claim.release()
        self.assertTrue(claim.released)

    def test_slow_renew_runs_outside_state_lock_and_cannot_survive_disable(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        clock.advance(200)
        entered, release = threading.Event(), threading.Event()
        claim.renew_pause = (entered, release)
        errors = []
        worker = threading.Thread(target=lambda: self._capture_thread_error(
            errors, service.step, transport.snapshot()))

        worker.start()
        self.assertTrue(entered.wait(1), "native renewal was not reached")
        self.assertTrue(service.status()["active"],
                        "a blocked renewal must leave the state lock available")
        disabled = service.set_enabled(False)
        self.assertFalse(disabled["enabled"])
        transport.timer_state = "ready"
        self.assertTrue(service.set_enabled(True)["enabled"])
        release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(claim.released,
                        "a renewal completing after disable cannot retain its claim")
        status = service.status()
        self.assertTrue(status["enabled"])
        self.assertFalse(status["active"])
        self.assertEqual(status["reason"], "waiting_for_brew_start")
        self.assertIsNone(service._last_renew_tick,
                          "a stale successful renewal cannot update the new generation")
        self.assertIsNone(service._last_successful_renew_tick)

    def test_snapshot_failure_invalidates_pair_and_releases_an_active_claim(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        self.assertTrue(service.status()["active"])
        transport.snapshot_error = True
        failed = service.step()
        self.assertFalse(failed["active"])
        self.assertIsNone(failed["sensor_temperature_c"])
        self.assertIsNone(failed["sample_age_ms"])
        self.assertTrue(claim.released)
        self.assertEqual(failed["reason"], "snapshot_unavailable")

    def test_raw_target_change_releases_active_claim_and_disables_custom_control(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        self.assertTrue(service.status()["active"])

        receipt = service.request_update({"target_temperature_c": 150.0}, 1,
            "raise-legacy-target", "runtime-a")
        self.assertIsNotNone(receipt["config_job_id"])
        service.process_pending()

        status = service.status()
        self.assertEqual(status["settings"]["target_temperature_c"], 150.0,
                         "legacy target persistence remains compatible")
        self.assertFalse(status["enabled"])
        self.assertFalse(status["active"])
        self.assertEqual(status["reason"], "raw_target_out_of_range")
        self.assertTrue(control.claims[0].released)
        with self.assertRaises(brew.BrewTemperatureError) as inhibited:
            service.set_enabled(True)
        self.assertEqual(inhibited.exception.code, "raw_target_out_of_range")

    def test_raw_target_guard_runs_before_a_healthy_claim_renewal(self):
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

            def locked(self):
                return self.lock.locked()

        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        renewals_before = len(claim.renewals)
        service._acquire()
        try:
            service._settings["target_temperature_c"] = 150.0
        finally:
            service._release()
        state_lock = CountedLock()
        service._lock = state_lock
        release_lock_states = []
        release_claim = claim.release

        def release_outside_state_lock():
            release_lock_states.append(state_lock.locked())
            release_claim()

        claim.release = release_outside_state_lock
        status = service.step(transport.snapshot())
        self.assertFalse(status["enabled"])
        self.assertFalse(status["active"])
        self.assertEqual(status["reason"], "raw_target_out_of_range")
        self.assertTrue(claim.released)
        self.assertEqual(release_lock_states, [False],
                         "detached claim release stays outside the state transaction")
        self.assertEqual((state_lock.acquires, state_lock.releases), (2, 2),
                         "target guard and PID step share one transaction; status adds one")
        self.assertEqual(len(claim.renewals), renewals_before,
                         "a healthy step cannot renew beyond the raw-target guard")

    def test_raw_target_guard_cleanup_cannot_override_a_new_generation(self):
        machine_data = FakeMachineData()
        service, clock, transport, control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        old_claim = control.claims[0]
        old_generation = service._enable_generation
        old_gicar, _old_lcc = machine_data.handles[-2:]
        close_entered, close_release = threading.Event(), threading.Event()
        old_gicar.close_entered = close_entered
        old_gicar.close_release = close_release

        service._acquire()
        try:
            service._settings["target_temperature_c"] = 150.0
            service._revision += 1
        finally:
            service._release()

        release_attempted = threading.Event()

        def failed_old_release():
            release_attempted.set()
            raise RuntimeError("simulated detached-claim release failure")

        old_claim.release = failed_old_release
        errors = []

        def guard_step():
            try:
                service.owner_step()
            except Exception as exc:
                errors.append(exc)

        worker = threading.Thread(target=guard_step)
        worker.start()
        self.assertTrue(close_entered.wait(1),
                        "guard must detach before closing old subscriptions")
        self.assertFalse(service._enabled)
        self.assertEqual(service._enable_generation, old_generation)

        service._acquire()
        try:
            service._settings["target_temperature_c"] = 94.0
            service._revision += 1
            new_revision = service._revision
        finally:
            service._release()
        enabled = service.set_enabled(True)
        new_generation = service._enable_generation
        new_gicar, new_lcc = machine_data.handles[-2:]
        self.assertGreater(new_generation, old_generation)
        self.assertEqual(enabled["revision"], new_revision)

        close_release.set()
        worker.join(1)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(release_attempted.is_set())
        self.assertTrue(service._enabled)
        self.assertEqual(service._enable_generation, new_generation)
        self.assertEqual(service._revision, new_revision)
        self.assertEqual(service._reason, enabled["reason"],
                         "stale cleanup cannot publish claim-release state")
        self.assertIs(service._gicar_subscription, new_gicar)
        self.assertIs(service._lcc_subscription, new_lcc)
        self.assertFalse(new_gicar.closed)
        self.assertFalse(new_lcc.closed)
        service.set_enabled(False)

    def test_raw_target_guard_is_rechecked_at_shot_admission(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        service._settings["target_temperature_c"] = 150.0
        service._logical_shot_active = True
        service._phase = "waiting_for_path"
        service._awaiting_start = False
        service._start_rx_us = 1100000
        service._lcc = {"brew_path_pump": True, "brew_path_valve": True}
        service._last_lcc_rx_us = 1110000
        service._lcc_rx_by_signal = {"brew_path_pump": 1110000,
                                     "brew_path_valve": 1110000}
        self.assertFalse(service._try_admit(transport.snapshot(), clock.now_ms()))
        self.assertFalse(control.claims)
        self.assertFalse(service.status()["armed"])
        self.assertEqual(service.status()["reason"], "raw_target_out_of_range")

    def test_rejected_off_during_pending_save_does_not_supersede_accepted_arm(self):
        service, _clock, _transport, _control = make_service()
        queued = service.request_update({"kp": 0.25}, 1, "accepted-arm",
            "runtime-a", enable_after=True)
        generation = service._enable_generation
        with self.assertRaises(brew.BrewTemperatureError) as busy:
            service.request_update({"ki": 0.08}, 1, "rejected-off",
                "runtime-a", enable_after=False)
        self.assertEqual(busy.exception.code, "settings_busy")
        self.assertEqual(service._enable_generation, generation,
                         "a rejected settings update cannot mutate runtime intent")
        service._acquire()
        try:
            rejected_request = service._find_request_locked("rejected-off")
        finally:
            service._release()
        self.assertIsNone(rejected_request)
        service.process_pending()
        status = service.status()
        self.assertTrue(status["enabled"],
                        "the older accepted save+arm remains effective")
        self.assertEqual(service.job(queued["config_job_id"])["state"],
                         "completed")
        self.assertNotIn("enable_superseded",
                         service.job(queued["config_job_id"]))

    def test_older_off_cleanup_cannot_close_newer_enable_subscriptions(self):
        machine_data = FakeMachineData()
        service, _clock, _transport, _control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        old_gicar, old_lcc = machine_data.handles[-2:]
        close_entered = threading.Event()
        close_release = threading.Event()
        old_gicar.close_entered = close_entered
        old_gicar.close_release = close_release
        errors = []
        off = threading.Thread(target=lambda: self._capture_thread_error(
            errors, service.set_enabled, False))
        off.start()
        self.assertTrue(close_entered.wait(2),
                        "OFF must detach subscriptions before unlocked cleanup")

        status = service.set_enabled(True)
        new_gicar, new_lcc = machine_data.handles[-2:]
        close_release.set()
        off.join(2)

        self.assertFalse(off.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(status["enabled"])
        self.assertIs(service._gicar_subscription, new_gicar)
        self.assertIs(service._lcc_subscription, new_lcc)
        self.assertFalse(new_gicar.closed)
        self.assertFalse(new_lcc.closed)
        self.assertTrue(old_gicar.closed)
        self.assertTrue(old_lcc.closed)

    def test_stale_subscription_reset_cannot_replace_newer_readers(self):
        machine_data = FakeMachineData()
        service, _clock, _transport, _control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        service.set_enabled(False)
        subscribe_entered = threading.Event()
        subscribe_release = threading.Event()
        machine_data._subscribe_pause = (subscribe_entered, subscribe_release)
        errors = []
        stale_on = threading.Thread(target=lambda: self._capture_thread_error(
            errors, service.set_enabled, True))
        stale_on.start()
        self.assertTrue(subscribe_entered.wait(2),
                        "older ON must pause while building private handles")
        stale_gicar = machine_data.handles[-1]
        stale_callback = machine_data.subscriptions[-1]["callback"]
        stale_callback([{"kind": "signal", "sequence": 4, "rx_us": 1000000,
                         "signal": "steam_button", "value": True}])
        self.assertEqual(len(service._owner_input_batches), 1)

        service.set_enabled(False)
        self.assertEqual(len(service._owner_input_batches), 1,
                         "disable must leave queue retirement to the owner")
        status = service.set_enabled(True)
        new_gicar, new_lcc = machine_data.handles[-2:]
        self.assertEqual(len(service._owner_input_batches), 1,
                         "re-enable must not mutate the owner queue")
        subscribe_release.set()
        stale_on.join(2)

        self.assertFalse(stale_on.is_alive())
        self.assertEqual(errors, [])
        self.assertTrue(status["enabled"])
        self.assertIs(service._gicar_subscription, new_gicar)
        self.assertIs(service._lcc_subscription, new_lcc)
        self.assertFalse(new_gicar.closed)
        self.assertFalse(new_lcc.closed)
        self.assertTrue(stale_gicar.closed)
        stale_lcc = machine_data.handles[-1]
        self.assertIsNot(stale_lcc, new_lcc)
        self.assertTrue(stale_lcc.closed)
        service.owner_step()
        self.assertEqual(service._owner_input_batches, [])
        self.assertIsNone(service._last_gicar_rx_us,
                          "the owner discards events from a stale generation")

    @staticmethod
    def _capture_thread_error(errors, callback, *args):
        try:
            callback(*args)
        except Exception as exc:
            errors.append(exc)

    def test_out_of_order_native_receive_timestamps_invalidate_the_shot(self):
        service, _clock, transport, control = make_service()
        service.set_enabled(True)
        signal(service, "gicar", "steam_button", False, 1, 1000000)
        signal(service, "gicar", "steam_button", False, 2, 900000)
        self.assertEqual(service.status()["reason"],
                         "out_of_order_native_timestamp")
        status = service.step(transport.snapshot())
        self.assertFalse(control.claims)

    def test_fresh_start_admits_without_legacy_python_feedforward(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        status = self.start_extraction(service, transport)
        self.assertEqual(len(control.claims), 1)
        self.assertEqual(control.claims[0].signals, ("heater_request",))
        self.assertEqual(control.claims[0].lease_ms, 500)
        self.assertTrue(status["active"])
        self.assertEqual(status["feedforward_demand"], 0.0)
        self.assertEqual(status["estimated_flow_ml_s"], 2.0)
        self.assertTrue(control.claims[0].programs)
        programmed = control.claims[0].programs[0][0][0]["values"]
        self.assertEqual(set(programmed), {"heater_request"})

    def test_successful_renewal_gaps_are_reported_without_changing_the_lease(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        status = self.start_extraction(service, transport)
        claim = control.claims[0]
        self.assertTrue(status["active"])
        self.assertIsNone(status["last_successful_renew_gap_ms"])
        self.assertEqual(claim.lease_ms, 500)
        self.assertEqual(claim.renewals, [500])

        clock.advance(200)
        status = service.step(transport.snapshot())

        self.assertTrue(status["active"])
        self.assertEqual(status["last_successful_renew_gap_ms"], 200)
        self.assertEqual(status["max_successful_renew_gap_ms"], 200)
        self.assertEqual(claim.renewals, [500, 500])
        self.assertEqual(claim.lease_ms, 500,
                         "observability must not extend the native fail-safe lease")

    def test_repeated_pending_outputs_coalesce_and_flush_with_two_state_handoffs(self):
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

        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        claim = control.claims[0]
        committed_value = service._last_program_value
        self.assertIsInstance(committed_value, bool)

        owner_state_lock = CountedLock()
        service._lock = owner_state_lock
        program = claim.program
        renew = claim.renew
        native_lock_states = []

        def checked_program(*args, **kwargs):
            native_lock_states.append(owner_state_lock.lock.locked())
            return program(*args, **kwargs)

        def checked_renew(*args, **kwargs):
            native_lock_states.append(owner_state_lock.lock.locked())
            return renew(*args, **kwargs)

        claim.program = checked_program
        claim.renew = checked_renew
        initial_programs = len(claim.programs)
        initial_renewals = len(claim.renewals)

        service._acquire()
        try:
            service._last_renew_tick = None
            service._window_origin_us = 1000000
            service._latest_native_rx_us = 1000000
            for desired in (not committed_value, committed_value,
                            not committed_value, committed_value):
                service._pid_duty = 0.0
                service._feedforward_duty = 1.0 if desired else 0.0
                service._apply_output()
                clock.advance(5)

            self.assertEqual([action["op"]
                              for action in service._pending_control_actions],
                             ["renew"],
                             "returning to the committed output cancels its transition")
            service._feedforward_duty = 1.0 if not committed_value else 0.0
            service._apply_output()
            self.assertEqual([action["op"]
                              for action in service._pending_control_actions],
                             ["renew", "program"])
            self.assertEqual(service._pending_control_actions[-1]["value"],
                             not committed_value,
                             "the final requested held output must be retained")
            self.assertEqual(service._pending_control_actions[0]["tick"], clock.ms,
                             "the retained renewal uses the latest observation tick")
        finally:
            service._release()
        owner_state_lock.acquires = 0
        owner_state_lock.releases = 0

        service._flush_control_actions()

        self.assertEqual(owner_state_lock.acquires, 2,
                         "one detach and one result commit cover the full batch")
        self.assertEqual(owner_state_lock.releases, 2)
        self.assertEqual(native_lock_states, [False, False],
                         "program and renewal native calls remain off-lock")
        self.assertEqual(len(claim.programs), initial_programs + 1)
        self.assertEqual(len(claim.renewals), initial_renewals + 1)
        self.assertEqual(claim.programs[-1][0][0]["values"]["heater_request"],
                         not committed_value)
        self.assertEqual(claim.renewals[-1], 500)
        self.assertEqual(claim.lease_ms, 500)

    def test_action_coalescing_does_not_cross_a_release_barrier(self):
        service, _clock, _transport, _control = make_service()
        claim = FakeClaim("test", ("heater_request",), 500)
        service._acquire()
        try:
            service._queue_control_action_locked({
                "op": "program", "claim": claim, "generation": 4,
                "value": True, "tick": 1})
            service._pending_control_actions.append({
                "op": "release", "claim": claim, "generation": 4})
            service._queue_control_action_locked({
                "op": "program", "claim": claim, "generation": 4,
                "value": False, "tick": 2})
            self.assertEqual([action["op"]
                              for action in service._pending_control_actions],
                             ["program", "release", "program"])
        finally:
            service._release()

    def test_active_reader_batches_queue_for_one_ordered_owner_transaction(self):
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

        machine_data = FakeMachineData()
        service, clock, transport, control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        initial = self.start_extraction(service, transport)
        claim = control.claims[0]
        self.assertTrue(initial["active"])
        gicar_callback, lcc_callback = [
            item["callback"] for item in machine_data.subscriptions]
        self.assertTrue(machine_data.subscriptions[0]["batch_callback"])
        self.assertTrue(machine_data.subscriptions[1]["batch_callback"])

        owner_state_lock = CountedLock()
        service._lock = owner_state_lock
        previous_sensor_rx_us = service._last_sensor_rx_us
        ordered = []
        ingest_one = service._ingest_event_locked

        def record_order(direction, event):
            ordered.append((direction, event["sequence"], event["rx_us"]))
            ingest_one(direction, event)

        service._ingest_event_locked = record_order
        gicar_callback([
            gicar_frame_event(500, 3, 1200000),
            {"kind": "signal", "sequence": 4, "rx_us": 1250000,
             "signal": "brew_button", "value": False},
            gicar_frame_event(550, 5, 1300000),
        ])
        lcc_callback([
            {"kind": "signal", "sequence": 6, "rx_us": 1210000,
             "signal": "brew_path_pump", "value": False},
            {"kind": "signal", "sequence": 7, "rx_us": 1310000,
             "signal": "brew_path_pump", "value": True},
        ])

        self.assertEqual((owner_state_lock.acquires, owner_state_lock.releases),
                         (0, 0),
                         "private subscription callbacks only queue their batches")
        self.assertEqual(len(service._owner_input_batches), 2)
        self.assertEqual(service._last_sensor_rx_us, previous_sensor_rx_us,
                         "queued input is applied only by the owner step")

        clock.ms = 1310
        transport.temperature = 99.0
        transport.sequence = 5
        flush_control_actions = service._flush_control_actions
        service._flush_control_actions = lambda _actions=None: None
        try:
            service.owner_step()
        finally:
            service._flush_control_actions = flush_control_actions
        self.assertEqual((owner_state_lock.acquires, owner_state_lock.releases),
                         (1, 1),
                         "both batches and the PID update share one state handoff")
        self.assertEqual(service._owner_input_batches, [])
        self.assertEqual([(sequence, rx_us) for direction, sequence, rx_us in ordered
                          if direction == "gicar"],
                         [(3, 1200000), (4, 1250000), (5, 1300000)])
        self.assertEqual([(sequence, rx_us) for direction, sequence, rx_us in ordered
                          if direction == "lcc"],
                         [(6, 1210000), (7, 1310000)])
        self.assertEqual(ordered, [
            ("gicar", 3, 1200000), ("gicar", 4, 1250000),
            ("gicar", 5, 1300000), ("lcc", 6, 1210000),
            ("lcc", 7, 1310000)])
        self.assertEqual(service._last_sensor_rx_us, 1300000)
        self.assertEqual(service._last_lcc_rx_us, 1310000)
        self.assertTrue(service._lcc["brew_path_pump"])

        service._flush_control_actions()
        status = service.status()
        self.assertTrue(status["active"])
        self.assertEqual(service._last_control_rx_us, 1300000,
                         "PID must use the final ordered frame in the batch")
        self.assertEqual(status["sensor_temperature_c"], 99.0)
        self.assertNotEqual(status["pid_demand"], initial["pid_demand"])
        self.assertEqual(claim.lease_ms, 500)
        self.assertTrue(all(lease_ms == 500 for lease_ms in claim.renewals))

        old_gicar, old_lcc = machine_data.handles[-2:]
        flush_entered, flush_release = threading.Event(), threading.Event()
        flush_errors = []
        flushing_batches = []
        flush_actions = service._flush_control_actions

        def pause_flush(actions=None):
            flushing_batches.append(actions)
            flush_entered.set()
            if not flush_release.wait(2):
                raise RuntimeError("test release-flush resume timed out")
            flush_actions(actions)

        service._flush_control_actions = pause_flush
        old_gicar_callback = gicar_callback

        def block_twice():
            try:
                gicar_callback([
                    {"kind": "signal", "sequence": 6, "rx_us": 1400000,
                     "signal": "hot_water_button", "value": True},
                    {"kind": "signal", "sequence": 7, "rx_us": 1450000,
                     "signal": "steam_button", "value": True},
                ])
                service.owner_step()
                old_gicar_callback([gicar_frame_event(600, 8, 1400000)])
                service.owner_step()
            except Exception as exc:
                flush_errors.append(exc)

        worker = threading.Thread(target=block_twice)
        worker.start()
        self.assertTrue(flush_entered.wait(1),
                        "batch did not reach its off-lock release flush")
        self.assertEqual([action["op"] for action in flushing_batches[0]],
                         ["release"],
                         "a second block must retain the first detached release")

        disabled = service.set_enabled(False)
        self.assertFalse(disabled["enabled"])
        self.assertTrue(old_gicar.closed)
        self.assertTrue(old_lcc.closed)
        self.assertEqual([action["op"] for action in flushing_batches[0]],
                         ["release"],
                         "disable cannot clear the detached owner release")

        enabled = service.set_enabled(True)
        new_gicar, new_lcc = machine_data.handles[-2:]
        self.assertTrue(enabled["enabled"])
        self.assertFalse(new_gicar.closed)
        self.assertFalse(new_lcc.closed)
        self.assertEqual([action["op"] for action in flushing_batches[0]],
                         ["release"],
                         "re-enable cannot discard the detached owner release")
        flush_release.set()
        worker.join(1)
        service._flush_control_actions = flush_actions
        self.assertFalse(worker.is_alive())
        self.assertEqual(flush_errors, [])
        self.assertTrue(claim.released)
        self.assertFalse(service.status()["active"])
        self.assertEqual(service._owner_input_batches, [])
        self.assertIsNone(service._last_sensor_rx_us,
                          "a closed generation cannot update the re-enabled owner")
        service.set_enabled(False)

    def test_machine_data_without_batch_hook_keeps_individual_callback_path(self):
        class LegacyMachineData(FakeMachineData):
            _subscribe_batch = None

        machine_data = LegacyMachineData()
        service, _clock, _transport, _control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        subscription = machine_data.subscriptions[0]
        self.assertNotIn("batch_callback", subscription)

        subscription["callback"](gicar_frame_event(500, 1, 1000000))

        self.assertEqual(service._last_sensor_rx_us, 1000000)
        self.assertEqual(service._last_gicar_rx_us, 1000000)

    def test_owner_batch_overflow_blocks_current_generation(self):
        machine_data = FakeMachineData()
        service, _clock, _transport, _control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        generation = service._enable_generation
        batches = [({"kind": "signal", "sequence": index + 1,
                     "rx_us": 1000000 + index, "signal": "brew_button",
                     "value": False},)
                   for index in range(brew.OWNER_INPUT_BATCH_CAPACITY + 1)]

        for events in batches:
            service._queue_owner_input_batch("gicar", events, generation)

        self.assertEqual(len(service._owner_input_batches),
                         brew.OWNER_INPUT_BATCH_CAPACITY)
        self.assertEqual(service._owner_input_overflow_generation, generation)
        self.assertIsNone(service._last_gicar_rx_us,
                          "callbacks queue input without applying it")

        service.owner_step()
        status = service.status()

        self.assertEqual(status["reason"], "observation_gap",
                         "overflow must block the generation that lost input")
        self.assertFalse(status["active"])
        self.assertEqual(service._owner_input_batches, [])
        self.assertIsNone(service._owner_input_overflow_generation)

    def test_owner_batch_gap_blocks_and_releases_active_claim(self):
        machine_data = FakeMachineData()
        service, clock, transport, control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.assertTrue(self.start_extraction(service, transport)["active"])
        claim = control.claims[0]
        gicar_callback = machine_data.subscriptions[0]["callback"]

        gicar_callback([{"kind": "gap", "sequence": 99, "lost": 1}])
        self.assertFalse(claim.released,
                         "subscription callbacks only queue the gap")
        service.owner_step()

        self.assertTrue(claim.released,
                        "the owner processes queued gaps and releases the claim")
        self.assertFalse(service.status()["active"])
        service.set_enabled(False)

    def test_public_step_does_not_drain_private_owner_batches(self):
        machine_data = FakeMachineData()
        service, clock, transport, _control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.assertTrue(self.start_extraction(service, transport)["active"])
        previous_rx_us = service._last_sensor_rx_us
        event_rx_us = max(previous_rx_us, service._last_gicar_rx_us) + 50000
        event_sequence = transport.sequence + 1
        gicar_callback = machine_data.subscriptions[0]["callback"]

        gicar_callback([gicar_frame_event(550, event_sequence, event_rx_us)])
        self.assertEqual(service._last_sensor_rx_us, previous_rx_us)
        self.assertEqual(len(service._owner_input_batches), 1)

        service.step(transport.snapshot())
        self.assertEqual(len(service._owner_input_batches), 1,
                         "the public synchronous step does not consume owner input")
        self.assertEqual(service._last_sensor_rx_us, previous_rx_us)

        transport.sequence = event_sequence
        clock.ms = (event_rx_us + 10000) // 1000
        service.owner_step()

        self.assertEqual(service._owner_input_batches, [])
        self.assertEqual(service._last_sensor_rx_us, event_rx_us)
        service.set_enabled(False)

    def test_valid_gicar_frames_refresh_pid_sample_timestamp_and_subscription(self):
        machine_data = FakeMachineData()
        service, clock, transport, control = make_service(
            machine_data=machine_data)
        service.set_enabled(True)
        gicar_subscription = machine_data.subscriptions[0]
        self.assertIn("frame", gicar_subscription["kinds"],
                      "the policy must receive every sensor-bearing Gicar frame")
        self.prime_fresh_inputs(service, transport, clock)
        status = self.start_extraction(service, transport)
        self.assertTrue(status["active"])
        initial_rx_us = service._last_control_rx_us

        clock.advance(100)
        transport.sequence += 1
        valid_sensor_event = gicar_frame_event(
            500, 20, initial_rx_us + 100000)
        self.assertEqual(valid_sensor_event["sensor_adc"], 500)
        service.ingest_event("gicar", valid_sensor_event)
        status = service.step(transport.snapshot())
        self.assertTrue(status["active"],
                        "a fresh sensor sample must not reuse the brew-button timestamp")
        self.assertEqual(service._last_control_rx_us, initial_rx_us + 100000)

        clock.advance(100)
        before_rx_us = service._last_sensor_rx_us
        invalid_adc_event = gicar_frame_event(
            1019, 21, initial_rx_us + 200000)
        self.assertIsNone(invalid_adc_event["sensor_adc"])
        service.ingest_event("gicar", invalid_adc_event)
        signal(service, "gicar", "brew_button", True, 22,
               initial_rx_us + 200000)
        self.assertEqual(service._last_sensor_rx_us, before_rx_us,
                         "an ADC-invalid frame cannot advance the qualified sample clock")

    def test_pump_pause_removes_feedforward_but_keeps_pid_during_logical_shot(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        signal(service, "lcc", "brew_path_pump", False, 7, 1200000)
        transport.sequence = 2
        clock.advance(50)
        status = service.step(transport.snapshot())
        self.assertTrue(status["active"])
        self.assertEqual(status["feedforward_demand"], 0.0)
        self.assertGreater(status["pid_demand"], 0.0)
        self.assertEqual(status["estimated_flow_ml_s"], 0.0)

    def test_normal_stop_releases_claim_immediately(self):
        service, clock, transport, control = make_service()
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.start_extraction(service, transport)
        signal(service, "gicar", "brew_button", False, 8, 1200000, "falling")
        status = service.step(transport.snapshot())
        self.assertTrue(status["active"], "a momentary release only rearms the button")
        signal(service, "gicar", "brew_button", True, 9, 1300000, "rising")
        transport.timer_state = "last-shot"
        status = service.step(transport.snapshot())
        self.assertFalse(status["active"])
        self.assertTrue(control.claims[0].released)
        self.assertEqual(status["reason"], "extraction_stopped")

    def test_enabling_midshot_waits_through_stop_press_and_for_a_new_start(self):
        service, clock, transport, control = make_service()
        transport.timer_state = "shot"
        service.set_enabled(True)
        self.prime_fresh_inputs(service, transport, clock)
        self.assertFalse(service.status()["active"])
        signal(service, "gicar", "brew_button", False, 4, 1100000, "falling")
        signal(service, "gicar", "brew_button", True, 5, 1200000, "rising")
        transport.timer_state = "last-shot"
        self.assertFalse(service.step(transport.snapshot())["active"])
        self.assertFalse(control.claims,
                         "the native stop press cannot rearm a shot already in progress")
        signal(service, "gicar", "brew_button", False, 6, 1300000, "falling")
        transport.timer_state = "ready"
        service.step(transport.snapshot())
        signal(service, "gicar", "brew_button", True, 7, 1400000, "rising")
        transport.timer_state = "shot"
        signal(service, "lcc", "brew_path_pump", True, 8, 1410000)
        signal(service, "lcc", "brew_path_valve", True, 8, 1410000)
        transport.sequence += 1
        status = service.step(transport.snapshot())
        self.assertTrue(status["active"])
        self.assertEqual(len(control.claims), 1)

    def test_steam_hot_water_gap_stale_and_manual_conflict_block_reacquisition(self):
        cases = ("steam", "hot_water", "gap", "stale", "manual")
        for case in cases:
            with self.subTest(case=case):
                service, clock, transport, control = make_service()
                service.set_enabled(True)
                self.prime_fresh_inputs(service, transport, clock)
                if case == "manual":
                    control.manual_heater = True
                status = self.start_extraction(service, transport)
                if case == "manual":
                    self.assertFalse(status["active"])
                    self.assertEqual(status["reason"], "manual_heater_conflict")
                    control.manual_heater = False
                    clock.advance(10)
                    self.assertFalse(service.step(transport.snapshot())["active"])
                    continue
                self.assertTrue(status["active"])
                if case == "steam":
                    signal(service, "gicar", "steam_button", True, 9, 1400000)
                elif case == "hot_water":
                    signal(service, "gicar", "hot_water_button", True, 9, 1400000)
                elif case == "gap":
                    service.ingest_event("gicar", {"kind": "gap", "lost": 1})
                else:
                    clock.advance(501)
                    transport.sample_age_ms = 501
                status = service.step(transport.snapshot())
                self.assertFalse(status["active"])
                self.assertTrue(control.claims[0].released)
                if case == "stale":
                    self.assertIsNone(status["sensor_temperature_c"])
                    self.assertEqual(status["sample_age_ms"], 501)
                self.assertFalse(service.step(transport.snapshot())["active"])

    def test_pid_uses_elapsed_seconds_filtered_derivative_and_total_antiwindup(self):
        service, _clock, _transport, _control = make_service()
        service._phase = "controlling"
        service._brew_button_down = True
        service._pump_on = True
        service._valve_on = True
        service._lcc = {"brew_path_pump": True, "brew_path_valve": True}
        service._sensor_temperature_c = 100.0
        self.assertTrue(service._update_pid(100.0, 1000000))
        self.assertAlmostEqual(service._filtered_derivative, 0.0)
        service._sensor_temperature_c = 99.9
        self.assertTrue(service._update_pid(99.9, 1100000))
        self.assertAlmostEqual(service._filtered_derivative,
                               0.1 / 0.1 * (0.1 / 2.1), places=6)
        self.assertAlmostEqual(service.status()["boiler_target_temperature_c"], 104.0)
        self.assertAlmostEqual(service.status()["b_intervention_reference_c"], 30 / 1.8)

        settings = dict(service._settings)
        settings["kp"] = 5.0
        settings["ki"] = 1.0
        service._settings = settings
        service._reset_pid()
        service._phase = "controlling"
        service._sensor_temperature_c = 70.0
        service._update_pid(70.0, 2000000)
        service._update_pid(70.0, 2100000)
        self.assertEqual(service._integral, 0.0)

    def test_python_fallback_keeps_configured_flow_without_legacy_feedforward(self):
        service, _clock, _transport, _control = make_service()
        service._phase = "controlling"
        service._logical_shot_active = True
        service._lcc = {"brew_path_pump": True, "brew_path_valve": True}
        service._sensor_temperature_c = 94.0
        service._recompute_feedforward()
        self.assertEqual(service.status()["feedforward_demand"], 0.0)
        self.assertEqual(service.status()["estimated_flow_ml_s"],
                         service._settings["flow_ml_s"])

    def test_empty_process_pending_keeps_its_lock_free_fast_path(self):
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

        storage = FakeStorage()
        service, _clock, _transport, _control = make_service(storage=storage)
        lock = CountedLock()
        service._lock = lock
        self.assertFalse(service.process_pending())
        self.assertEqual((lock.acquires, lock.releases), (0, 0))
        self.assertEqual(storage.writes, 0)

    def test_storage_worker_wake_covers_enqueue_before_binary_wait(self):
        storage = FakeStorage()
        service, _clock, _transport, _control = make_service(storage=storage)
        wake = ObservedWake(service.storage_worker_state.event)
        service.storage_worker_state.event = wake
        wait_edge, allow_wait = threading.Event(), threading.Event()
        processed = threading.Event()
        original_process = service.process_pending

        def pause_before_binary_wait():
            wake.before_acquire = None
            wait_edge.set()
            if not allow_wait.wait(1):
                raise RuntimeError("test did not release storage worker wait")

        wake.before_acquire = pause_before_binary_wait

        def track_process_pending():
            result = original_process()
            if result:
                processed.set()
            return result

        service.process_pending = track_process_pending
        errors, stopped = [], threading.Event()

        def run_worker():
            try:
                service._storage_worker()
            except StopWorker:
                stopped.set()
            except BaseException as exc:
                errors.append(exc)
                stopped.set()

        worker = threading.Thread(target=run_worker)
        worker.start()
        try:
            self.assertTrue(wait_edge.wait(1),
                            "worker did not register its empty-state wait")
            self.assertTrue(service.storage_worker_state.waiting)
            receipt = service.request_update(
                {"kp": 0.25}, 1, "storage-worker-wake", "runtime-a")
            duplicate = service.request_update(
                {"kp": 0.25}, 1, "storage-worker-wake", "runtime-a")
            self.assertEqual(receipt["state"], "queued")
            self.assertTrue(duplicate["duplicate"])
            self.assertFalse(wake.locked(),
                             "committed work releases one binary wake token")
            allow_wait.set()
            self.assertTrue(processed.wait(1),
                            "the wake must lead to the real storage operation")
            self.assertTrue(wake.wait_for_calls(2, 1),
                            "worker should park again after completing the job")
            self.assertEqual(storage.writes, 1)
            self.assertEqual(service.job(receipt["config_job_id"])["state"],
                             "completed")
            calls = wake.calls
            threading.Event().wait(0.03)
            self.assertEqual(wake.calls, calls,
                             "an empty worker remains blocked instead of polling")
            self.assertTrue(worker.is_alive())
        finally:
            allow_wait.set()
            wake.stop_worker()
            worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertTrue(stopped.is_set())
        self.assertEqual(errors, [])

    def test_storage_worker_rechecks_job_arriving_after_empty_check(self):
        storage = FakeStorage()
        service, _clock, _transport, _control = make_service(storage=storage)
        wake = ObservedWake(service.storage_worker_state.event)
        service.storage_worker_state.event = wake
        empty_checked, resume_worker = threading.Event(), threading.Event()
        processed = threading.Event()
        original_process = service.process_pending
        first_check = [True]

        def pause_after_empty_check():
            result = original_process()
            if not result and first_check[0]:
                first_check[0] = False
                empty_checked.set()
                if not resume_worker.wait(1):
                    raise RuntimeError("test did not release empty-check gate")
            if result:
                processed.set()
            return result

        service.process_pending = pause_after_empty_check
        errors, stopped = [], threading.Event()

        def run_worker():
            try:
                service._storage_worker()
            except StopWorker:
                stopped.set()
            except BaseException as exc:
                errors.append(exc)
                stopped.set()

        worker = threading.Thread(target=run_worker)
        worker.start()
        try:
            self.assertTrue(empty_checked.wait(1))
            receipt = service.request_update(
                {"kp": 0.25}, 1, "storage-worker-recheck", "runtime-a")
            self.assertEqual(receipt["state"], "queued")
            self.assertFalse(service.storage_worker_state.waiting,
                             "producer lands before waiter registration")
            resume_worker.set()
            self.assertTrue(processed.wait(1),
                            "wait-side locked recheck must see the queued job")
            self.assertTrue(wake.wait_for_calls(1, 1))
            self.assertEqual(storage.writes, 1)
            self.assertTrue(worker.is_alive())
        finally:
            resume_worker.set()
            wake.stop_worker()
            worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertTrue(stopped.is_set())
        self.assertEqual(errors, [])

    def test_storage_worker_processes_job_queued_before_start_and_coalesces_wakes(self):
        storage = FakeStorage()
        service, _clock, _transport, _control = make_service(storage=storage)
        wake = ObservedWake(service.storage_worker_state.event)
        service.storage_worker_state.event = wake
        receipt = service.request_update(
            {"kp": 0.25}, 1, "storage-worker-before-start", "runtime-a")
        self.assertEqual(receipt["state"], "queued")
        self.assertTrue(wake.locked(),
                        "there is no waiter to signal before worker startup")

        processed = threading.Event()
        original_process = service.process_pending

        def track_process_pending():
            result = original_process()
            if result:
                processed.set()
            return result

        service.process_pending = track_process_pending
        errors, stopped = [], threading.Event()

        def run_worker():
            try:
                service._storage_worker()
            except StopWorker:
                stopped.set()
            except BaseException as exc:
                errors.append(exc)
                stopped.set()

        worker = threading.Thread(target=run_worker)
        worker.start()
        try:
            self.assertTrue(processed.wait(1),
                            "the initial pending slot must be processed")
            self.assertTrue(wake.wait_for_calls(1, 1))
            self.assertEqual(storage.writes, 1)

            service._acquire()
            try:
                worker_state = service.preferences.storage_worker_state
                worker_state.mark_wakeup_locked()
                worker_state.mark_wakeup_locked()
                release_token = worker_state.take_release_token_locked()
                duplicate_token = worker_state.take_release_token_locked()
            finally:
                service._release()
            self.assertTrue(release_token)
            self.assertFalse(duplicate_token,
                             "repeated producers coalesce into one wake token")
            worker_state.release_token(release_token)
            self.assertTrue(wake.wait_for_calls(2, 1))
            calls = wake.calls
            threading.Event().wait(0.03)
            self.assertEqual(wake.calls, calls)
        finally:
            wake.stop_worker()
            worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertTrue(stopped.is_set())
        self.assertEqual(errors, [])

    def test_graph_mask_uses_existing_storage_worker_wakeup(self):
        nvs_state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(nvs_state))
        service, _clock, _transport, _control = make_service(storage=storage)
        class Waiter:
            def __init__(self):
                self.set_count = 0

            def set(self):
                self.set_count += 1

        ui_waiter = Waiter()
        service.bind_ui_wakeup(ui_waiter)
        asyncio_wakes = []
        service.bind_asyncio_wake_main_task(lambda: asyncio_wakes.append("main"))
        wake = ObservedWake(service.storage_worker_state.event)
        service.storage_worker_state.event = wake
        receipt = service.submit_graph_mask_update(
            "graph-worker-request", 0, 0, "runtime-a")
        self.assertEqual(receipt["state"], "queued")
        self.assertTrue(wake.locked(), "the graph write uses the existing wake")

        processed, stopped = threading.Event(), threading.Event()
        errors = []
        original_process = service.preferences.process_graph_mask_pending

        def track_graph_write():
            result = original_process()
            if result:
                processed.set()
            return result

        service.preferences.process_graph_mask_pending = track_graph_write

        def run_worker():
            try:
                service._storage_worker()
            except StopWorker:
                stopped.set()
            except BaseException as exc:
                errors.append(exc)
                stopped.set()

        worker = threading.Thread(target=run_worker)
        worker.start()
        try:
            self.assertTrue(processed.wait(1),
                            "the established storage worker commits the graph mask")
            self.assertEqual(nvs_state[brew.GRAPH_MASK_KEY], 0)
            self.assertEqual(service.graph_settings_snapshot()["revision"], 1)
            self.assertTrue(wake.wait_for_calls(1, 1))
            self.assertEqual(ui_waiter.set_count, 1,
                             "graph-mask completion wakes the retained UI owner")
            self.assertEqual(asyncio_wakes, ["main"],
                             "the UI wake is forwarded to the existing asyncio loop")
            self.assertTrue(worker.is_alive(), "the worker returns to its normal wait")
        finally:
            wake.stop_worker()
            worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertTrue(stopped.is_set())
        self.assertEqual(errors, [])

    def test_display_rotation_uses_existing_storage_worker_and_revision_receipts(self):
        nvs_state = {}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(nvs_state))
        service, _clock, transport, _control = make_service(storage=storage)
        rotation_requests = []
        transport.display_rotation_request = lambda value: \
            rotation_requests.append(value) or {"accepted": True, "rotation": value}
        transport.snapshot = lambda: {
            "display_rotation": 1, "display_width": 240,
            "display_height": 320, "display_geometry_generation": 4,
            "display_rotation_pending": False, "display_rotation_error": 0}
        self.assertEqual(service.display_rotation_snapshot()["rotation"], 1)
        self.assertEqual(service.display_rotation_snapshot()["state"], "absent")
        self.assertEqual(service.preferences.display_rotation_status()[
            "display_geometry"], {
                "rotation": 1, "width": 240, "height": 320,
                "generation": 4, "pending": False, "error": 0})
        queued = service.submit_display_rotation_update(
            "display-rotate-1", 0, 0, "runtime-a")
        self.assertEqual(queued["state"], "queued")
        duplicate = service.submit_display_rotation_update(
            "display-rotate-1", 0, 0, "runtime-a")
        self.assertTrue(duplicate["duplicate"])
        with self.assertRaises(brew.BrewTemperatureError) as conflict:
            service.submit_display_rotation_update(
                "display-rotate-1", 2, 0, "runtime-a")
        self.assertEqual(conflict.exception.code,
                         "display_settings_request_id_conflict")
        with self.assertRaises(brew.BrewTemperatureError) as stale:
            service.submit_display_rotation_update(
                "display-rotate-stale", 2, 1, "runtime-a")
        self.assertEqual(stale.exception.code, "stale_display_settings_revision")

        wake = ObservedWake(service.storage_worker_state.event)
        service.storage_worker_state.event = wake
        processed, stopped = threading.Event(), threading.Event()
        original_process = service.preferences.process_display_rotation_pending

        def track_rotation_write():
            result = original_process()
            if result:
                processed.set()
            return result

        service.preferences.process_display_rotation_pending = track_rotation_write

        def run_worker():
            try:
                service._storage_worker()
            except StopWorker:
                stopped.set()

        worker = threading.Thread(target=run_worker)
        worker.start()
        try:
            self.assertTrue(processed.wait(1),
                "the established storage worker persists orientation changes")
            self.assertEqual(nvs_state[brew.DISPLAY_ROTATION_KEY], 0)
            snapshot = service.display_rotation_snapshot()
            self.assertEqual(snapshot["rotation"], 0)
            self.assertEqual(snapshot["revision"], 1)
            self.assertEqual(snapshot["job"]["state"], "completed")
            self.assertEqual(snapshot["apply_state"], "queued")
            self.assertEqual(rotation_requests, [0])
        finally:
            wake.stop_worker()
            worker.join(1)
        self.assertFalse(worker.is_alive())
        self.assertTrue(stopped.is_set())

    def test_display_rotation_unknown_outcome_is_not_replayed(self):
        nvs_state = {"read_unavailable": True}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(nvs_state))
        service, _clock, transport, _control = make_service(storage=storage)
        transport.display_rotation_request = lambda _value: {"accepted": True}
        receipt = service.submit_display_rotation_update(
            "display-unknown", 3, 0, "runtime-a")
        self.assertEqual(receipt["state"], "queued")
        self.assertTrue(service.preferences.process_display_rotation_pending())
        status = service.display_rotation_snapshot()
        self.assertEqual(status["state"], "unknown")
        self.assertEqual(status["job"]["state"], "unknown")
        duplicate = service.submit_display_rotation_update(
            "display-unknown", 3, 0, "runtime-a")
        self.assertTrue(duplicate["duplicate"])
        self.assertEqual(duplicate["state"], "unknown",
                         "retrying an uncertain ID reconciles without rewriting")
        self.assertEqual(service.display_rotation_snapshot()["revision"], 0)

    def test_sound_settings_apply_on_load_and_confirmed_save_without_pid_reset(self):
        transport = FakeTransport()
        transport.set_sound_settings = mock.Mock()
        storage = FakeStorage()
        service, _clock, _transport, _control = make_service(
            storage=storage, transport=transport)
        transport.set_sound_settings.assert_called_once_with(80, False)
        service._native_required = True
        service._native_asset_ready = True
        service._native_command = mock.Mock(side_effect=AssertionError("PID reset"))
        receipt = service.request_update({"sound_volume": 160, "sound_muted": 1},
                                         1, "sound-save", "runtime-a")
        service.process_pending()
        self.assertEqual(service.job(receipt["config_job_id"])["state"], "completed")
        transport.set_sound_settings.assert_called_with(160, True)
        self.assertEqual(storage.writes, 1)
        service._native_command.assert_not_called()
        service._native_required = False
        storage.fail = "known"
        service.set_enabled(True)
        service.request_update({"sound_volume": 200}, 2, "sound-fail", "runtime-a")
        service.process_pending()
        self.assertEqual(transport.set_sound_settings.call_count, 2)
        self.assertTrue(service.status()["enabled"])
        transport.set_sound_settings.reset_mock()
        make_service(storage=storage, transport=transport)
        transport.set_sound_settings.assert_called_once_with(160, True)

    def test_display_sleep_defaults_on_upgrade_and_restores_saved_schedule(self):
        legacy = {key: value for key, value in brew.DEFAULT_SETTINGS.items()
                  if not key.startswith("display_")}
        legacy["kp"] = 0.37
        record = {"version": 6, "revision": 8, "settings": legacy}
        nvs = {brew.SETTINGS_VERSION_KEY: 6,
               brew.SETTINGS_BLOB_KEY: json.dumps(record).encode()}
        storage = brew.NVSConfigStorage(lambda: FakeNVS(nvs))
        transport = FakeTransport()
        transport.set_display_sleep_settings = mock.Mock()
        service, _, _, _ = make_service(storage=storage, transport=transport)
        transport.set_display_sleep_settings.assert_called_once_with(1, 1, 1320, 420)
        service._native_required = True
        service._native_asset_ready = True
        service._native_command = mock.Mock(side_effect=AssertionError("PID reset"))
        with self.assertRaises(brew.BrewTemperatureError):
            service.request_update({"display_sleep_start_minute": 420},
                                   8, "same-times", "runtime-a")
        receipt = service.request_update(
            {"display_sleep_start_minute": 23 * 60, "display_sleep_end_minute": 495},
            8, "display-sleep", "runtime-a")
        service.process_pending()
        self.assertEqual(service.job(receipt["config_job_id"])["state"], "completed")
        transport.set_display_sleep_settings.assert_called_with(1, 1, 1380, 495)
        service._native_command.assert_not_called()
        transport.set_display_sleep_settings.reset_mock()
        restarted, _, _, _ = make_service(storage=storage, transport=transport)
        transport.set_display_sleep_settings.assert_called_once_with(1, 1, 1380, 495)
        self.assertEqual(restarted.status()["settings"]["kp"], 0.37)

    def test_config_revision_idempotency_and_storage_failure(self):
        storage = FakeStorage()
        service, _clock, transport, _control = make_service(storage=storage)
        first = service.request_update({"kp": 0.25}, 1, "change-1", "runtime-a")
        self.assertEqual(first["state"], "queued")
        duplicate = service.request_update({"kp": 0.25}, 1, "change-1", "runtime-a")
        self.assertTrue(duplicate["duplicate"])
        with self.assertRaises(brew.BrewTemperatureError) as conflict:
            service.request_update({"kp": 0.3}, 1, "change-1", "runtime-a")
        self.assertEqual(conflict.exception.code, "request_id_conflict")
        self.assertEqual(storage.writes, 0)
        service.process_pending()
        self.assertEqual(storage.writes, 1)
        self.assertEqual(service.status()["revision"], 2)
        self.assertEqual(service.status()["settings"]["kp"], 0.25)
        self.assertEqual(transport.target_calls, [])

        later = service.request_update({"ki": 0.08}, 2, "change-later", "runtime-a")
        service.process_pending()
        replay = service.request_update({"kp": 0.25}, 1, "change-1", "runtime-a")
        self.assertTrue(replay["duplicate"],
                        "an exact retry remains idempotent after later settings revisions")
        self.assertEqual(replay["config_job_id"], first["config_job_id"])

        storage.fail = "known"
        failed = service.request_update({"kd": 13.0}, 3, "change-2", "runtime-a")
        service.process_pending()
        self.assertEqual(service.job(failed["config_job_id"])["state"], "failed")
        self.assertEqual(service.status()["revision"], 3)
        self.assertFalse(service.status()["activation_inhibited"])
        self.assertEqual(service.status()["settings"]["kd"], 12.0,
                         "a failed persistence attempt preserves the prior live values")
        self.assertTrue(service.set_enabled(True)["enabled"])
        storage.fail = None
        recovered = service.request_update({"kd": 13.0}, 3,
                                           "change-2-retry", "runtime-a")
        service.process_pending()
        self.assertEqual(service.job(recovered["config_job_id"])["state"],
                         "completed")
        self.assertFalse(service.status()["activation_inhibited"])
        self.assertEqual(service.status()["settings"]["kd"], 13.0)
        service.set_enabled(True)
        self.assertTrue(service.status()["enabled"])

    def test_target_mirror_ack_is_distinct_from_durable_settings_ack(self):
        storage = FakeStorage()
        service, _clock, transport, _control = make_service(storage=storage)
        storage.fail = "known"
        failed = service.request_update({"target_temperature_c": 96.0}, 1,
                                        "target-save-fails", "runtime-a")
        service.process_pending()

        failed_job = service.job(failed["config_job_id"])
        self.assertEqual(failed_job["state"], "failed")
        self.assertNotIn("target_job_id", failed_job)
        self.assertEqual(transport.target_calls, [])
        self.assertEqual(transport.target, 94.0)

        storage.fail = None
        saved = service.request_update({"target_temperature_c": 96.0}, 1,
                                       "target-save-succeeds", "runtime-a")
        service.process_pending()

        saved_job = service.job(saved["config_job_id"])
        self.assertEqual(saved_job["state"], "completed")
        self.assertEqual(saved_job["target_job_id"], 1)
        self.assertNotEqual(saved_job["config_job_id"],
                            saved_job["target_job_id"])
        self.assertEqual(transport.target_calls, [96.0])
        self.assertEqual(transport.snapshot()["target_temperature_c"], 96.0)

    def test_runtime_intents_are_generation_ordered_and_duplicate_replay_is_inert(self):
        service, _clock, _transport, _control = make_service()
        off = service.request_update({}, 1, "off-a", "runtime-a",
                                     enable_after=False)
        self.assertFalse(off["enabled"])
        on = service.request_update({}, 1, "on-b", "runtime-a",
                                    enable_after=True)
        self.assertTrue(on["enabled"], "the receipt records the applied enable intent")
        self.assertTrue(service.status()["enabled"])
        on_retry = service.request_update({}, 1, "on-b", "runtime-a",
                                          enable_after=True)
        self.assertTrue(on_retry["duplicate"])
        self.assertTrue(on_retry["enabled"])
        off_retry = service.request_update({}, 1, "off-a", "runtime-a",
                                           enable_after=False)
        self.assertEqual({key: value for key, value in off_retry.items()
                          if key != "duplicate"}, off)
        self.assertTrue(service.status()["enabled"],
                        "an exact retry cannot replay effects over a newer intent")

    def test_new_disable_supersedes_a_queued_enable_after_numeric_save(self):
        service, _clock, _transport, _control = make_service()
        queued = service.request_update({"kp": 0.25}, 1, "queued-on",
                                        "runtime-a", enable_after=True)
        off = service.request_update({}, 1, "explicit-off", "runtime-a",
                                     enable_after=False)
        self.assertFalse(off["enabled"])
        self.assertFalse(service.status()["enabled"])
        service.process_pending()
        self.assertEqual(service.job(queued["config_job_id"])["state"],
                         "completed")
        self.assertFalse(service.status()["enabled"],
                         "the older queued arm must not overtake a newer OFF")
        self.assertEqual(service.status()["settings"]["kp"], 0.25)

    def test_target_api_keeps_zero_to_150_range_but_custom_arm_checks_raw_target(self):
        self.assertEqual(brew.validate_settings({"target_temperature_c": 150.0,
            "e_c": 10.0})["target_temperature_c"], 150.0)
        service, _clock, _transport, _control = make_service()
        receipt = service.update_target_compat(150.0,
            request_id="legacy-top", wait=False)
        self.assertIsNotNone(receipt["config_job_id"])
        service.process_pending()
        self.assertEqual(service.status()["target_temperature_c"], 150.0)
        with self.assertRaises(brew.BrewTemperatureError) as inhibited:
            service.request_update({}, 2, "arm-top", "runtime-a",
                                   enable_after=True)
        self.assertEqual(inhibited.exception.code, "raw_target_out_of_range")

    def test_uncertain_storage_failure_disables_custom_control(self):
        storage = FakeStorage()
        service, _clock, _transport, _control = make_service(storage=storage)
        storage.fail = "uncertain"
        receipt = service.request_update({"target_temperature_c": 95.0},
                                         1, "uncertain-1", "runtime-a")
        service.process_pending()
        self.assertEqual(service.job(receipt["config_job_id"])["state"], "failed")
        self.assertFalse(service.status()["available"])
        with self.assertRaises(brew.BrewTemperatureError):
            service.set_enabled(True)

    def test_revision_checked_disable_is_runtime_only_and_idempotent(self):
        service, _clock, _transport, _control = make_service()
        service.set_enabled(True)
        with self.assertRaises(brew.BrewTemperatureError) as stale:
            service.request_update({}, 0, "stale-disable", "runtime-a",
                                  enable_after=False)
        self.assertEqual(stale.exception.code, "stale_revision")
        self.assertTrue(service.status()["enabled"],
                        "a stale configuration request cannot disable runtime control")

        receipt = service.request_update({}, 1, "toggle-off", "runtime-a",
                                         enable_after=False)
        self.assertEqual(receipt["state"], "completed")
        self.assertFalse(service.status()["enabled"])
        self.assertEqual(service.storage.writes, 0,
                         "runtime enablement does not persist numeric settings")
        with self.assertRaises(brew.BrewTemperatureError) as conflict:
            service.request_update({}, 1, "toggle-off", "runtime-a")
        self.assertEqual(conflict.exception.code, "request_id_conflict")

    def test_control_cannot_arm_against_a_pending_settings_revision(self):
        service, _clock, _transport, _control = make_service()
        pending = service.request_update({"kp": 0.25}, 1,
                                         "pending-settings", "runtime-a")
        with self.assertRaises(brew.BrewTemperatureError) as busy:
            service.request_update({}, 1, "arm-during-write", "runtime-a",
                                   enable_after=True)
        self.assertEqual(busy.exception.code, "settings_busy")
        self.assertFalse(service.status()["enabled"])
        service.process_pending()
        armed = service.request_update({}, 2, "arm-after-write", "runtime-a",
                                       enable_after=True)
        self.assertEqual(armed["state"], "completed")
        self.assertTrue(service.status()["enabled"])
        self.assertEqual(service.job(pending["config_job_id"])["state"],
                         "completed")

    def test_revisioned_updates_require_the_current_runtime_identity(self):
        service, _clock, _transport, _control = make_service()
        with self.assertRaises(brew.BrewTemperatureError) as missing:
            service.request_update({"kp": 0.25}, 1, "missing-runtime")
        self.assertEqual(missing.exception.code, "invalid_runtime")
        with self.assertRaises(brew.BrewTemperatureError) as stale:
            service.request_update({"kp": 0.25}, 1, "stale-runtime", "other")
        self.assertEqual(stale.exception.code, "stale_runtime")

if __name__ == "__main__":
    unittest.main()
