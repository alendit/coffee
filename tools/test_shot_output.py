import unittest
import ctypes
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
from unittest.mock import patch

from firmware import shot_output
from firmware.shot_output import OutputStopPolicy
from firmware.native_transport import NativeTransport
from tools.test_brew_native import build_runtime_witness


class Decision(ctypes.Structure):
    _fields_ = [(name, ctypes.c_uint8) for name in (
        "target_valid", "output_valid", "prediction_valid", "threshold_crossed")] + [
        (name, ctypes.c_int32) for name in ("target_cg", "output_cg", "flow_cg_s")] + [
        ("predicted_mcg", ctypes.c_int64), ("correction_mcg", ctypes.c_int64)]


def setUpModule():
    global _native_temp, _calculate, _runtime
    _native_temp = tempfile.TemporaryDirectory(prefix="coffee-stop-port-")
    library = Path(_native_temp.name) / "stop.so"
    build_runtime_witness(library, Path(__file__).parent /
                          "native_transport/test_output_stop_bridge.c", shared=True)
    _runtime = ctypes.CDLL(str(library))
    _calculate = _runtime.coffee_brew_output_stop_calculate
    _calculate.argtypes = [ctypes.c_bool, ctypes.c_float, ctypes.c_bool,
        ctypes.c_int32, ctypes.c_int32, ctypes.c_bool, ctypes.c_int32,
        ctypes.c_uint32, ctypes.c_int32, ctypes.POINTER(Decision)]
    _runtime.coffee_test_stop_sample.argtypes = [ctypes.POINTER(ctypes.c_uint64),
        ctypes.c_char_p, ctypes.c_float, ctypes.c_char_p, ctypes.c_void_p]
    _runtime.coffee_test_stop_stage.argtypes = _runtime.coffee_test_stop_sample.argtypes
    _runtime.coffee_test_stop_admit.argtypes = [ctypes.c_char_p] + [ctypes.c_uint32] * 8


def tearDownModule():
    _native_temp.cleanup()


def native_prediction(candidate, shot, scale, projection):
    result = Decision()
    _calculate(True, candidate["target_cg"] / 100.0, True, shot["delta_cg"],
        shot.get("reported_flow_cg_s") or 0, bool(scale and scale.get("native_sample_valid")),
        candidate["runout_cg"], candidate["delay_ms"],
        candidate.get("learned_correction_cg", 0), ctypes.byref(result))
    return result.predicted_mcg if result.prediction_valid else None


class BleSnapshot(ctypes.Structure):
    _fields_ = [(name, ctypes.c_uint8) for name in (
        "selected", "connected", "ready", "sample_valid", "address_type")] + [
        ("address", ctypes.c_uint8 * 6)] + [(name, ctypes.c_uint32) for name in (
        "sample_generation", "connection_generation", "sample_sequence")] + [
        ("sample_received_us", ctypes.c_uint64)]


class NativeStopDriver:
    """Platform fixture for the real brew loop, not a Python stop policy."""
    def __init__(self, owner=None):
        self.owner = owner
        self.runtime_id = "runtime-a"
        self.shot_id = ""
        self.scale_provider = None
        self.seen_attempts = set()
        self.gap_origin = None
        self.next_projection = None
        _runtime.coffee_test_stop_begin()

    def _feed(self, p=None, stage=False):
        p = self.stop_input_snapshot() if p is None else p
        now = p.get("read_us", 0)
        scale = self.scale_provider() if self.scale_provider else _scale_status(
            now, generation=p.get("scale_generation", 1))
        selected = scale.get("selected_device") or {}
        ble = BleSnapshot()
        ble.selected = bool(selected)
        ble.connected = bool(scale.get("connected"))
        ble.sample_valid = bool(scale.get("sample_valid"))
        ble.address_type = selected.get("address_type", 0)
        address = bytes.fromhex(selected.get("address", "000000000000").replace(":", ""))[::-1]
        ble.address[:] = address
        for name in ("sample_generation", "connection_generation", "sample_sequence", "sample_received_us"):
            setattr(ble, name, scale.get(name) or 0)
        flags = sum(bit for key, bit in (("ready", 1), ("gicar_known", 2),
            ("lcc_known", 4), ("timer_known", 8), ("target_valid", 16),
            ("shot_has_delta", 32), ("shot_scale_eligible", 64),
            ("scale_sample_valid", 128), ("brew_button", 256)) if p.get(key))
        if self.gap_origin is None:
            self.gap_origin = p.get("telemetry_gap_generation", 0)
        v = [int(p.get(key) or 0) if type(p.get(key)) in (int, bool) else 0 for key in (
            "read_us", "shot_start_us", "last_gicar_rx_us", "last_lcc_rx_us",
            "brew_button_rx_us", "brew_rise_rx_us", "scale_received_us",
            "run_generation", "lifecycle_epoch", "telemetry_gap_generation",
            "scale_generation", "scale_sequence", "shot_scale_quality_flags",
            "shot_delta_cg", "shot_reported_flow_cg_s", "timer_state", "shot_phase")]
        v[9] -= self.gap_origin
        # The fixture has already consumed the initiating physical button edge.
        if v[5] <= v[1]:
            v[5] = 0
        values = (ctypes.c_uint64 * 18)(*v, flags)
        write = _runtime.coffee_test_stop_stage if stage else _runtime.coffee_test_stop_sample
        write(values, (p.get("shot_id") or "").encode(),
            p.get("target_output_g") or 0, p.get("scale_address") or b"\0" * 6,
            ctypes.byref(ble))

    def brew_output_stop(self, enabled, shot_id, run, epoch, runout, delay,
                         correction, generation, connection, target, timeout):
        if enabled and shot_id != self.shot_id:
            _runtime.coffee_test_stop_begin()
            self.gap_origin = None
        self._feed()
        result = _runtime.coffee_test_stop_admit(shot_id.encode() if enabled else b"",
            run, epoch, runout, delay, correction, generation, connection, target)
        if enabled:
            self.shot_id = shot_id
            self.identity = (run, epoch)
        return {"command_result": result}

    def brew_status(self):
        self._feed()
        if self.next_projection is not None:
            self._feed(self.next_projection, stage=True)
            self.next_projection = None
        values = (ctypes.c_int64 * 9)()
        _runtime.coffee_test_stop_cycle(values)
        result = dict(zip(("output_stop_state", "output_stop_decision_us",
            "output_stop_output_cg", "output_stop_predicted_mcg", "output_stop_flow_cg_s",
            "output_stop_scale_generation", "output_stop_scale_sequence",
            "output_stop_scale_received_us"), values))
        if values[3] < 0:
            result["output_stop_predicted_mcg"] = None
        result["output_stop_shot_id"] = self.shot_id
        if values[0] in (2, 3) and self.shot_id not in self.seen_attempts:
            self.seen_attempts.add(self.shot_id)
            if self.owner:
                self.owner.native_stop_requests.append((self.shot_id, *self.identity))
        return result


def _scale_status(now_us=1000000, sequence=8, generation=1,
                  address="10:21:32:43:54:65"):
    return {
        "connected": True, "sample_valid": True, "sample_fresh": True,
        "selected_device": {"address": address,
                            "address_type": 1},
        "sample_age_ms": 0, "sample_received_us": now_us - 300,
        "sample_sequence": sequence, "sample_generation": generation,
        "connection_generation": 1, "tare": {"request_id": 0},
    }


