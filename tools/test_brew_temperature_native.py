"""Public management and shared-session hold behavior for native brew."""
import sys
from pathlib import Path
import unittest
import struct
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "firmware"))

import brew_temperature
import brew_temperature_worker
import coffee_control


class StopAtWake:
    def acquire(self, *args):
        raise StopIteration()


class Driver:
    def __init__(self):
        self.status = {"loaded": True, "armed": False, "active": False,
            "phase": "disarmed", "reason": "loaded_disarmed",
            "identity": "a" * 64, "algorithm_abi_version": 2,
            "command_id": 0, "command_result": 0, "steps": 0,
            "last_step_us": 30, "max_step_us": 40,
            "last_cycle_us": 9000, "max_cycle_us": 12000,
            "last_bridge_us": 1500, "max_bridge_us": 2400,
            "average_interval_us": 100000, "step_overruns": 0,
            "sensor_temperature_c": 93.5, "sensor_age_ms": 20,
            "pid_demand": 0.2, "feedforward_demand": 0.1,
            "heater_demand": 0.3, "estimated_flow_ml_s": 2.0,
            "steam_override_enabled": False, "brew_override_enabled": False,
            "steam_target_temperature_c": 140.0, "steam_pid_demand": 0.0,
            "preheat_override_enabled": False,
            "preheat_target_temperature_c": 0.0, "preheat_pid_demand": 0.0,
            "update_reserved": False, "management_busy": False,
            "temperature_learning": {
                "loaded": True, "pending": False,
                "reset_pending": False, "reset_epoch": 1,
                "revision": 3, "profile_key": "machine-thermal-v1",
                "error": None, "thermal_model": {
                    "available": True, "heater_gain_c_s": 0.91,
                    "heater_delay_ms": 18000, "fit_reason": "accepted",
                    "fit_sample_count": 90, "fit_support_count": 50,
                    "fit_shot_id": "shot-1", "fit_recipe_id": "espresso",
                    "fit_recipe_revision": 2}},
            "active_thermal_model": {
                "source": "learned", "heater_gain_c_s": 0.91,
                "heater_delay_ms": 18000, "loading": False,
                "horizon_latched": True, "horizon_us": 123456789}}
        self.calls = []
        self.control_open_roles = []
        self.closes = []
        self.revokes = []
        self.revocation_details = []
        self.now_us = 1000000
        self.expire_session = False
        self.renewals = []

    def control_open(self, session_id, runtime, revision, lease_ms,
                     service_session=None):
        self.control_open_roles.append((session_id, service_session))
        return {"session_id": session_id, "generation": 0,
                "run_generation": 1, "lease_ms": lease_ms}

    def control_status(self, session_id):
        return {"session_id": session_id, "active": True,
                "expired": self.expire_session, "now_us": self.now_us,
                "lease_expires_us": self.now_us if self.expire_session else
                    self.now_us + 60000000}

    def control_renew(self, session_id, request_id, lease_ms):
        self.renewals.append(session_id)
        return {"state": "accepted", "request_id": request_id}

    def control_close(self, session_id, request_id):
        self.closes.append(session_id)
        return {"state": "closed", "request_id": request_id}

    def brew_revoke(self, session_id, reason, source):
        self.revokes.append(session_id)
        self.revocation_details.append((session_id, reason, source))

    def brew_status(self):
        return dict(self.status)

    def brew_replace(self, config, timeout, from_sd=False):
        self.calls.append(("replace", config, timeout, from_sd))
        self.status.update(loaded=True, armed=False, active=False,
                           phase="disarmed", reason="loaded_disarmed",
                           command_result=0, algorithm_source="sd" if from_sd else "image")
        return dict(self.status)

    def brew_configure(self, config, timeout, schedule=None):
        self.calls.append(("configure", config, timeout, schedule))
        self.status["command_result"] = 0
        return dict(self.status)

    def brew_steam_configure(self, config, brew_enabled, steam_enabled, timeout):
        self.calls.append(("steam_configure", config, brew_enabled,
                           steam_enabled, timeout))
        self.status.update(command_result=0,
            brew_override_enabled=brew_enabled,
            steam_override_enabled=steam_enabled)
        return dict(self.status)

    def brew_preheat_configure(self, config, preheat_enabled, timeout):
        self.calls.append(("preheat_configure", config, preheat_enabled,
                           timeout))
        self.status.update(command_result=0,
            preheat_override_enabled=preheat_enabled)
        return dict(self.status)

    def brew_arm(self, session_id, owner_id, timeout):
        self.calls.append(("arm", session_id, owner_id, timeout))
        self.status.update(armed=True, active=False, phase="waiting_for_idle",
                           reason="waiting_for_idle", command_result=0)
        return dict(self.status)

    def brew_weight_stop(self, session_id, shot_id, run_generation,
                         lifecycle_epoch, timeout):
        self.calls.append(("weight_stop", session_id, shot_id,
                           run_generation, lifecycle_epoch, timeout))
        self.status.update(engaged=False, command_result=0,
                           reason="weight_stop")
        return dict(self.status)

    def brew_disarm(self, timeout):
        self.calls.append(("disarm", timeout))
        self.status.update(armed=False, active=False, phase="disarmed",
                           reason="disarmed", command_result=0)
        return dict(self.status)

    def brew_unload(self, timeout):
        self.calls.append(("unload", timeout))
        self.status.update(loaded=False, armed=False, active=False,
                           phase="stock", reason="unloaded", command_result=0)
        return dict(self.status)

    def brew_update_begin(self, timeout):
        self.status.update(loaded=False, armed=False, update_reserved=True,
                           command_id=44, update_token=44, command_result=0)
        return dict(self.status)

    def brew_update_end(self, token):
        self.status.update(update_reserved=False, update_token=0,
                           command_result=0)
        return dict(self.status)

    def brew_asset_prepare(self):
        return {"state": "present"}

    def brew_asset_begin(self, *args):
        return True

    def brew_asset_write(self, token, offset, chunk):
        return offset + len(chunk)

    def brew_asset_commit(self, token):
        return True

    def brew_asset_abort(self, token):
        return True


