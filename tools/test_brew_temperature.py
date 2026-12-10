import unittest
import threading
import json
from unittest import mock

from firmware import brew_temperature as brew
from firmware.coffee_control_flow_settings import default_target_flow_learning_state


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
        self.target = 94.0
        self.target_calls = []
        self.jobs = {}
        self.clock = None
        self.timer_state = "ready"
        self.monotonic_us = 1000000

    def snapshot(self):
        now_us = self.clock.now_ms() * 1000 if self.clock is not None else \
            self.monotonic_us
        return {"target_temperature_c": self.target,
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


def make_service(storage=None, clock=None, transport=None):
    clock = clock or FakeClock()
    transport = transport or FakeTransport()
    transport.clock = clock
    control = object()
    service = brew.BrewTemperatureService(
        control, transport,
        storage=storage or FakeStorage(), runtime_id="runtime-a",
        clock_ms=clock.now_ms, start_worker=False)
    return service, clock, transport, control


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


    def test_legacy_target_migration_seeds_native_profile_from_saved_setting(self):
        storage = FakeStorage(state="absent", legacy_target=96.5)
        service, _clock, _transport, _control = make_service(storage=storage)
        self.assertEqual(service.status()["target_temperature_c"], 96.5)
        self.assertEqual(service.initial_target_profile(), 96.5)
        self.assertEqual(service.status()["revision"], 1)
        self.assertEqual(storage.writes, 1)
        rebooted, _clock2, _transport2, _control2 = make_service(storage=storage)
        self.assertEqual(rebooted.initial_target_profile(), 96.5)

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

    def test_failed_legacy_migration_does_not_seed_native_target_profile(self):
        storage = FakeStorage(state="absent", legacy_target=96.5)
        storage.fail = "known"
        service, _clock, _transport, _control = make_service(storage=storage)

        self.assertIsNone(service.initial_target_profile())
        self.assertFalse(service.status()["available"])
        self.assertEqual(storage.writes, 1)


    def test_public_status_settings_are_mutation_isolated(self):
        service, _clock, _transport, _control = make_service()
        snapshot = service.status()
        snapshot["settings"]["kp"] = 999.0
        snapshot["enabled"] = True

        current = service.status()
        self.assertEqual(current["settings"]["kp"], brew.DEFAULT_SETTINGS["kp"])
        self.assertFalse(current["enabled"])


    def test_busy_off_rejection_preserves_the_accepted_save_and_arm(self):
        service, _clock, _transport, _control = make_service()
        queued = service.request_update({"kp": 0.25}, 1, "accepted-arm",
            "runtime-a", enable_after=True)
        with self.assertRaises(brew.BrewTemperatureError) as busy:
            service.request_update({"ki": 0.08}, 1, "rejected-off",
                "runtime-a", enable_after=False)
        self.assertEqual(busy.exception.code, "settings_busy")
        service.process_pending()
        status = service.status()
        self.assertTrue(status["enabled"],
                        "the older accepted save+arm remains effective")
        self.assertEqual(service.job(queued["config_job_id"])["state"],
                         "completed")


    def test_storage_worker_wake_covers_enqueue_before_binary_wait(self):
        storage = FakeStorage()
        service, _clock, transport, _control = make_service(storage=storage)
        profile_roles = []
        transport.profile_role = profile_roles.append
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
            self.assertEqual(profile_roles, ["brew_storage"])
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
        storage.fail = None
        recovered = service.request_update({"kd": 13.0}, 3,
                                           "change-2-retry", "runtime-a")
        service.process_pending()
        self.assertEqual(service.job(recovered["config_job_id"])["state"],
                         "completed")
        self.assertFalse(service.status()["activation_inhibited"])
        self.assertEqual(service.status()["settings"]["kd"], 13.0)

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