def _stop_input_projection(now_us=1000000, phase=0, shot_id="",
                           start_us=0, timer_state="ready", age_ms=0,
                           delta_cg=1200, target_g=40.0, quality_flags=0,
                           gap_generation=2, native_received_us=None,
                           native_sequence=7, native_sample_valid=True,
                           brew_button=False, brew_rise_us=0,
                           reported_flow_cg_s=None,
                           native_address=bytes.fromhex("655443322110"),
                           completed_sequence=0,
                           recipe_identity_hash=0x12345678,
                           recipe_revision=1,
                           cleaning_shot_id=""):
    timer_values = {"warming": 1, "ready": 2, "shot": 3, "last-shot": 4,
                    "cleaning": 5}
    sample_us = now_us - 500 if native_received_us is None else native_received_us
    return {
        "run_generation": 3, "lifecycle_epoch": 5,
        "publication_generation": 9, "telemetry_gap_generation": gap_generation,
        "admission_us": 100000, "read_us": now_us, "ready": True,
        "gicar_known": True, "lcc_known": True, "timer_known": True,
        "steam_mode_known": True, "steam_mode": False,
        "steam_button": False, "steam_button_rx_us": now_us,
        "hot_water_button": False, "hot_water_button_rx_us": now_us,
        "cleaning_shot_id": cleaning_shot_id,
        "timer_state": timer_values[timer_state], "brew_button": brew_button,
        "brew_button_rx_us": now_us - age_ms * 1000,
        "brew_rise_rx_us": brew_rise_us,
        "last_gicar_rx_us": now_us - age_ms * 1000,
        "last_lcc_rx_us": now_us - age_ms * 1000,
        "shot_phase": phase, "shot_id": shot_id,
        "shot_start_us": start_us, "shot_scale_eligible": True,
        "shot_has_delta": delta_cg is not None, "shot_delta_cg": delta_cg,
        "shot_scale_quality_flags": quality_flags,
        "shot_completed_sequence": completed_sequence,
        "shot_recipe_identity_hash": recipe_identity_hash,
        "shot_recipe_revision": recipe_revision,
        "shot_reported_flow_cg_s": reported_flow_cg_s,
        "target_valid": target_g is not None,
        "target_output_g": target_g or 0.0,
        "scale_sample_valid": native_sample_valid,
        "scale_address_type": 1,
        "scale_address": native_address,
        "scale_generation": 1, "scale_sequence": native_sequence,
        "scale_received_us": sample_us,
        "scale_published_us": sample_us + 100,
    }


class Service:
    def __init__(self, target=35.5):
        self.projection = _stop_input_projection(target_g=target)
        self.transport = NativeStopDriver(self)
        self.transport.stop_input_snapshot = lambda: self.projection
        self.published = 0
        self.native_stop_requests = []

    def _publish_output_stop(self):
        self.published += 1

    def native_brew_weight_stop(self, shot_id, run_generation,
                                lifecycle_epoch):
        self.native_stop_requests.append(
            (shot_id, run_generation, lifecycle_epoch))
        return {"command_result": 0}

    @property
    def native_stop_count(self):
        return len(self.native_stop_requests)


def _build_output_stop_policy(service, scale_status_provider,
                              initial_settings=None):
    return OutputStopPolicy(service.transport, scale_status_provider,
        initial_settings,
        publish_snapshot=getattr(service, "_publish_output_stop", None))