class Transport:
    runtime_id = "runtime-native"
    profile_revision = "profile-native"

    def __init__(self, driver):
        self.driver = driver
        self.steam_target = 140.0
        self.temperature_resets = []

    def _require_driver(self):
        return self.driver

    def snapshot(self):
        return {"target_temperature_c": 94.0,
                "steam_target_temperature_c": self.steam_target}

    def set_target(self, target):
        return {"job_id": 1}

    def set_steam_target_profile(self, target):
        self.steam_target = target
        return {"state": "accepted", "steam_target_temperature_c": target}

    def temperature_learning_reset(self, profile_key=None):
        self.temperature_resets.append(profile_key)
        return 17


class Storage:
    def __init__(self):
        self.record = {"revision": 1,
                       "settings": dict(brew_temperature.DEFAULT_SETTINGS)}
        self.steam_enabled = False
        self.preheat_enabled = False

    def load_record(self):
        return {"state": "valid", "record": dict(self.record)}

    def save_record(self, record):
        self.record = dict(record)
        return {"state": "saved"}

    def read_legacy_target(self):
        return None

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


class NativeBrewFacadeTests(unittest.TestCase):
    def setUp(self):
        self.driver = Driver()
        self.transport = Transport(self.driver)
        self.control = coffee_control.ControlService(
            self.transport, registry=object())
        self.service = brew_temperature.BrewTemperatureService(
            self.control, self.transport, storage=Storage(),
            runtime_id=self.transport.runtime_id, start_worker=False,
            native_required=True)
        self.service._native_asset_ready = True

    def test_custom_errors_keep_portable_message_and_code(self):
        error = brew_temperature.BrewTemperatureError(
            "algorithm_load_failed", "module open failed")
        self.assertEqual(error.code, "algorithm_load_failed")
        self.assertEqual(error.message, "module open failed")
        self.assertEqual(error.args, ("module open failed",))
        self.assertEqual(str(error), "module open failed")

        storage_error = brew_temperature.BrewTemperatureStorageError(
            "storage_uncertain", "save outcome is unknown", True)
        self.assertEqual(storage_error.code, "storage_uncertain")
        self.assertEqual(storage_error.args, ("save outcome is unknown",))
        self.assertTrue(storage_error.uncertain)

    def test_native_status_keeps_specific_python_load_error(self):
        self.driver.status.update(loaded=False, phase="stock",
                                  reason="module_open_failed")
        self.service._native_error = "algorithm_update_failed"
        self.service._native_error_detail = "module preflight rejected the asset"
        status = self.service.status()
        self.assertEqual(status["reason"], "algorithm_update_failed")
        self.assertEqual(status["algorithm_error"], "algorithm_update_failed")
        self.assertEqual(status["algorithm_error_detail"],
                         "module preflight rejected the asset")

    def test_start_arms_path_owner_with_temperature_preference_off(self):
        self.service._available = True
        self.service._enabled = False
        self.service.storage_worker_state.started = True
        with mock.patch.object(self.service, "start_worker", return_value=True):
            self.assertTrue(self.service.start())
        self.assertTrue(any(call[0] == "arm" for call in self.driver.calls))
        self.assertFalse(any(call[0] == "disarm" for call in self.driver.calls))
        self.assertTrue(self.service.status()["armed"])

    def test_thermal_fit_status_and_explicit_reset_owner(self):
        status = self.service.status()["temperature_learning"]
        fit = status["thermal_model"]
        self.assertEqual(fit["fit_reason"], "accepted")
        self.assertEqual(fit["fit_shot_id"], "shot-1")
        self.assertEqual(self.service.status()["active_thermal_model"]["source"],
                         "learned")
        receipt = self.service.reset_learning(
            expected_runtime=self.transport.runtime_id)
        self.assertEqual(receipt, {
            "state": "queued", "job_id": 17, "reset_pending": True})
        self.assertEqual(self.transport.temperature_resets, [None])
        with self.assertRaises(brew_temperature.BrewTemperatureError) as error:
            self.service.reset_learning(expected_runtime="old-runtime")
        self.assertEqual(error.exception.code, "stale_runtime")

    def test_startup_seed_retries_native_task_readiness_with_visible_detail(self):
        driver = Driver()
        driver.status.update(loaded=False, phase="stock",
                             reason="stock_module_not_loaded")
        driver.brew_asset_prepare = lambda: {"state": "present"}
        replace = driver.brew_replace
        attempts = []

        def delayed_replace(config, timeout, from_sd=False):
            attempts.append((config, timeout, from_sd))
            if len(attempts) == 1:
                raise RuntimeError("native brew task is unavailable")
            return replace(config, timeout, from_sd)

        driver.brew_replace = delayed_replace
        transport = Transport(driver)
        control = coffee_control.ControlService(transport, registry=object())
        now_ms = [0]
        service = brew_temperature.BrewTemperatureService(
            control, transport, storage=Storage(), start_worker=False,
            native_required=True, clock_ms=lambda: now_ms[0])

        with mock.patch.object(brew_temperature_worker, "_sleep_ms",
                               side_effect=StopIteration):
            with self.assertRaises(StopIteration):
                service._storage_worker()
        self.assertEqual(len(attempts), 1)
        self.assertFalse(service._native_attempted)
        self.assertTrue(service._native_retryable)
        self.assertFalse(service.storage_worker_state.waiting,
                         "transient native readiness keeps the deadline poll active")
        self.assertEqual(service._native_retry_at_ms, 1000)
        self.assertEqual(service._native_error, "native_brew_command_failed")
        self.assertEqual(service._native_error_detail,
                         "native brew task is unavailable")
        status = service.status()
        self.assertEqual(status["algorithm_error"],
                         "native_brew_command_failed")
        self.assertEqual(status["algorithm_error_detail"],
                         "native brew task is unavailable")

        now_ms[0] = 1000
        service.storage_worker_state.event = StopAtWake()
        with self.assertRaises(StopIteration):
            service._storage_worker()
        self.assertTrue(service.storage_worker_state.waiting,
                        "a loaded module parks the settings worker")
        self.assertEqual(len(attempts), 2)
        self.assertTrue(service._native_asset_ready)
        self.assertTrue(service._native_attempted)
        self.assertFalse(service._native_retryable)
        self.assertIsNone(service._native_error)
        self.assertIsNone(service._native_error_detail)

    def test_startup_seed_does_not_retry_an_uncertain_native_timeout(self):
        driver = Driver()
        driver.status.update(loaded=False, phase="stock",
                             reason="stock_module_not_loaded")
        driver.brew_asset_prepare = lambda: {"state": "present"}
        attempts = []

        def timed_out_replace(_config, _timeout, _from_sd=False,
                              _schedule=None):
            attempts.append(True)
            raise RuntimeError("native brew management timed out")

        driver.brew_replace = timed_out_replace
        transport = Transport(driver)
        control = coffee_control.ControlService(transport, registry=object())
        now_ms = [0]
        service = brew_temperature.BrewTemperatureService(
            control, transport, storage=Storage(), start_worker=False,
            native_required=True, clock_ms=lambda: now_ms[0])

        service.storage_worker_state.event = StopAtWake()
        with self.assertRaises(StopIteration):
            service._storage_worker()
        self.assertEqual(len(attempts), 1)
        self.assertTrue(service._native_attempted)
        self.assertFalse(service._native_retryable)
        self.assertTrue(service.storage_worker_state.waiting,
                        "a terminal startup error parks until a new settings job")
        self.assertEqual(service._native_error_detail,
                         "native brew management timed out")

        now_ms[0] = 60000
        with self.assertRaises(StopIteration):
            service._storage_worker()
        self.assertEqual(len(attempts), 1)
        self.assertTrue(service.storage_worker_state.waiting)

    def test_startup_loads_image_without_inspecting_sd(self):
        driver = Driver()
        driver.brew_asset_prepare = mock.Mock(side_effect=OSError("broken SD card"))
        transport = Transport(driver)
        control = coffee_control.ControlService(transport, registry=object())
        service = brew_temperature.BrewTemperatureService(
            control, transport, storage=Storage(), start_worker=False,
            native_required=True)
        with mock.patch.object(service, "_native_transfer_module") as transfer:
            self.assertTrue(service._ensure_native_algorithm())
        transfer.assert_not_called()
        driver.brew_asset_prepare.assert_not_called()
        self.assertTrue(any(call[0] == "replace" for call in driver.calls))
        self.assertEqual(driver.status["algorithm_source"], "image")

    def test_failed_image_load_is_a_visible_terminal_error(self):
        self.driver.brew_replace = lambda config, timeout, _from_sd=False, \
            _schedule=None: dict(
            self.driver.status, loaded=False, command_result=1,
            phase="stock", reason="module_open_failed")
        self.assertFalse(self.service._ensure_native_algorithm())
        self.assertTrue(self.service._native_attempted)
        self.assertFalse(self.service._native_retryable)
        self.assertEqual(self.service._native_error, "module_open_failed")

    def test_explicit_sd_load_is_temporary_and_normal_reload_selects_image(self):
        custom = self.service.replace_algorithm(source="sd")
        self.assertEqual(custom["algorithm_source"], "sd")
        self.assertFalse(custom["enabled"])
        self.assertFalse(custom["armed"])
        normal = self.service.replace_algorithm()
        self.assertEqual(normal["algorithm_source"], "image")
        self.service.replace_algorithm(source="sd")
        self.assertTrue(self.service._ensure_native_algorithm())
        self.assertEqual(self.driver.status["algorithm_source"], "image")

    def test_module_bytes_are_staged_and_explicitly_loaded_from_sd(self):
        with mock.patch.object(self.service, "_native_transfer_module") as transfer:
            status = self.service.replace_algorithm(b"custom bytes")
        transfer.assert_called_once_with(b"custom bytes", 5000)
        self.assertEqual(status["algorithm_source"], "sd")

    def test_missing_custom_module_does_not_issue_a_replacement(self):
        self.driver.brew_asset_prepare = lambda: {"state": "missing"}
        before = list(self.driver.calls)
        with self.assertRaises(brew_temperature.BrewTemperatureError) as caught:
            self.service.replace_algorithm(source="sd")
        self.assertEqual(caught.exception.code, "algorithm_sd_unavailable")
        self.assertEqual(self.driver.calls, before)

    def test_public_enable_status_and_disarm_use_native_owner(self):
        initial = self.service.status()
        self.assertFalse(initial["enabled"])
        self.assertEqual(initial["sensor_temperature_c"], 93.5)
        status = self.service.arm_algorithm()
        self.assertTrue(status["enabled"])
        self.assertTrue(status["armed"])
        self.assertFalse(status["active"])
        self.assertEqual(status["algorithm_abi_version"], 2)
        self.assertEqual(status["algorithm_identity"], "a" * 64)
        self.assertAlmostEqual(status["heater_demand"], 0.3)
        self.assertEqual(status["native_last_cycle_us"], 9000)
        self.assertEqual(status["native_max_cycle_us"], 12000)
        self.assertEqual(status["native_last_bridge_us"], 1500)
        self.assertEqual(status["native_max_bridge_us"], 2400)
        self.assertIsNotNone(self.control.manual_control._native_brew_hold_snapshot())
        self.assertEqual(self.service.owner_step(), None)
        self.assertEqual(self.service.step()["native_last_step_us"], 30)
        self.assertFalse(any(call[0] == "claim" for call in self.driver.calls))
        status = self.service.disarm_algorithm()
        self.assertFalse(status["enabled"])
        self.assertFalse(status["active"])
        self.assertIsNotNone(self.control.manual_control._native_brew_hold_snapshot())
        self.assertFalse(any(item[0] == "disarm"
                             for item in self.driver.calls))

    def test_saved_settings_configure_loaded_native_module(self):
        receipt = self.service.request_update({"kp": 0.4}, 1, "request-1",
            runtime_id=self.transport.runtime_id)
        self.assertEqual(receipt["state"], "queued")
        self.assertTrue(self.service.process_pending())
        self.assertEqual(self.service.job(receipt["config_job_id"])["state"],
                         "completed")
        self.assertEqual(self.service.current()["kp"], 0.4)
        self.assertEqual([item[0] for item in self.driver.calls],
                         ["configure", "steam_configure",
                          "preheat_configure"])

    def test_abi3_config_contains_only_target_pid_offset_and_flow(self):
        self.service.configure_algorithm()
        configure = next(call for call in self.driver.calls
                         if call[0] == "configure")
        self.assertEqual(len(configure[1]), struct.calcsize("<II6f"))
        abi_config = struct.unpack("<II6f", configure[1])
        self.assertEqual(abi_config[0], 3)
        self.assertEqual(abi_config[1], struct.calcsize("<II6f"))
        for actual, expected in zip(abi_config[2:],
                                    (94.0, 0.2, 0.07, 12.0, 10.0, 2.0)):
            self.assertAlmostEqual(actual, expected, places=6)

        self.driver.brew_asset_prepare = lambda: {"state": "present"}
        self.service.replace_algorithm(source="sd")
        replace = [call for call in self.driver.calls
                   if call[0] == "replace"][-1]
        self.assertEqual(replace[3], True,
                         "the SD selection slot keeps its original position")
        self.assertEqual(len(replace), 4)

    def test_steam_settings_are_raw_and_path_owner_survives_disabled_overrides(self):
        config = brew_temperature.BrewTemperatureService._native_steam_config_bytes(
            self.service.status()["settings"])
        values = struct.unpack("<II6f", config)
        self.assertEqual(values[0], 3)
        self.assertEqual(values[1], struct.calcsize("<II6f"))
        self.assertAlmostEqual(values[2], 140.0)
        self.assertEqual(values[6], 0.0, "steam PID never adds brew E")
        self.assertEqual(values[7], 2.0, "configured pump flow is retained")
        enabled = self.service.set_steam_enabled(True)
        self.assertFalse(enabled["enabled"])
        self.assertTrue(enabled["steam_enabled"])
        self.assertTrue(enabled["armed"])
        self.assertTrue(self.service.storage.steam_enabled)
        disabled = self.service.set_steam_enabled(False)
        self.assertFalse(disabled["steam_enabled"])
        self.assertTrue(disabled["armed"])
        self.assertIsNotNone(self.control.manual_control._native_brew_hold_snapshot())
        self.assertFalse(self.service.storage.steam_enabled)

    def test_preheat_config_uses_pid_gains_without_e_and_persists_enable(self):
        config = brew_temperature.BrewTemperatureService._native_preheat_config_bytes(
            dict(self.service.status()["settings"], preheat_kp=0.31,
                 preheat_ki=0.04, preheat_kd=6.5))
        values = struct.unpack("<II6f", config)
        self.assertEqual(values[:2], (3, struct.calcsize("<II6f")))
        for actual, expected in zip(values[2:],
                                    (0.0, 0.31, 0.04, 6.5, 0.0, 2.0)):
            self.assertAlmostEqual(actual, expected, places=6)

        receipt = self.service.request_update({"preheat_kp": 0.31,
            "preheat_ki": 0.04, "preheat_kd": 6.5}, 1,
            "preheat-settings-1", runtime_id=self.transport.runtime_id,
            preheat_enable_after=True)
        self.assertEqual(receipt["state"], "queued")
        self.service.process_pending()
        job = self.service.job(receipt["config_job_id"])
        self.assertEqual(job["state"], "completed")
        self.assertTrue(self.service.status()["preheat_enabled"])
        self.assertTrue(self.service.status()["preheat_override_configured"])
        self.assertTrue(self.service.storage.preheat_enabled)
        preheat_call = [call for call in self.driver.calls
                        if call[0] == "preheat_configure"][-1]
        for actual, expected in zip(struct.unpack("<II6f",
                preheat_call[1])[2:], (0.0, 0.31, 0.04, 6.5, 0.0, 2.0)):
            self.assertAlmostEqual(actual, expected, places=6)

    def test_explicit_steam_enable_rearms_after_native_session_revocation(self):
        self.service.set_steam_enabled(True)
        arm_count = sum(call[0] == "arm" for call in self.driver.calls)
        self.service.set_steam_enabled(True)
        self.assertEqual(sum(call[0] == "arm" for call in self.driver.calls), arm_count,
                         "an already-running controller keeps its current session")
        # Native revocation stops control without changing the saved preference.
        # This matches the stopped state read after the underheating report.
        self.driver.status.update(armed=False, active=False,
            phase="disarmed", reason="session_revoked")
        stopped = self.service.status()
        self.assertTrue(stopped["steam_enabled"])
        self.assertFalse(stopped["armed"])
        self.assertEqual(sum(call[0] == "arm" for call in self.driver.calls), arm_count,
                         "reading status never resumes a revoked controller")
        resumed = self.service.set_steam_enabled(True)
        self.assertTrue(resumed["armed"])
        self.assertEqual(sum(call[0] == "arm" for call in self.driver.calls), arm_count + 1,
                         "an explicit enable uses actual native state")

    def test_steam_settings_job_mirrors_raw_target_configures_native_and_persists_enable(self):
        receipt = self.service.request_update({"steam_target_c": 141.5,
            "steam_kp": 0.25}, 1, "steam-settings-1",
            runtime_id=self.transport.runtime_id, steam_enable_after=True)
        self.assertEqual(receipt["state"], "queued")
        self.assertTrue(self.service.process_pending())
        job = self.service.job(receipt["config_job_id"])
        self.assertEqual(job["state"], "completed")
        self.assertIsNone(job.get("steam_target_mirror_error"))
        self.assertEqual(self.transport.steam_target, 141.5)
        self.assertEqual(self.service.current()["steam_target_c"], 141.5)
        self.assertTrue(self.service.current()["steam_enabled"])
        self.assertTrue(self.service.storage.steam_enabled)
        steam_configs = [call for call in self.driver.calls
                         if call[0] == "steam_configure"]
        self.assertTrue(steam_configs)
        values = struct.unpack("<II6f", steam_configs[-1][1])
        self.assertAlmostEqual(values[2], 141.5)
        self.assertEqual(values[6], 0.0)

    def test_session_hold_blocks_automatic_close_until_settled(self):
        session = self.control.manual_control._native_brew_session_for_arm(0x42525701)
        self.assertEqual(self.driver.control_open_roles,
                         [(session.session_id, True)])
        self.control.manual_control._close_service_session_if_idle()
        self.assertEqual(self.driver.closes, [])
        self.control.manual_control._prune_local_claims()
        self.assertEqual(self.driver.closes, [])
        self.control.manual_control._native_brew_hold_settle(session.session_id,
                                                             0x42525701)
        self.assertEqual(self.driver.closes, [session.session_id])
        self.assertEqual(self.driver.revokes, [])

    def test_explicit_session_close_revokes_brew_hold(self):
        session = self.control.manual_control._native_brew_session_for_arm(
            0x42525701)
        receipt = session.close(self.control.manual_control._automatic_id())
        self.assertEqual(receipt["state"], "closed")
        self.assertEqual(self.driver.revokes, [session.session_id])
        self.assertEqual(self.driver.revocation_details, [(session.session_id,
            "explicit_close", "coffee_control.ControlSession.close")])
        self.assertEqual(self.driver.closes, [session.session_id])
        self.assertIsNone(self.control.manual_control._native_brew_hold_snapshot())

    def test_failed_session_status_preserves_running_temperature_control(self):
        self.service.set_steam_enabled(True)
        session = self.control.manual_control._service_session
        hold = self.control.manual_control._native_brew_hold_snapshot()
        status_reader = self.driver.control_status
        for observed in (OSError("temporary status read failure"), {},
                         {"active": True, "expired": False, "now_us": None}):
            def read_status(session_id):
                if isinstance(observed, Exception):
                    raise observed
                return observed
            self.driver.control_status = read_status
            with self.assertRaises(coffee_control.ControlError):
                self.control.manual_control._ensure_service_session()
            self.assertIs(self.control.manual_control._service_session, session)
            self.assertEqual(
                self.control.manual_control._native_brew_hold_snapshot(), hold)
            self.assertFalse(session._closed)
            self.assertTrue(self.service.status()["armed"])
            self.assertEqual(self.driver.revokes, [])
            self.assertEqual(self.driver.closes, [])
        self.driver.control_status = status_reader
        self.assertIs(self.control.manual_control._ensure_service_session(), session,
                      "a later successful read reuses the same temperature session")

    def test_expired_session_revokes_hold_before_repair_without_renewal(self):
        old = self.control.manual_control._native_brew_session_for_arm(
            0x42525701)
        self.driver.expire_session = True
        new = self.control.manual_control._ensure_service_session()
        self.assertNotEqual(new.session_id, old.session_id)
        self.assertEqual(self.driver.revokes, [old.session_id])
        self.assertEqual(self.driver.revocation_details, [(old.session_id,
            "session_expired", "coffee_control._ensure_service_session")])
        self.assertEqual(self.driver.renewals, [])
        self.assertEqual(self.driver.closes, [old.session_id])
        self.assertIsNone(self.control.manual_control._native_brew_hold_snapshot())

    def test_busy_native_snapshot_preserves_control_and_revocation_diagnostics(self):
        self.service.set_steam_enabled(True)
        hold = self.control.manual_control._native_brew_hold_snapshot()
        record = {"count": 1, "epoch": 7, "monotonic_us": 1234000,
            "session_id": "previous-session", "reason": "explicit_close",
            "source": "coffee_control.ControlSession.close"}
        self.driver.status["last_revocation"] = record
        self.assertEqual(self.service.status()["last_revocation"], record)
        stop = {"reason": "manual_stop", "monotonic_us": 2345000,
            "requested_monotonic_us": 1234000, "recorder_started": True}
        self.driver.status["last_stop"] = stop
        self.assertEqual(self.service.current()["last_stop"], stop,
            "GET /v1/config's existing current projection exposes the native last-stop record")
        self.driver.status = {"loaded": False, "armed": False,
            "command_id": 0, "reason": "status_snapshot_busy",
            "last_stop": stop}
        status = self.service.status()
        self.assertTrue(status["armed"])
        self.assertTrue(self.service._native_asset_ready)
        self.assertEqual(status["last_revocation"], record)
        self.assertEqual(status["last_stop"], stop,
            "a busy current-status read does not erase the native last-stop record")
        self.assertEqual(self.control.manual_control._native_brew_hold_snapshot(),
                         hold)
        self.assertEqual(self.driver.revokes, [])
        self.assertEqual(self.driver.closes, [])

    def test_timed_out_management_command_settles_hold_after_terminal_ack(self):
        self.control.manual_control._native_brew_session_for_arm(0x42525701)
        self.service._native_pending_command_before_id = 8
        self.driver.status.update(command_id=9, command_result=0,
            armed=False, active=False, update_reserved=False,
            phase="disarmed", reason="loaded_disarmed")
        status = self.service.status()
        self.assertFalse(status["armed"])
        self.assertIsNone(self.control.manual_control._native_brew_hold_snapshot())


if __name__ == "__main__":
    unittest.main()