class ShotOutputRecipeTargetTests(unittest.TestCase):
    def test_lost_recorder_identity_retains_first_stop_failure_after_idle(self):
        policy = _build_output_stop_policy(Service(), lambda: {})
        policy._candidate = {"shot_id": "lost-shot"}
        policy._inhibit(None, "Machine timer and shot recorder disagree.")
        self.assertTrue(policy.wait_for_idle)
        policy._inhibit("lost-shot", "Fresh machine telemetry is unavailable.")
        policy._set_state("armed", "Armed for the next observed shot.")
        self.assertEqual(policy.snapshot()["last_stop"], {
            "state": "inhibited", "shot_id": "lost-shot",
            "reason": "Machine timer and shot recorder disagree."})
        policy._last_stop_state = "unknown"
        policy._last_stop_reason = "Native stop outcome is unknown."
        policy._inhibit("lost-shot", "Later telemetry changed.")
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "unknown")

    def test_startup_is_enabled_and_waits_for_fresh_idle_before_arming(self):
        service = Service()
        policy = _build_output_stop_policy(service, lambda: {})
        self.assertTrue(policy.snapshot()["enabled"])
        self.assertEqual(policy.snapshot()["state"], "waiting_for_idle")
        service.projection = _stop_input_projection(
            phase=1, shot_id="already-running", start_us=950000,
            timer_state="shot")
        policy._evaluate()
        self.assertTrue(policy.wait_for_idle)
        self.assertIsNone(policy._candidate)
        service.projection = _stop_input_projection(
            timer_state="ready", age_ms=501)
        policy._evaluate()
        self.assertTrue(policy.wait_for_idle)
        service.projection = _stop_input_projection(timer_state="ready")
        policy._evaluate()
        self.assertFalse(policy.wait_for_idle)
        self.assertEqual(policy.snapshot()["state"], "armed")
        policy.configure(False)
        self.assertFalse(policy.snapshot()["enabled"])
        policy.configure(True)
        self.assertEqual(policy.snapshot()["state"], "waiting_for_idle")

    def test_enabling_scalar_stop_before_first_stage_observation_preserves_explicit_yield(self):
        for staged in (True, False):
            with self.subTest(staged=staged):
                service = Service()
                now = 1000000
                policy = _build_output_stop_policy(service, lambda: _scale_status(now))
                policy.configure(False, runout_g=0, delay_ms=0)
                policy.configure(True)
                service.projection = dict(_stop_input_projection(now, 1, "active-shot",
                    900000, "shot", delta_cg=3599, target_g=36.0), profile_yield_requested=staged)
                policy._evaluate()
                if staged:
                    self.assertTrue(policy._candidate["profile_yield"])
                    self.assertEqual(policy.snapshot()["state"], "monitoring")
                else:
                    self.assertIsNone(policy._candidate)
                    self.assertEqual(policy.snapshot()["state"], "waiting_for_idle")
                now += 100000
                service.projection = dict(_stop_input_projection(now, 1, "active-shot",
                    900000, "shot", delta_cg=3600, target_g=36.0), profile_yield_requested=staged)
                policy._evaluate()
                self.assertEqual(service.native_stop_count, int(staged))
                now += 100000
                service.projection = _stop_input_projection(now, timer_state="ready")
                policy._evaluate()
                self.assertIsNone(policy._candidate)
                if not staged:
                    self.assertEqual(policy.snapshot()["state"], "armed")

    def test_declared_stage_yield_remains_latched_across_scalar_stop_preferences(self):
        service = Service()
        now = 1000000
        policy = _build_output_stop_policy(service, lambda: _scale_status(now))
        policy.configure(False, runout_g=0, delay_ms=0)
        service.projection = dict(_stop_input_projection(now, 1, "staged-shot",
            900000, "shot", delta_cg=3599, target_g=36.0), profile_yield_requested=True)
        policy._evaluate()
        self.assertEqual(policy.snapshot()["state"], "monitoring")
        self.assertFalse(policy.snapshot()["enabled"])
        self.assertEqual(policy._candidate["target_cg"], 3600)
        policy.configure(True, runout_g=1)
        policy.configure(False)
        self.assertEqual(policy._candidate["runout_cg"], 0)
        self.assertEqual(service.native_stop_count, 0)
        now += 100000
        service.projection = dict(_stop_input_projection(now, 1, "staged-shot",
            900000, "shot", delta_cg=3600, target_g=36.0), profile_yield_requested=True)
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 1)
        self.assertEqual(policy.snapshot()["state"], "native_stop_requested")

        now += 100000
        service.projection = _stop_input_projection(now, timer_state="ready")
        policy._evaluate()
        self.assertIsNone(policy._candidate)
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "observed_stopped")

    def test_freshness_and_deferred_throttle_deadlines_are_one_shot(self):
        service = _CompositionService()
        now = {"us": 1000000}
        policy = _build_output_stop_policy(
            service, lambda: _scale_status(now["us"]))
        policy._evaluate()
        self.assertIsNotNone(policy._freshness_deadline_ms)

        due_now = shot_output._ticks_ms()
        policy._freshness_deadline_ms = due_now - 1
        next_due = policy.next_deadline_ms()
        self.assertGreaterEqual(shot_output._ticks_diff(next_due, due_now), 0)
        self.assertLessEqual(shot_output._ticks_diff(next_due, due_now), 1)
        now["us"] = 2000000
        service.projection = _stop_input_projection(
            now["us"], timer_state="ready", age_ms=501)
        policy.step()
        self.assertEqual(policy.snapshot()["state"], "waiting_for_fresh_machine")
        self.assertIsNone(policy.next_deadline_ms())

        service.projection = _stop_input_projection(
            now["us"], timer_state="ready", age_ms=0)
        last_tick = shot_output._ticks_ms()
        policy._last_tick_ms = last_tick
        with patch("firmware.shot_output._ticks_ms",
                   return_value=last_tick + 10):
            policy.step()
            self.assertTrue(policy._step_deferred)
            self.assertEqual(policy.next_deadline_ms(),
                             last_tick + shot_output.AUTO_STOP_TICK_MS)
        next_tick = last_tick + shot_output.AUTO_STOP_TICK_MS
        with patch("firmware.shot_output._ticks_ms", return_value=next_tick):
            policy.step()
            self.assertFalse(policy._step_deferred)
            self.assertGreater(policy.next_deadline_ms(), next_tick)

    def test_cleaning_cancels_stop_and_learning_for_the_aborted_shot(self):
        service = Service()
        policy = _build_output_stop_policy(service, lambda: {})
        updates = []
        claims = []
        service.claim = lambda *args, **kwargs: claims.append(args)
        service.transport.stop_learning_completion = lambda sequence: {
            "sequence": sequence, "shot_id": "clean-shot",
        }
        service.transport.stop_learning_update = lambda *args: updates.append(args)
        service.projection = _stop_input_projection(
            phase=0, shot_id="", timer_state="cleaning",
            completed_sequence=1, cleaning_shot_id="clean-shot")
        policy._candidate = {"shot_id": "clean-shot", "attempted": True}
        policy._learning_pending_candidate = {
            "shot_id": "clean-shot", "learning_profile_key": "profile-a"}
        policy._stop_decision = {"shot_id": "clean-shot"}
        policy._last_stop_state = "requested"
        policy._last_stop_shot_id = "clean-shot"

        policy._evaluate()

        self.assertIsNone(policy._candidate)
        self.assertIsNone(policy._learning_pending_candidate)
        self.assertIsNone(policy._stop_decision)
        self.assertEqual(policy.snapshot()["state"], "cleaning")
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "unknown")
        self.assertEqual(updates, [])
        self.assertEqual(claims, [])

    def test_enabled_policy_uses_the_immutable_live_recipe_output(self):
        service = Service(35.5)
        policy = _build_output_stop_policy(service, lambda: {})
        shot = {"shot_id": "shot-a", "start_us": 10,
                "eligible": True, "has_delta": True, "delta_cg": 1200}
        scale = {"identity": ("device", 0), "sample_generation": 1,
                 "connection_generation": 1}
        service.projection = _stop_input_projection(
            phase=1, shot_id="shot-a", start_us=10, target_g=35.5)
        policy._candidate_for(shot, scale, service.projection)
        self.assertEqual(policy._candidate["target_cg"], 3550)
        self.assertEqual(policy.snapshot()["target_g"], 35.5)
        self.assertFalse(hasattr(policy, "target_cg"),
                         "the policy has no second global output threshold")

    def test_unknown_recipe_target_inhibits_without_falling_back_to_36g(self):
        service = Service(None)
        policy = _build_output_stop_policy(service, lambda: {})
        shot = {"shot_id": "shot-b", "start_us": 10,
                "eligible": True, "has_delta": True, "delta_cg": 1200}
        scale = {"identity": ("device", 0), "sample_generation": 1,
                 "connection_generation": 1}
        policy._candidate_for(shot, scale, _stop_input_projection(
            phase=1, shot_id="shot-b", start_us=10, target_g=None))
        self.assertIsNone(policy._candidate)
        self.assertEqual(policy.snapshot()["state"], "inhibited")
        self.assertIsNone(policy.snapshot()["target_g"])

    def test_run_change_preserves_existing_first_failure(self):
        policy = _build_output_stop_policy(Service(), lambda: {})
        policy._observed_run_generation = 3
        policy._observed_lifecycle_epoch = 5
        policy._candidate = {
            "shot_id": "first-failure", "attempted": False,
            "run_generation": 3, "lifecycle_epoch": 5,
        }
        policy._last_stop_state = "inhibited"
        policy._last_stop_shot_id = "first-failure"
        policy._last_stop_reason = "Original decoder gap."

        policy._observe_uart_run({"run_generation": 4,
                                  "lifecycle_epoch": 6})

        self.assertTrue(policy.wait_for_idle)
        self.assertIsNone(policy._candidate)
        self.assertEqual(policy.snapshot()["last_stop"], {
            "state": "inhibited", "shot_id": "first-failure",
            "reason": "Original decoder gap."})


class NativeOutputCompositionTests(unittest.TestCase):
    def test_pinoro_stops_once_after_startup_tare_and_rejected_history(self):
        root = Path(__file__).resolve().parents[1]
        native = root / "firmware" / "native_transport"
        compiler = shutil.which("c++") or shutil.which("clang++") or \
            shutil.which("g++")
        c_compiler = shutil.which("cc") or shutil.which("clang") or \
            shutil.which("gcc")
        self.assertIsNotNone(compiler, "a C++ host compiler is required")
        self.assertIsNotNone(c_compiler, "a C host compiler is required")
        with tempfile.TemporaryDirectory(prefix="coffee-shot-output-") as work:
            work = Path(work)
            scale_object = work / "bookoo_scale.o"
            executable = work / "test-shot-output-composition"
            built_scale = subprocess.run([
                c_compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(native), "-c", str(native / "bookoo_scale.c"),
                "-o", str(scale_object),
            ], cwd=root, text=True, capture_output=True, timeout=120)
            self.assertEqual(built_scale.returncode, 0,
                             built_scale.stdout + built_scale.stderr)
            built = subprocess.run([
                compiler, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(native),
                str(root / "tools" / "native_transport" /
                    "test_shot_output_composition.cpp"),
                str(native / "shot_recorder.cpp"), str(scale_object),
                "-o", str(executable),
            ], cwd=root, text=True, capture_output=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(executable)], cwd=root, text=True,
                                    capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            rows = [json.loads(line) for line in result.stdout.splitlines()]
            self.assertEqual([row["scenario"] for row in rows],
                             ["Pinoro40g", "scale-quality",
                              "scale-change", "scale-gap"])
            captured = rows[0]
            self.assertEqual(captured["phase"], "machine")
            self.assertEqual(captured["shot_id"], "pinoro-captured-40g")
            self.assertTrue(captured["eligible"] and captured["has_delta"])
            self.assertGreaterEqual(captured["delta_cg"], 4000)
            self.assertEqual(captured["flow_cg_s"], 101)
            self.assertEqual(captured["scale_received_us"],
                             captured["start_us"] + 500000)
            self.assertGreater(captured["scale_sequence"], 0)
            self.assertEqual(captured["quality_flags"], 0)
            self.assertGreater(captured["rejected_persistence_samples"], 0)
            self.assertTrue(captured["active"])
            self.assertFalse(captured["blocked"])

            now_us = 10500000
            scale = _scale_status(now_us, sequence=9)
            service = _CompositionService()
            start_us = captured["start_us"]
            policy, current = _policy(
                service, captured, _scale_status(start_us - 1000), start_us - 1000)
            _arm_policy(policy, current)
            current["scale"] = _scale_status(start_us, sequence=6)
            current["projection"] = _stop_input_projection(
                start_us, 1, captured["shot_id"], start_us, "shot",
                delta_cg=None, native_received_us=start_us - 100000, native_sequence=6)
            policy._evaluate()
            self.assertEqual(policy.snapshot()["state"], "monitoring")

            pending_us = start_us + 10000
            current["scale"] = _scale_status(pending_us, sequence=6)
            current["scale"]["tare"]["request_id"] = captured["startup_tare_id"]
            current["projection"] = _stop_input_projection(
                pending_us, 1, captured["shot_id"], start_us, "shot",
                delta_cg=None, native_sample_valid=False)
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 0)

            current["scale"] = _scale_status(now_us, sequence=9)
            current["scale"]["tare"]["request_id"] = captured["startup_tare_id"]
            current["projection"] = _stop_input_projection(
                now_us, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=3999, target_g=40.0,
                quality_flags=captured["quality_flags"],
                native_received_us=10498000, native_sequence=8)
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 0,
                             "39.99 g must stay below the 40 g target")
            current["projection"] = _stop_input_projection(
                now_us + 1000, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=captured["delta_cg"], target_g=40.0,
                quality_flags=captured["quality_flags"],
                native_received_us=captured["scale_received_us"],
                native_sequence=captured["scale_sequence"])
            current["scale"] = _scale_status(
                now_us + 1000, sequence=captured["scale_sequence"])
            current["scale"]["tare"]["request_id"] = captured["startup_tare_id"]
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 1)
            self.assertEqual(policy.snapshot()["state"],
                             "native_stop_requested")
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 1,
                             "a persistent crossing submits one native stop")
            self.assertEqual(policy.snapshot()["state"],
                             "native_stop_requested")
            self.assertEqual(policy.snapshot()["target_g"], 40.0)

            stale_service = _CompositionService()
            stale_policy, stale = _policy(stale_service, captured, scale, now_us)
            _arm_policy(stale_policy, stale)
            stale["projection"] = _stop_input_projection(
                now_us, 1, captured["shot_id"], captured["start_us"],
                "shot", age_ms=501, delta_cg=4000, target_g=40.0,
                quality_flags=captured["quality_flags"])
            stale_policy._evaluate()
            self.assertEqual(stale_service.native_stop_count, 0)
            self.assertEqual(stale_policy.snapshot()["state"], "waiting_for_fresh_machine")
            stale["projection"] = _stop_input_projection(now_us, 1, captured["shot_id"],
                captured["start_us"], "shot", delta_cg=4000, target_g=40.0)
            stale_policy._evaluate()
            stale_policy._evaluate()
            self.assertEqual(stale_service.native_stop_count, 1)

            stale_consumed_service = _CompositionService()
            stale_consumed_policy, stale_consumed = _policy(
                stale_consumed_service, captured, scale, now_us)
            _arm_policy(stale_consumed_policy, stale_consumed)
            stale_consumed["projection"] = _stop_input_projection(
                now_us, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=4000, target_g=40.0,
                quality_flags=captured["quality_flags"],
                native_received_us=now_us - 500001)
            stale_consumed["scale"] = _scale_status(now_us, sequence=11)
            stale_consumed_policy._evaluate()
            self.assertEqual(stale_consumed_service.native_stop_count, 0)
            self.assertEqual(stale_consumed_policy.snapshot()["state"], "armed")

            scale_quality = rows[1]
            self.assertTrue(scale_quality["valid"])
            self.assertEqual(scale_quality["flow_cg_s"], 0)

            scale_change = rows[2]
            self.assertFalse(scale_change["valid"])
            self.assertEqual(scale_change["flow_cg_s"], 0)

            gap = rows[3]
            self.assertNotEqual(gap["quality_flags"], 0)
            gap_service = _CompositionService()
            gap_policy, gap_state = _policy(gap_service, gap, scale, now_us)
            _arm_policy(gap_policy, gap_state)
            gap_state["projection"] = _stop_input_projection(
                now_us, 1, gap["shot_id"], gap["start_us"], "shot",
                delta_cg=4000, target_g=40.0,
                quality_flags=gap["quality_flags"])
            gap_policy._evaluate()
            gap_policy._evaluate()
            self.assertEqual(gap_service.native_stop_count, 1)

            changed_gap_service = _CompositionService()
            changed_gap_policy, changed_gap = _policy(
                changed_gap_service, captured, scale, now_us)
            _arm_policy(changed_gap_policy, changed_gap)
            changed_gap["projection"] = _stop_input_projection(
                now_us, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=3999, target_g=40.0,
                quality_flags=captured["quality_flags"])
            changed_gap_policy._evaluate()
            changed_gap["projection"] = _stop_input_projection(
                now_us + 1000, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=4000, target_g=40.0,
                quality_flags=captured["quality_flags"], gap_generation=3)
            changed_gap_policy._evaluate()
            self.assertEqual(changed_gap_service.native_stop_count, 1)

            pressed_service = _CompositionService()
            pressed_policy, pressed = _policy(
                pressed_service, captured, scale, now_us)
            _arm_policy(pressed_policy, pressed)
            pressed["projection"] = _stop_input_projection(
                now_us, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=3999, target_g=40.0,
                quality_flags=captured["quality_flags"])
            pressed_policy._evaluate()
            pressed["projection"] = _stop_input_projection(
                now_us + 1000, 1, captured["shot_id"], captured["start_us"],
                "shot", delta_cg=4000, target_g=40.0,
                quality_flags=captured["quality_flags"],
                brew_button=True, brew_rise_us=captured["start_us"] + 1)
            pressed_policy._evaluate()
            self.assertEqual(pressed_service.native_stop_count, 0)
            self.assertEqual(pressed_policy.snapshot()["state"], "inhibited")


class ShotPredictionTests(unittest.TestCase):
    def test_recipe_yields_use_the_scales_centigram_resolution(self):
        for grams, target in ((0.001, 1), (40.05, 4005), (500.01, 50001), (2000.0, 200000)):
            service, policy, current, now_us = self._armed_policy(target_g=grams, runout_g=0, delay_ms=0)
            self._shot(current, now_us, target_g=grams, delta_cg=target - 1, flow_cg_s=0)
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 0)
            self._shot(current, now_us + 1000, target_g=grams, delta_cg=target, flow_cg_s=0)
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 1)

    def test_stop_settings_and_observation_use_production_transport(self):
        service, policy, current, now_us = self._armed_policy()
        driver = service.transport
        service.transport = NativeTransport({}, "", "runtime-a", driver)
        self._shot(current, now_us, delta_cg=4000, flow_cg_s=0)
        policy._evaluate()
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "requested")
        self.assertEqual(service.native_stop_count, 1)
        policy.configure(False)
        self.assertEqual(driver.brew_status()["output_stop_state"], 0)

    def test_native_prediction_matches_python_integer_calculation(self):
        # The original Python calculation, with representative cap, signed
        # learning, delay and missing-flow cases. Lifecycle tests use the owner.
        cases = ((4000, 3470, 500, 500, 0, 101),
                 (4000, 3900, 0, 500, 100, 100),
                 (4000, 3850, 200, 0, -100, 100),
                 (100, 70, 1000, 5000, 100, 1000),
                 (4000, 4000, 0, 500, -300, 0),
                 (4000, 3999, 0, 500, -300, 100))
        for target, output, runout, delay, learned, flow in cases:
            result = Decision()
            _calculate(True, target / 100.0, True, output, flow, True,
                runout, delay, learned, ctypes.byref(result))
            predicted = None if flow <= 0 else output * 1000 + min(
                max(0, (runout + learned) * 1000 + flow * delay),
                min(target * 250, 1000000))
            self.assertEqual(result.prediction_valid, predicted is not None)
            if predicted is not None:
                self.assertEqual(result.predicted_mcg, predicted)
            self.assertEqual(bool(result.threshold_crossed), output >= target or
                (predicted is not None and predicted >= target * 1000))

    def _armed_policy(self, target_g=40.0, runout_g=5.0, delay_ms=500,
                      now_us=50000000, address="10:21:32:43:54:65",
                      sequence=7):
        scale = _scale_status(now_us, sequence=sequence, address=address)
        service = _CompositionService()
        policy, current = _policy(service, {}, scale, now_us)
        policy.configure(True, runout_g, delay_ms)
        _arm_policy(policy, current)
        return service, policy, current, now_us

    def _shot(self, current, now_us, *, target_g=40.0, delta_cg=3470,
              flow_cg_s=101, sequence=7, received_us=None,
              address="10:21:32:43:54:65", native_address=None,
              sample_valid=True, start_us=None):
        if start_us is None:
            start_us = now_us - 1000000
        if received_us is None:
            received_us = now_us - 300
        if native_address is None:
            native_address = bytes.fromhex("655443322110")
        current["projection"] = _stop_input_projection(
            now_us, 1, "prediction-shot", start_us, "shot",
            delta_cg=delta_cg, target_g=target_g,
            native_received_us=received_us, native_sequence=sequence,
            native_sample_valid=sample_valid,
            reported_flow_cg_s=flow_cg_s,
            native_address=native_address)
        current["scale"] = _scale_status(now_us, sequence=sequence,
                                         address=address)

    def test_weight_prediction_stops_on_eligible_output_crossing(self):
        service, policy, current, now_us = self._armed_policy()
        self._shot(current, now_us, delta_cg=3400, flow_cg_s=100)
        policy.step()
        self.assertIsNotNone(policy._current_predicted_mcg)
        self.assertEqual(service.native_stop_count, 0)
        self.assertEqual(policy.snapshot()["state"], "monitoring")

        policy._last_tick_ms = None
        self._shot(current, now_us + 100000, delta_cg=4000,
                   flow_cg_s=100, sequence=8)
        policy.step()
        self.assertEqual(service.native_stop_count, 1,
                         "a target crossing submits one native weight stop")
        stop = policy.snapshot()["last_stop"]
        self.assertEqual(stop["state"], "requested")
        self.assertEqual(stop["shot_id"], "prediction-shot")

    def test_captured_first_crossing_uses_same_sample_and_stops_before_40g(self):
        # Captured from /private/tmp/coffee-shot-prediction-scale-trace-extended.json:
        # filtered 34.70 g, raw 34.90 g, 1.01 g/s, seq 2355 at 265610943 us.
        sample = {"filtered_delta_cg": 3470, "raw_weight_cg": 3490,
                  "flow_cg_s": 101, "scale_sequence": 2355,
                  "received_us": 265610943,
                  "address": "02:00:00:00:00:a2"}
        now_us = sample["received_us"] + 300
        service = _CompositionService()
        scale = _scale_status(now_us, sequence=sample["scale_sequence"],
                               address=sample["address"])
        policy, current = _policy(service, {}, scale, now_us)
        policy.configure(True, 5.0, 500)
        _arm_policy(policy, current)
        self._shot(current, now_us, delta_cg=sample["filtered_delta_cg"],
                   flow_cg_s=sample["flow_cg_s"],
                   sequence=sample["scale_sequence"],
                   received_us=sample["received_us"],
                   address=sample["address"],
                   native_address=bytes.fromhex(sample["address"].replace(":", ""))[::-1],
                   start_us=260000000)

        policy._evaluate()

        self.assertEqual(service.native_stop_count, 1)
        snapshot = policy.snapshot()
        self.assertEqual(snapshot["target_g"], 40.0)
        self.assertEqual(snapshot["output_g"], 34.7)
        self.assertAlmostEqual(snapshot["predicted_yield_g"], 40.205)
        self.assertAlmostEqual(snapshot["correction_g"], 5.505)
        decision = snapshot["stop_decision"]
        self.assertEqual(decision["monotonic_us"], now_us)
        self.assertEqual(decision["shot_id"], "prediction-shot")
        self.assertEqual(decision["scale_sequence"], sample["scale_sequence"])
        self.assertEqual(decision["scale_received_us"], sample["received_us"])

    def test_zero_default_runout_still_compensates_for_flow_delay(self):
        now_us = 50000000
        service = _CompositionService()
        policy, current = _policy(service, {}, _scale_status(now_us), now_us)
        self.assertEqual(policy.snapshot()["runout_g"], 0.0)
        _arm_policy(policy, current)
        self._shot(current, now_us, delta_cg=3900, flow_cg_s=200)
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 1)
        self.assertEqual(policy.snapshot()["correction_g"], 1.0)
        self.assertEqual(policy.snapshot()["stop_decision"]["runout_g"], 0.0)

    def test_higher_flow_moves_prediction_earlier_and_invalid_flow_uses_actual_guard(self):
        low_service, low_policy, low, now_us = self._armed_policy()
        self._shot(low, now_us, delta_cg=3400, flow_cg_s=101)
        low_policy._evaluate()
        self.assertEqual(low_service.native_stop_count, 0)
        self.assertAlmostEqual(low_policy.snapshot()["predicted_yield_g"],
                               39.505)

        high_service, high_policy, high, now_us = self._armed_policy()
        self._shot(high, now_us, delta_cg=3400, flow_cg_s=200)
        high_policy._evaluate()
        self.assertEqual(high_service.native_stop_count, 1)
        self.assertAlmostEqual(high_policy.snapshot()["predicted_yield_g"],
                               40.0)

        for flow in (None, 0, -1, 1001, float("nan")):
            service, policy, current, now_us = self._armed_policy()
            self._shot(current, now_us, delta_cg=3470, flow_cg_s=flow)
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 0)
            self.assertIsNone(policy.snapshot()["predicted_yield_g"])
            self._shot(current, now_us + 1000, delta_cg=4000,
                       flow_cg_s=flow, sequence=8,
                       start_us=now_us - 1000000)
            policy._evaluate()
            self.assertEqual(service.native_stop_count, 1,
                             "actual target crossing remains eligible")

    def test_small_target_caps_correction_and_settings_bind_until_next_shot(self):
        service, policy, current, now_us = self._armed_policy(
            target_g=1.0, runout_g=10.0, delay_ms=5000)
        self._shot(current, now_us, target_g=1.0, delta_cg=70,
                   flow_cg_s=1000)
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 0)
        self.assertAlmostEqual(policy.snapshot()["predicted_yield_g"], 0.95)
        self.assertAlmostEqual(policy.snapshot()["correction_g"], 0.25)

        candidate = policy._candidate
        self.assertEqual(candidate["runout_cg"], 1000)
        self.assertEqual(candidate["delay_ms"], 5000)
        policy.configure(True, runout_g=0.0, delay_ms=0)
        self.assertIs(policy._candidate, candidate)
        self.assertEqual((candidate["runout_cg"], candidate["delay_ms"]),
                         (1000, 5000))
        self.assertEqual(policy.snapshot()["runout_g"], 0.0)
        self.assertEqual(policy.snapshot()["delay_ms"], 0)

    def test_bad_sample_provenance_inhibits_and_final_reread_withholds_below_target(self):
        bad_service, bad_policy, bad, now_us = self._armed_policy()
        self._shot(bad, now_us, delta_cg=3470,
                   native_address=bytes.fromhex("000000000000"))
        bad_policy._evaluate()
        self.assertEqual(bad_service.native_stop_count, 0)
        self.assertEqual(bad_policy.snapshot()["state"], "armed")
        self._shot(bad, now_us, delta_cg=4000)
        bad_policy._evaluate()
        bad_policy._evaluate()
        self.assertEqual(bad_service.native_stop_count, 1)

        now_us = 60000000
        service = _CompositionService()
        scale = _scale_status(now_us, sequence=7)
        policy, current = _policy(service, {}, scale, now_us)
        _arm_policy(policy, current)
        self._shot(current, now_us, delta_cg=3940, flow_cg_s=101)
        policy._evaluate()
        self.assertIsNotNone(policy._candidate)

        crossing = _stop_input_projection(
            now_us + 1000, 1, "prediction-shot", now_us - 1000000, "shot",
            delta_cg=3970, native_received_us=now_us + 700,
            native_sequence=8, reported_flow_cg_s=101)
        dropped = _stop_input_projection(
            now_us + 1000, 1, "prediction-shot", now_us - 1000000, "shot",
            delta_cg=3990, native_received_us=now_us + 700,
            native_sequence=8, reported_flow_cg_s=0)
        service.transport.next_projection = dropped
        current["scale"] = _scale_status(now_us + 1000, sequence=8)
        current["projection"] = crossing
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 0,
                         "the stop-boundary reread rechecks scale flow")
        self.assertEqual(policy.snapshot()["state"], "monitoring")
        self.assertIsNone(policy.snapshot()["stop_decision"])

    def test_run_change_preserves_unknown_native_stop_and_blocks_same_shot(self):
        class UnknownOutcome(RuntimeError):
            code = "service_request_failed"

        now_us = 10500000
        scale = _scale_status(now_us, sequence=9)
        service = _CompositionService()
        policy, current = _policy(service, {}, scale, now_us)
        policy.wait_for_idle = False
        current["projection"] = _stop_input_projection(
            now_us, 1, "unknown-shot", 10000000, "shot", delta_cg=3999,
            target_g=40.0)

        native_status = service.transport.brew_status
        def lost_status_receipt():
            result = native_status()
            if result.get("output_stop_state") == 2:
                raise UnknownOutcome("native response was lost")
            return result
        service.transport.brew_status = lost_status_receipt
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 0)
        current["projection"] = _stop_input_projection(
            now_us + 1000, 1, "unknown-shot", 10000000, "shot",
            delta_cg=4000, target_g=40.0, native_received_us=10500000,
            native_sequence=9)
        current["scale"] = _scale_status(now_us + 1000, sequence=10)
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 1)
        self.assertEqual(service.native_stop_requests, [
            ("unknown-shot", 3, 5)])
        self.assertEqual(policy.snapshot()["state"], "monitoring")

        current["projection"] = {
            "ready": False, "run_generation": 4, "lifecycle_epoch": 6,
            "publication_generation": 1, "telemetry_gap_generation": 3,
            "admission_us": 20000000, "read_us": 20000100,
        }
        policy._evaluate()
        self.assertIsNone(policy._candidate)
        self.assertTrue(policy.wait_for_idle)
        self.assertEqual(policy.snapshot()["last_stop"]["state"], "unknown")

        current["projection"] = _stop_input_projection(
            21000000, 1, "unknown-shot", 20500000, "shot",
            delta_cg=4000, target_g=40.0, gap_generation=3)
        policy._evaluate()
        self.assertIsNone(policy._candidate)
        self.assertEqual(service.native_stop_count, 1)

    def test_run_change_during_final_owner_reads_is_lifecycle_inhibit(self):
        def exercise(during_reread):
            now_us = 10500000
            scale = _scale_status(now_us, sequence=9)
            service = _CompositionService()
            policy, current = _policy(service, {}, scale, now_us)
            _arm_policy(policy, current)
            below = _stop_input_projection(
                now_us, 1, "handoff-shot", 10000000, "shot",
                delta_cg=3999, target_g=40.0)
            crossing = _stop_input_projection(
                now_us + 1000, 1, "handoff-shot", 10000000, "shot",
                delta_cg=4000, target_g=40.0,
                native_received_us=now_us + 500, native_sequence=9)
            transition = dict(crossing)
            transition.update({"run_generation": 4, "lifecycle_epoch": 6,
                               "publication_generation": 4,
                               "admission_us": now_us + 400,
                               "read_us": now_us + 1000})
            current["projection"] = below
            scale["sample_received_us"] = now_us - 300
            policy._evaluate()
            self.assertIsNotNone(policy._candidate)

            current["projection"] = crossing if during_reread else transition
            if during_reread:
                service.transport.next_projection = transition
            scale["sample_received_us"] = now_us + 700
            policy._evaluate()
            if during_reread:
                self.assertEqual(service.native_stop_requests, [])
                current["projection"] = transition
                policy._evaluate()
            self.assertIsNone(policy._candidate)
            self.assertEqual(policy.snapshot()["last_stop"]["state"],
                             "inhibited")
            self.assertEqual(service.native_stop_requests, [])

            current["projection"] = transition
            policy._evaluate()
            self.assertIsNone(policy._candidate)
            self.assertTrue(policy.wait_for_idle)
            self.assertEqual(service.native_stop_requests, [])

        exercise(during_reread=False)
        exercise(during_reread=True)


class _CompositionService:
    def __init__(self):
        self.projection = _stop_input_projection()
        self.transport = NativeStopDriver(self)
        self.transport.stop_input_snapshot = lambda: self.projection
        self._manual_clients = {}
        self._owners = {}
        self.native_stop_requests = []
        self.publications = 0

    def _publish_output_stop(self):
        self.publications += 1

    def _acquire_control_api(self):
        pass

    def _release_control_api(self):
        pass

    def _manual_expire(self):
        pass

    def _prune_local_claims(self):
        pass

    def native_brew_weight_stop(self, shot_id, run_generation,
                                lifecycle_epoch):
        self.native_stop_requests.append(
            (shot_id, run_generation, lifecycle_epoch))
        return {"command_result": 0}

    @property
    def native_stop_count(self):
        return len(self.native_stop_requests)

    def _close_service_session_if_idle(self):
        pass


def _policy(service, summary, scale, now_us):
    current = {"projection": _stop_input_projection(
        now_us, timer_state="ready"), "scale": scale}
    service.transport.stop_input_snapshot = lambda: current["projection"]
    service.transport.scale_provider = lambda: current["scale"]
    policy = _build_output_stop_policy(service, lambda: current["scale"])
    return policy, current


def _arm_policy(policy, current):
    policy._evaluate()
    assert not policy.wait_for_idle
    assert policy.snapshot()["state"] == "armed"


class FakeStopLearningTransport(NativeStopDriver):
    def __init__(self, projection):
        super().__init__()
        self.runtime_id = "runtime-a"
        self.projection = projection
        self.storage = {"loaded": True, "pending": False,
                        "available": False, "revision": 0,
                        "correction_cg": 0, "profile_key": None,
                        "last_trained_shot_id": None, "error": None}
        self.completed = None
        self.updates = []
        self.resets = []
        self.fail_reset_enqueue = False
        self.defer_reset = False

    def stop_input_snapshot(self):
        return self.projection

    def stop_learning_status(self):
        return dict(self.storage)

    def stop_learning_update(self, profile_key, shot_id, target_cg,
                             final_yield_cg):
        self.updates.append((profile_key, shot_id, target_cg, final_yield_cg))
        self.storage["pending"] = True
        return 901

    def stop_learning_reset(self, profile_key=None):
        self.resets.append(profile_key)
        if self.fail_reset_enqueue:
            raise RuntimeError("injected reset queue failure")
        if self.defer_reset:
            self.storage["pending"] = True
            return 902
        self.storage.update({"available": True,
                             "profile_key": profile_key or "",
                             "correction_cg": 0, "pending": False,
                             "error": None})
        return 902

    def finish_reset(self, error=None, profile_key=None):
        self.storage["pending"] = False
        self.storage["error"] = error
        if error is None:
            self.storage.update({"available": True,
                                 "profile_key": profile_key or "",
                                 "correction_cg": 0})

    def stop_learning_completion(self, sequence):
        if self.completed is None or self.completed.get("sequence") != sequence:
            return None
        return dict(self.completed)

class StopLearningTests(unittest.TestCase):
    def _policy_with_candidate(self, shot_id, delta_cg=3900, sequence=7,
                                status=None, runout_cg=0):
        now_us = 100000000
        projection = _stop_input_projection(
            now_us, 1, shot_id, now_us - 1000000, "shot",
            delta_cg=delta_cg, target_g=40.0, native_sequence=sequence,
            native_received_us=now_us - 300, reported_flow_cg_s=100)
        scale_status = _scale_status(now_us, sequence=sequence)
        transport = FakeStopLearningTransport(projection)
        if status is not None:
            transport.storage.update(status)
        service = _CompositionService()
        service.transport = transport
        transport.owner = service
        transport.scale_provider = lambda: scale_status
        policy = _build_output_stop_policy(service, lambda: scale_status)
        policy.runout_cg = runout_cg
        policy.delay_ms = 0
        _machine, data, projection, scale = policy._read_stop_inputs()
        shot = policy._shot_values(data)
        policy._candidate_for(shot, scale, projection)
        return service, transport, policy, shot, scale, projection

    def _observe_successful_stop(self, policy, shot, scale, projection):
        candidate = policy._candidate
        predicted = native_prediction(candidate, shot, scale, projection)
        correction = predicted - shot["delta_cg"] * 1000
        policy._record_stop_decision(100000000, candidate, shot, projection,
                                     predicted, correction)
        candidate["attempted"] = True
        policy._last_stop_state = "observed_stopped"
        policy._capture_learning_candidate(candidate)
        return candidate

    @staticmethod
    def _completion(sequence, shot_id, **overrides):
        result = {
            "sequence": sequence, "shot_id": shot_id,
            "recipe_identity_hash": 0x12345678, "recipe_revision": 1,
            "terminal_status": 2, "scale_tail_reason": 3,
            "has_final_yield": True, "final_yield_cg": 4100,
            "quality_flags": 0, "scale_quality_flags": 0,
            "scale_generation": 1, "scale_address_type": 1,
            "scale_address": bytes.fromhex("655443322110"),
            "machine_end_us": 110000000, "tail_end_us": 112500000,
        }
        result.update(overrides)
        return result

    def test_learning_correction_is_frozen_per_shot_and_moves_next_prediction(self):
        service, _transport, policy, shot, scale, projection = \
            self._policy_with_candidate("shot-zero")
        candidate = policy._candidate
        baseline = native_prediction(candidate, shot, scale, projection)
        self.assertEqual(candidate["learned_correction_cg"], 0)
        profile_key = candidate["learning_profile_key"]
        policy.wait_for_idle = False
        policy._state = "monitoring"
        policy._evaluate()
        self.assertEqual(service.native_stop_count, 0)

        next_status = {"available": True, "profile_key": profile_key,
                       "correction_cg": 100, "last_trained_shot_id": "prior"}
        service2, _transport2, policy2, shot2, scale2, projection2 = \
            self._policy_with_candidate("shot-one", status=next_status)
        next_candidate = policy2._candidate
        predicted = native_prediction(next_candidate, shot2, scale2, projection2)
        self.assertEqual(next_candidate["learned_correction_cg"], 100)
        self.assertEqual(predicted - baseline, 100000)
        self.assertEqual(next_candidate["learned_correction_cg"], 100,
                         "a correction snapshot remains fixed for its shot")
        policy2.wait_for_idle = False
        policy2._state = "monitoring"
        policy2._evaluate()
        self.assertEqual(service2.native_stop_count, 1)

        undershoot_profile = OutputStopPolicy._learning_profile_key(
            0x12345678, 1, 4000, 200, 0,
            {"identity": ("102132435465", 1)})
        undershoot_status = {"available": True,
                             "profile_key": undershoot_profile,
                             "correction_cg": -100,
                             "last_trained_shot_id": "prior-under"}
        service3, _transport3, policy3, shot3, scale3, projection3 = \
            self._policy_with_candidate("shot-under", delta_cg=3850,
                status=undershoot_status, runout_cg=200)
        candidate3 = policy3._candidate
        undershoot_prediction = native_prediction(
            candidate3, shot3, scale3, projection3)
        under_baseline = shot3["delta_cg"] * 1000 + 200 * 1000
        self.assertEqual(under_baseline - undershoot_prediction, 100000)
        policy3.wait_for_idle = False
        policy3._state = "monitoring"
        policy3._evaluate()
        self.assertEqual(service3.native_stop_count, 0)

        hard_guard_status = {"available": True,
                             "profile_key": profile_key,
                             "correction_cg": -300,
                             "last_trained_shot_id": "prior-guard"}
        service4, _transport4, policy4, _shot4, _scale4, projection4 = \
            self._policy_with_candidate("shot-hard-guard", delta_cg=4000,
                                        status=hard_guard_status)
        projection4["shot_reported_flow_cg_s"] = None
        policy4.wait_for_idle = False
        policy4._state = "monitoring"
        policy4._evaluate()
        self.assertEqual(service4.native_stop_count, 1,
                         "actual target weight guard survives negative correction")

    def test_only_observed_auto_stop_with_stable_quality_yield_updates_once(self):
        _service, transport, policy, shot, scale, projection = \
            self._policy_with_candidate("auto-shot")
        candidate = self._observe_successful_stop(policy, shot, scale, projection)
        transport.completed = self._completion(1, candidate["shot_id"])
        projection["shot_completed_sequence"] = 1
        policy._process_learning_completion(projection, scale, True)
        self.assertEqual(transport.updates, [(
            candidate["learning_profile_key"], "auto-shot", 4000, 4100)])
        policy._capture_learning_candidate(candidate)
        self.assertEqual(candidate["learned_correction_cg"], 0,
                         "the current shot keeps its admitted correction")
        policy._process_learning_completion(projection, scale, True)
        self.assertEqual(len(transport.updates), 1)

    def test_manual_invalid_tail_quality_and_scale_epoch_do_not_train(self):
        scenarios = (
            ("manual", {}),
            ("timeout", {"scale_tail_reason": 4, "has_final_yield": False}),
            ("new-brew", {"scale_tail_reason": 5, "has_final_yield": False}),
            ("tare", {"scale_quality_flags": 1}),
            ("cup-removal", {"scale_quality_flags": 2,
                              "has_final_yield": False}),
            ("telemetry", {"quality_flags": 4}),
            ("scale-epoch", {"scale_generation": 2}),
            ("connection-epoch", {}),
            ("runtime-epoch", {}),
        )
        for name, overrides in scenarios:
            _service, transport, policy, shot, scale, projection = \
                self._policy_with_candidate("reject-" + name)
            candidate = policy._candidate
            if name == "manual":
                candidate["attempted"] = False
                policy._last_stop_state = "none"
            else:
                candidate = self._observe_successful_stop(
                    policy, shot, scale, projection)
            if name == "connection-epoch":
                scale["connection_generation"] += 1
            if name == "runtime-epoch":
                projection["lifecycle_epoch"] += 1
            transport.completed = self._completion(
                1, candidate["shot_id"], **overrides)
            projection["shot_completed_sequence"] = 1
            policy._process_learning_completion(projection, scale, True)
            self.assertEqual(transport.updates, [], name)

    def test_config_reset_uses_existing_learning_state_api(self):
        _service, transport, policy, _shot, _scale, _projection = \
            self._policy_with_candidate("reset-shot")
        self.assertTrue(policy.reset_learning())
        self.assertEqual(transport.resets, [None])

    def test_reset_during_candidate_preserves_frozen_prediction_and_rejects_training(self):
        profile_key = "v1|0000000012345678|1|4000|0|0|102132435465|1"
        status = {"loaded": True, "available": True, "pending": False,
                  "profile_key": profile_key, "correction_cg": 100,
                  "last_trained_shot_id": "prior-shot"}
        _service, transport, policy, shot, scale, projection = \
            self._policy_with_candidate("reset-active-shot", status=status)
        candidate = policy._candidate
        original_prediction = native_prediction(
            candidate, shot, scale, projection)
        original_correction = candidate["learned_correction_cg"]
        policy._current_predicted_mcg = original_prediction
        policy._current_correction_mcg = \
            original_prediction - shot["delta_cg"] * 1000
        original_current_prediction = policy._current_predicted_mcg

        self.assertEqual(original_correction, 100)
        self.assertTrue(policy.reset_learning())
        self.assertEqual(candidate["learned_correction_cg"], 100)
        self.assertEqual(policy._current_learning_correction_cg, 100)
        self.assertEqual(native_prediction(candidate, shot, scale, projection),
                         original_prediction)
        self.assertEqual(policy._current_predicted_mcg,
                         original_current_prediction)
        self.assertEqual(policy._learning_snapshot()["applied_correction_g"],
                         1.0)

        self._observe_successful_stop(policy, shot, scale, projection)
        transport.completed = self._completion(1, candidate["shot_id"])
        projection["shot_completed_sequence"] = 1
        policy._process_learning_completion(projection, scale, True)
        self.assertEqual(transport.updates, [])
        self.assertEqual(policy._learning_last_rejected_reason,
                         "learning_reset_during_shot")

        policy._candidate = None
        next_shot = dict(shot)
        next_shot["shot_id"] = "reset-next-shot"
        next_projection = dict(projection)
        next_projection["shot_id"] = "reset-next-shot"
        policy.transport.projection = next_projection
        policy._candidate_for(next_shot, scale, next_projection)
        self.assertEqual(policy._candidate["learned_correction_cg"], 0)
        self.assertEqual(policy._current_learning_correction_cg, 0)

    def test_reset_enqueue_and_write_failures_block_training_until_recovery(self):
        profile_key = "v1|0000000012345678|1|4000|0|0|102132435465|1"
        status = {"loaded": True, "available": True, "pending": False,
                  "profile_key": profile_key, "correction_cg": 100,
                  "last_trained_shot_id": "prior-shot"}
        for failure_mode in ("enqueue", "write"):
            with self.subTest(failure_mode=failure_mode):
                _service, transport, policy, shot, scale, projection = \
                    self._policy_with_candidate(
                        "reset-failure-active-" + failure_mode,
                        status=status)
                active = policy._candidate
                active_prediction = native_prediction(
                    active, shot, scale, projection)
                if failure_mode == "enqueue":
                    transport.fail_reset_enqueue = True
                    self.assertFalse(policy.reset_learning())
                    expected_error = "RuntimeError"
                else:
                    transport.defer_reset = True
                    self.assertTrue(policy.reset_learning())
                    pending_status = policy.snapshot()["learning"]
                    self.assertTrue(pending_status["pending"])
                    self.assertTrue(pending_status["reset_pending"])
                    transport.finish_reset(
                        error="injected reset write failure")
                    expected_error = "injected reset write failure"

                failed_status = policy.snapshot()["learning"]
                self.assertFalse(failed_status["pending"])
                self.assertTrue(failed_status["reset_pending"])
                self.assertEqual(failed_status["reset_error"], expected_error)
                self.assertEqual(failed_status["error"], expected_error)
                self.assertEqual(active["learned_correction_cg"], 100)
                self.assertEqual(native_prediction(active, shot, scale,
                                                    projection),
                                 active_prediction)

                self._observe_successful_stop(policy, shot, scale, projection)
                transport.completed = self._completion(1, active["shot_id"])
                projection["shot_completed_sequence"] = 1
                policy._process_learning_completion(projection, scale, True)
                self.assertEqual(transport.updates, [])
                self.assertEqual(policy._learning_last_rejected_reason,
                                 "learning_reset_during_shot")

                policy._candidate = None
                unresolved_shot = dict(shot)
                unresolved_shot["shot_id"] = "reset-unresolved-" + failure_mode
                unresolved_projection = dict(projection)
                unresolved_projection["shot_id"] = unresolved_shot["shot_id"]
                transport.projection = unresolved_projection
                policy._candidate_for(unresolved_shot, scale,
                                      unresolved_projection)
                self.assertEqual(policy._candidate["learned_correction_cg"], 0)
                self._observe_successful_stop(policy, unresolved_shot, scale,
                                              unresolved_projection)
                transport.completed = self._completion(
                    2, unresolved_shot["shot_id"])
                unresolved_projection["shot_completed_sequence"] = 2
                policy._process_learning_completion(
                    unresolved_projection, scale, True)
                self.assertEqual(transport.updates, [])
                self.assertEqual(policy._learning_last_rejected_reason,
                                 "learning_reset_unresolved")

                transport.fail_reset_enqueue = False
                transport.defer_reset = False
                self.assertTrue(policy.reset_learning())
                recovered_status = policy.snapshot()["learning"]
                self.assertFalse(recovered_status["reset_pending"])
                self.assertIsNone(recovered_status["reset_error"])

                policy._candidate = None
                recovered_shot = dict(shot)
                recovered_shot["shot_id"] = "reset-recovered-" + failure_mode
                recovered_projection = dict(projection)
                recovered_projection["shot_id"] = recovered_shot["shot_id"]
                transport.projection = recovered_projection
                policy._candidate_for(recovered_shot, scale,
                                      recovered_projection)
                self.assertEqual(policy._candidate["learned_correction_cg"], 0)
                self._observe_successful_stop(policy, recovered_shot, scale,
                                              recovered_projection)
                transport.completed = self._completion(
                    3, recovered_shot["shot_id"])
                recovered_projection["shot_completed_sequence"] = 3
                policy._process_learning_completion(
                    recovered_projection, scale, True)
                self.assertEqual(len(transport.updates), 1)
                self.assertEqual(transport.updates[0][1],
                                 recovered_shot["shot_id"])


if __name__ == "__main__":
    unittest.main()
