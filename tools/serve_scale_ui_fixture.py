#!/usr/bin/env python3
"""Serve the production Coffee dashboard with a local, hardware-free scale API."""
import argparse
import ast
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import re
import sys
import time
from urllib.parse import parse_qs, urlsplit

try:
    from .serve_dashboard import DashboardHandler
except ImportError:
    from serve_dashboard import DashboardHandler


ROOT = Path(__file__).resolve().parents[1]
if __package__ in (None, ""):
    sys.path.insert(0, str(ROOT))
from firmware.connection_state import _browser_task_view
from firmware.connection_core import MAX_RECIPE_BODY_BYTES
from firmware.recipe_profiles import MAX_PROFILE_BYTES, prepare_profile

SCALAR_RECIPE_FIELDS = ("name", "coffee_kind", "coffee_beans", "coffee_weight_g",
    "grind_number", "grind_letter", "target_time_s", "target_output_g",
    "target_temperature_c", "pump_strength_percent")
PREFILL_RECIPE_FIELDS = {"preinfusion_enabled": False,
    "preinfusion_start_percent": 30, "preinfusion_target_pressure_mbar": 3000,
    "pressurized_bloom_duration_s": 0.0,
    "bloom_duration_s": 5.0}
LEGACY_PREFILL_RECIPE_FIELDS = {
    "preinfusion_enabled", "preinfusion_start_percent",
    "preinfusion_target_pressure_mbar", "bloom_duration_s"}
STAGE_RECIPE_FIELDS = {"coffee_weight_g", "target_temperature_c", "target_time_s", "target_output_g"}

WEB_ROOT = ROOT / "web"
RUNTIME_ID = "fixture-runtime"
SHOT_ID = "fixture-shot-01"
SCENARIOS = ("off", "candidates", "connected", "negative", "zero", "stale",
             "disconnected", "tare-submitted", "tare-unknown", "tail-open",
             "tail-complete", "gap-shot", "old-shot", "standby", "ready",
             "cold", "recipes", "brew", "result", "history", "steam",
             "steam-shot", "legacy", "trace-gaps", "multibyte")
MAX_BODY_BYTES = 512
MAX_EVENT_PAGE = 16
FIXTURE_TOKEN = "fixture-token"
TARGET_FLOW_DEFAULT_SETTINGS = {
    "enabled": True, "delay_ms": 2750,
    "drive_exponent": 1.7822627,
    "pressure_coefficient_per_bar": 0.1591696,
    "delay_learning_rate": 0.1,
    "log_flow_observation_noise_sd": 0.08,
    "learning_window_shots": 10,
    "max_pressure_mbar": 9000,
    "flow_curve_cg_s": [],
    "pressure_curve_mbar": [],
}
TARGET_FLOW_FLOAT_LIMITS = {
    "drive_exponent": (0.1, 10.0),
    "pressure_coefficient_per_bar": (0.0, 2.0),
    "delay_learning_rate": (0.0, 1.0),
    "log_flow_observation_noise_sd": (0.005, 1.0),
    "learning_window_shots": (1, 10),
}
DIRECT_SIGNALS = ("manometer_light", "top_brew_led", "middle_steam_led",
    "bottom_hot_water_led", "brew_path_pump", "brew_path_valve",
    "brew_button", "steam_button", "hot_water_button")


def _normalize_target_flow_settings(settings):
    if not isinstance(settings, dict) or \
            set(settings) != set(TARGET_FLOW_DEFAULT_SETTINGS):
        raise ValueError("target-flow settings are invalid")
    if type(settings["enabled"]) is not bool or \
            isinstance(settings["delay_ms"], bool) or \
            not isinstance(settings["delay_ms"], int) or \
            not 0 <= settings["delay_ms"] <= 5000:
        raise ValueError("target-flow enablement or delay is invalid")
    normalized = {"enabled": settings["enabled"],
                  "delay_ms": settings["delay_ms"]}
    for name, (minimum, maximum) in TARGET_FLOW_FLOAT_LIMITS.items():
        value = settings[name]
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not minimum <= value <= maximum:
            raise ValueError("target-flow %s is out of range" % name)
        normalized[name] = float(value)
    maximum_pressure = settings["max_pressure_mbar"]
    if isinstance(maximum_pressure, bool) or not isinstance(maximum_pressure, int) or \
            not 1000 <= maximum_pressure <= 12000:
        raise ValueError("target-flow max pressure is out of range")
    normalized["max_pressure_mbar"] = maximum_pressure
    for name, maximum in (("flow_curve_cg_s", 2000),
                          ("pressure_curve_mbar", 12000)):
        values = settings[name]
        if not isinstance(values, list) or len(values) not in (0, 10) or \
                any(isinstance(point, bool) or not isinstance(point, int) or
                    not 0 <= point <= maximum for point in values):
            raise ValueError("target-flow %s is invalid" % name)
        normalized[name] = list(values)
    return normalized


def _json_bytes(value):
    return json.dumps(value, separators=(",", ":")).encode("utf-8")


class FixtureState:
    def __init__(self, target_flow_storage=None):
        self.scenario = "off"
        self.actions = []
        self.receipts = []
        self.direct_requests = []
        self.direct_signals = {name: self._auto_control_value()
                               for name in DIRECT_SIGNALS}
        self.direct_heat = self._auto_control_value(percent=None)
        self.next_tare_id = 1
        self.wake_configured = False
        self.output_stop_enabled = True
        self.output_stop_runout_g = 0.0
        self.output_stop_delay_ms = 500
        self.output_stop_revision = 1
        self.target_flow_storage = target_flow_storage \
            if isinstance(target_flow_storage, dict) else {}
        target_flow_settings = self.target_flow_storage.get(
            "target_flow_settings")
        if isinstance(target_flow_settings, dict) and set(
                target_flow_settings) == {"enabled", "delay_ms"}:
            target_flow_settings = dict(TARGET_FLOW_DEFAULT_SETTINGS,
                enabled=target_flow_settings.get("enabled"),
                delay_ms=target_flow_settings.get("delay_ms"))
        try:
            target_flow_settings = _normalize_target_flow_settings(
                target_flow_settings)
        except (TypeError, ValueError):
            target_flow_settings = dict(TARGET_FLOW_DEFAULT_SETTINGS)
            self.target_flow_persistence_state = "default"
        else:
            self.target_flow_persistence_state = "valid"
        self.target_flow_settings = target_flow_settings
        self.target_flow_enabled = target_flow_settings["enabled"]
        self.target_flow_delay_ms = target_flow_settings["delay_ms"]
        self.target_flow_revision = 0
        self.target_flow_requests = []
        self.target_flow_shot_settings = None
        self.target_flow_shot_enabled = False
        self.target_flow_shot_id = None
        self.task_action_index = 0
        self.recipe_job_id = 1
        self.recipe_override = True
        self.pump_idle_generation = 1
        self.pump_shot_active = False
        self.pump_pending_percent = None
        self.pump_active_override_percent = None
        self.pump_desired_percent = 100
        self.pump_reported_percent = 0
        self.pump_acknowledged_percent = 100
        self.pump_idle_request_valid = False
        self.pump_idle_apply_pending = False
        self.pump_set_ack_uncertain = False
        self.pump_recovery_pending = False
        self.workspace_jobs = {}
        self.workspace_requests = {}
        self.saved_recipes = {"fixture-espresso": self._recipe()}
        self.recipe_revisions = {("fixture-espresso", 3): self.saved_recipes["fixture-espresso"]}
        self.selected_recipe = dict(self.saved_recipes["fixture-espresso"])
        self.live_recipe = None
        self.native_recipe_jobs = {}
        self.shot_start_monotonic_us = time.monotonic_ns() // 1000 - 24_000_000
        self.shot_start_utc_us = int(time.time() * 1_000_000) - 24_000_000

    def set_scenario(self, name):
        if name not in SCENARIOS:
            raise ValueError("scenario must be one of: " + ", ".join(SCENARIOS))
        self.scenario = name

    def scale_status(self):
        name = self.scenario
        started = name not in ("off", "standby")
        connected = name in ("connected", "negative", "zero", "stale",
                             "tare-submitted", "tare-unknown", "tail-open",
                             "tail-complete")
        sample_valid = connected
        fresh = connected and name != "stale"
        weight = {"connected": 1234, "negative": -35, "zero": 0,
                  "stale": 950, "tare-submitted": 1234,
                  "tare-unknown": 0, "tail-open": 4680,
                  "tail-complete": 5020}.get(name)
        state = "disabled" if name in ("off", "standby") else \
            "selectable" if name == "candidates" else \
            "reconnecting" if name == "disconnected" else \
            "ready" if connected else "starting"
        candidates = ([{"candidate_id": 2, "scan_generation": 17,
                        "address": "A1:B2:C3:D4:E5:F6", "address_type": 1,
                        "name": "BOOKOO SC-U810080", "rssi": -48,
                        "service_uuid": 4094}]
                      if name == "candidates" else [])
        selected = {"address": "A1:B2:C3:D4:E5:F6", "address_type": 1} \
            if started and name not in ("candidates", "disconnected") else None
        tare_state = "submitted" if name == "tare-submitted" else \
            "unknown" if name == "tare-unknown" else "none"
        return {"state": state, "stage": "none", "start_requested": started,
                "connected": connected, "sample_valid": sample_valid,
                "sample_fresh": fresh, "sample_age_ms": 2100 if name == "stale" else 38 if fresh else None,
                "sample_received_us": time.monotonic_ns() // 1000 - 38000 if sample_valid else None,
                "sample_sequence": 127, "sample_generation": 4,
                "weight_cg": weight if sample_valid else None,
                "filtered_weight_cg": weight if sample_valid else None,
                "reported_flow_cg_s": -9 if name == "negative" else 0 if name == "zero" else 42 if sample_valid else None,
                "scale_timer_ms": 24300 if sample_valid else None,
                "display_unit_code": 0 if sample_valid else None,
                "battery_percent": 70 if sample_valid else None,
                "smoothing": 1 if sample_valid else None,
                "raw_byte_18": 0x2a if sample_valid else None,
                "scan_generation": 17, "candidates": candidates,
                "selected_device": selected, "remembered_device": selected,
                "tare": {"request_id": self.next_tare_id - 1,
                         "state": tare_state,
                         "transport_status": 0 if tare_state == "submitted" else None}}

    @staticmethod
    def _recipe(name="Pinoro", **overrides):
        value = {"id": "fixture-espresso", "revision": 3, "name": name,
            "coffee_kind": "espresso", "coffee_beans": "Pinoro",
            "coffee_weight_g": 20.0, "grind_number": 9, "grind_letter": "E",
            "target_time_s": 30.0, "target_output_g": 40.0,
            "target_temperature_c": 94.0, "pump_strength_percent": 100,
            "is_unspecified": False}
        value.update(overrides)
        return value

    @staticmethod
    def _auto_control_value(percent=None):
        return {"mode": "auto", "remaining_ms": 0, "client_id": None,
                "percent": percent}

    def pump_strength_status(self, active):
        configured = self.selected_recipe.get("pump_strength_percent", 100)
        if active and not self.pump_shot_active:
            self.pump_shot_active = True
            self.pump_idle_generation += 1
            if self.pump_pending_percent is not None:
                self.pump_active_override_percent = self.pump_pending_percent
                self.pump_pending_percent = None
            self.pump_desired_percent = self.pump_active_override_percent \
                if self.pump_active_override_percent is not None else configured
            if not self.pump_set_ack_uncertain:
                self.pump_acknowledged_percent = self.pump_desired_percent
            self.pump_idle_request_valid = False
        elif not active and self.pump_shot_active:
            self.pump_shot_active = False
            self.pump_active_override_percent = None
            self.pump_idle_generation += 1
            self.pump_idle_request_valid = False
            self.pump_desired_percent = 100
            if not self.pump_set_ack_uncertain:
                self.pump_acknowledged_percent = 100
        active_override = active and self.pump_active_override_percent is not None
        return {"idle_generation": self.pump_idle_generation,
            "desired_generation": 1,
            "worker_available": True, "shot_active": active,
            "shot_id": "fixture-shot-01" if active else None,
            "selected_recipe_id": self.selected_recipe["id"],
            "selected_recipe_revision": self.selected_recipe["revision"],
            "selected_percent": configured,
            "shot_recipe_percent": configured if active else 0,
            "override_pending": not active and self.pump_pending_percent is not None,
            "pending_percent": self.pump_pending_percent if not active else None,
            "idle_request_valid": not active and self.pump_idle_request_valid,
            "idle_apply_pending": not active and self.pump_idle_apply_pending,
            "override_active": active_override,
            "active_override_percent": self.pump_active_override_percent
                if active_override else None,
            "desired_valid": True, "desired_percent": self.pump_desired_percent,
            "acknowledged_valid": True,
            "acknowledged_percent": self.pump_acknowledged_percent,
            "set_ack_uncertain": self.pump_set_ack_uncertain,
            "recovery_pending": self.pump_recovery_pending,
            "dimmer_level_valid": True, "dimmer_level_percent": self.pump_reported_percent,
            "readiness": "error" if self.pump_set_ack_uncertain else "ready",
            "frequency_valid": active,
            "frequency_hz": 49 if active else None,
            "calibration_ready": active, "reset_once": False,
            "error": "set_no_ack" if self.pump_set_ack_uncertain else None}

    def direct_control_snapshot(self):
        return {"available": True, "runtime_id": RUNTIME_ID,
            "profile_revision": "fixture-profile", "lease_ms": 10000,
            "heat_lease_ms": 10000,
            "signals": {name: dict(value) for name, value in
                        self.direct_signals.items()},
            "heat": dict(self.direct_heat),
            "requests": [{key: value for key, value in item.items()
                           if key != "fingerprint"}
                          for item in self.direct_requests[-16:]]}

    def execute_direct_control(self, body):
        """Record a public direct-control command only in fixture memory."""
        action = body.get("action")
        fields = {"runtime_id", "client_id", "request_id", "action"}
        if action == "set":
            fields.update(("signal", "value"))
        if set(body) != fields or body.get("runtime_id") != RUNTIME_ID or \
                not re.fullmatch(r"[A-Za-z0-9_-]{1,64}",
                                 body.get("client_id", "")) or \
                not re.fullmatch(r"[A-Za-z0-9_-]{1,96}",
                                 body.get("request_id", "")) or \
                action not in ("set", "renew", "release"):
            raise ValueError("invalid direct control request")
        signal, value = body.get("signal"), body.get("value")
        if action == "set":
            if signal == "heater_request":
                if value != "auto" and (type(value) is not int or
                        not 0 <= value <= 100 or value % 5):
                    raise ValueError("invalid heater request")
            elif signal not in DIRECT_SIGNALS or value not in ("auto", "on", "off"):
                raise ValueError("invalid direct signal")
        fingerprint = (action, signal, value)
        for previous in reversed(self.direct_requests):
            if previous["client_id"] != body["client_id"] or \
                    previous["request_id"] != body["request_id"]:
                continue
            if previous["fingerprint"] != fingerprint:
                raise ValueError("request_id_conflict")
            result = self.direct_control_snapshot()
            result["request_id"] = body["request_id"]
            result["result"] = {"state": "accepted"}
            result["duplicate"] = True
            return result

        client_id = body["client_id"]
        if action == "set":
            target = self.direct_heat if signal == "heater_request" else \
                self.direct_signals[signal]
            if value == "auto":
                target.update(self._auto_control_value(
                    percent=None if signal == "heater_request" else
                    target.get("percent")))
            else:
                target.update({"mode": "manual" if signal == "heater_request" else value,
                    "remaining_ms": 10000, "client_id": client_id,
                    "percent": value if signal == "heater_request" else None})
        elif action == "renew":
            for target in tuple(self.direct_signals.values()) + (self.direct_heat,):
                if target.get("client_id") == client_id:
                    target["remaining_ms"] = 10000
        else:
            for target in tuple(self.direct_signals.values()) + (self.direct_heat,):
                if target.get("client_id") == client_id:
                    target.update(self._auto_control_value(
                        percent=None if target is self.direct_heat else
                        target.get("percent")))

        receipt = {"client_id": client_id, "request_id": body["request_id"],
            "state": "accepted", "fingerprint": fingerprint}
        self.direct_requests.append(receipt)
        del self.direct_requests[:-16]
        self.actions.append({"action": "direct-control", "client_id": client_id,
            "request_id": body["request_id"], "command": action,
            "signal": signal, "value": value})
        result = self.direct_control_snapshot()
        result["request_id"] = body["request_id"]
        result["result"] = {"state": "accepted"}
        return result

    def task_view(self):
        scenario = self.scenario
        view = scenario if scenario in ("standby", "ready", "recipes",
            "brew", "result", "history") else \
            "steam" if scenario == "steam" else "standby" if scenario == "off" else "ready"
        if scenario == "steam-shot":
            view = "brew"
        if scenario == "trace-gaps":
            view = "brew"
        if view == "brew" and not self.pump_shot_active:
            self.live_recipe = dict(self.selected_recipe)
        recipe = dict(self.live_recipe if self.live_recipe and view in ("brew", "result", "history")
                      else self.selected_recipe)
        recipe_page = [self._recipe("Morning"), self._recipe(id="fixture-lungo",
            name="Lungo", target_output_g=50.0), self._recipe(id="fixture-decaf",
            name="Decaf", target_temperature_c=92.0)]
        if view == "recipes":
            recipe = recipe_page[self.task_action_index % len(recipe_page)]
        if scenario == "legacy":
            recipe = self._recipe("Unspecified", id="unspecified", revision=1,
                coffee_kind=None, coffee_beans=None, coffee_weight_g=None,
                grind_number=None, grind_letter=None, target_time_s=None,
                target_output_g=None, target_temperature_c=None, is_unspecified=True)
        elif scenario == "multibyte":
            recipe = self._recipe("☕️" * 20)
        cold = scenario == "cold"
        pump_status = self.pump_strength_status(view == "brew")
        ready = view != "standby" and not cold
        now_us = time.monotonic_ns() // 1000
        trace = []
        for index in range(76):
            if scenario == "trace-gaps" and index in (9, 10, 11, 35, 36, 58):
                trace.extend((255, 255, 255, 255))
                continue
            deci_c = 936 + min(index, 28)
            flow = max(0, min(250, 40 - abs(index - 30)))
            trace.extend((deci_c & 255, deci_c >> 8,
                20 if index < 3 else 0, flow))
        if view == "standby":
            return _browser_task_view({"view": "standby", "machine_on": False, "ready": False,
                "cold": True, "recipe": {}, "trace": trace, "trace_bins": 76,
                "trace_target_s": 30.0, "bluetooth_state": "disabled",
                "bluetooth_connected": False})
        return _browser_task_view({"view": "ready" if view == "steam" else view,
            "machine_on": True, "ready": ready, "cold": cold,
            "temperature_c": 91.5 if cold else 124.8 if view == "steam" else 94.2,
            "monotonic_us": now_us, "temperature_fresh": True,
            "target_temperature_c": 94.0 if recipe.get("target_temperature_c") is not None else None,
            "on_since_us": now_us - (8 * 60 * 1000000 if cold else 0),
            "recipe": recipe,
            "pump_strength": pump_status,
            "recipes": recipe_page if view == "recipes" else [],
            "recipe_override": self.recipe_override, "recipe_index": self.task_action_index + 1,
            "recipe_count": None, "recipe_page_count": 3 if view == "recipes" else 0,
            "history_index": self.task_action_index + 1, "history_count": None,
            "history_page_count": 3 if view == "history" else 0,
            "history_items": [{"id": "fixture-shot-01", "status": "complete",
                "start_utc_us": self.shot_start_utc_us - index * 60000000}
                for index in range(3)] if view == "history" else [],
            "history_detail": {"id": "fixture-shot-01", "recipe": recipe,
                "start_utc_us": self.shot_start_utc_us -
                    self.task_action_index * 60000000}
                if view in ("history", "result") else None,
            "history_loading": False, "query_error": None, "last_action": None,
            "timer_state": "shot" if view == "brew" else "last-shot" if view in ("result", "history") else "ready",
            "steam_mode": view == "steam" or scenario == "steam-shot",
            "steam_mode_known": True,
            "heater_percent": 42 if view == "steam" or scenario == "steam-shot" else
                20 if view == "brew" else 0,
            "total_duration_s": 18.0 if view in ("brew", "result", "history") else None,
            "coffee_duration_s": 11.0 if view in ("brew", "result", "history") else None,
            "average_flow_g_s": None if scenario == "trace-gaps" else
                2.3 if view in ("brew", "result", "history") else None,
            "trace": trace, "trace_revision": 4, "trace_bins": 76,
            "trace_target_s": recipe.get("target_time_s") or 30.0,
            "bluetooth_connected": self.scale_status().get("connected") is True,
            "bluetooth_state": self.scale_status().get("state", "disabled"),
            "output_stop": None})

    def target_flow_status(self, task):
        recipe = self.selected_recipe
        target_output = recipe.get("target_output_g")
        target_time = recipe.get("target_time_s")
        target_valid = isinstance(target_output, (int, float)) and \
            isinstance(target_time, (int, float)) and \
            target_output > 0 and target_time > 0
        target_flow = target_output / target_time if target_valid else None
        active = task.get("view") in ("brew", "result")
        if active and self.target_flow_shot_id != SHOT_ID:
            self.target_flow_shot_id = SHOT_ID
            self.target_flow_shot_settings = dict(self.target_flow_settings)
            self.target_flow_shot_enabled = self.target_flow_enabled
        elif not active:
            self.target_flow_shot_id = None
            self.target_flow_shot_settings = None
            self.target_flow_shot_enabled = False
        if active and not self.target_flow_enabled:
            self.target_flow_shot_enabled = False
        scale = self.scale_status()
        flow = scale.get("reported_flow_cg_s")
        observed_valid = active and scale.get("connected") is True and \
            isinstance(flow, int) and 0 <= flow <= 1000
        manual = active and self.pump_active_override_percent is not None
        calibrated = len(self.target_flow_settings["flow_curve_cg_s"]) == 10 and \
            len(self.target_flow_settings["pressure_curve_mbar"]) == 10
        state = "off" if not self.target_flow_enabled else \
            "calibration_missing" if not calibrated else \
            "waiting_for_shot" if not active else \
            "next_shot" if not self.target_flow_shot_enabled else \
            "manual_override" if manual else \
            "waiting_for_flow" if not observed_valid else "tracking"
        reason = "disabled" if state == "off" else \
            "calibration_missing" if state == "calibration_missing" else \
            "waiting_for_shot" if state == "waiting_for_shot" else \
            "next_shot" if state == "next_shot" else \
            "manual_override" if state == "manual_override" else \
            "none" if state == "tracking" else \
            "scale_flow_unavailable"
        shot_settings = dict(self.target_flow_shot_settings) \
            if active and self.target_flow_shot_settings is not None else None
        change_pending = active and self.target_flow_enabled and \
            (not self.target_flow_shot_enabled or
             self.target_flow_settings != self.target_flow_shot_settings)
        return {
            "available": True, "runtime_id": RUNTIME_ID,
            "settings_persistence":
                "stored across fixture restarts; defaults used when no record exists",
            "settings_persistence_state": self.target_flow_persistence_state,
            "calibration": {"state": "idle", "kind": None,
                            "drive_percent": 0, "point_index": 0},
            "flow_model_flow_valid":
                len(self.target_flow_settings["flow_curve_cg_s"]) == 10,
            "flow_model_pressure_valid":
                len(self.target_flow_settings["pressure_curve_mbar"]) == 10,
            "enabled": self.target_flow_enabled,
            "delay_ms": self.target_flow_delay_ms,
            "settings": dict(self.target_flow_settings),
            "revision": self.target_flow_revision,
            "shot_active": active,
            "shot_id": SHOT_ID if active else None,
            "recipe_percent": recipe.get("pump_strength_percent", 100),
            "shot_enabled": self.target_flow_shot_enabled if active else False,
            "shot_delay_ms": shot_settings["delay_ms"]
                if shot_settings is not None else None,
            "shot_settings": shot_settings,
            "change_pending": change_pending,
            "state": state, "reason": reason,
            "phase": "tracking" if state == "tracking" else None,
            "prediction_valid": False,
            "predicted_flow_g_s": None,
            "target_drive_percent": None,
            "target_valid": target_valid,
            "target_output_g": target_output if target_valid else None,
            "target_time_s": target_time if target_valid else None,
            "target_flow_g_s": target_flow,
            "observed_valid": observed_valid,
            "observed_flow_g_s": flow / 100.0 if observed_valid else None,
            "sample_received_us": scale.get("sample_received_us")
                if observed_valid else None,
            "effective_percent": self.pump_desired_percent,
            "desired_valid": True,
            "desired_percent": self.pump_desired_percent,
            "acknowledged_valid": True,
            "acknowledged_percent": self.pump_acknowledged_percent,
            "at_limit": False,
            "requests": [{"client_id": item["client_id"],
                          "request_id": item["request_id"],
                          "state": item["state"]}
                         for item in reversed(self.target_flow_requests)],
        }

    def live_data(self):
        now = time.monotonic_ns() // 1000
        start = self.shot_start_monotonic_us
        tail = self.scenario == "tail-open"
        return now, start, {
            "shot_live_phase": "tail" if tail else "idle",
            "shot_live_id": SHOT_ID if tail else None,
            "shot_live_start_monotonic_us": start if tail else 0,
            "shot_live_has_machine_end": 1 if tail else 0,
            "shot_live_machine_end_us": start + 17_000_000 if tail else 0,
            "shot_live_has_cup_onset": 1 if tail else 0,
            "shot_live_cup_onset_us": start + 7_000_000 if tail else 0,
            "shot_live_has_last_weight_delta": 1 if tail else 0,
            "shot_live_last_weight_delta_cg": 470 if tail else None,
            "shot_live_scale_quality_flags": 0,
            "shot_live_scale_tail_reason": 2 if tail else 0,
            "shot_live_scale_policy_revision": 1,
        }

    def state(self):
        now, start, live = self.live_data()
        task = self.task_view()
        return {"schema": "coffee-controller-state-v1", "runtime_id": RUNTIME_ID,
                "firmware_version": "fixture · no hardware",
                "machine": {"temperature_c": 124.8 if self.scenario == "steam" else 94.2,
                    "target_temperature_c": 128.0 if self.scenario == "steam" else 94,
                    "effective_target_temperature_c": 130.0 if self.scenario == "steam" else 94,
                    "sample_age_ms": 220,
                    "timer_state": "last-shot" if live["shot_live_phase"] == "tail" else "ready",
                    "timer_text": "00:18", "heater_percent": 42 if self.scenario == "steam" else 0,
                    "monotonic_us": now,
                    "temperature_graph_60s": [122.0, 123.0, 124.0, 124.8]
                        if self.scenario == "steam" else [93.8, 94.0, 94.2],
                    "heater_graph_60s": [20, 40, 42, 35]
                        if self.scenario == "steam" else [0, 5, 0]},
                "transport": {"state": "ready", "generated_command_available": True},
                "data_plane": {**live, "storage_state": "ready",
                    "storage_queue_depth": 0, "storage_queue_high_water": 0,
                    "storage_dropped_records": 0, "storage_errors": 0,
                    "telemetry_queue_depth": 0, "telemetry_dropped_records": 0},
                "scale": self.scale_status(), "network": {"connected": True},
                "task_view": task, "wake": {"configured": self.wake_configured},
                "output_stop": {"runtime_id": RUNTIME_ID, "revision": self.output_stop_revision,
                    "available": True, "enabled": self.output_stop_enabled,
                    "runout_g": self.output_stop_runout_g,
                    "delay_ms": self.output_stop_delay_ms,
                    "settings_persistence":
                        "stored across restarts; defaults used when no record exists",
                    "settings_persistence_state": "valid",
                    "state": "armed" if self.output_stop_enabled else "disabled"},
                "target_flow": self.target_flow_status(task)}

    def shot(self):
        start = self.shot_start_monotonic_us
        machine_end = start + 17_000_000
        old = self.scenario == "old-shot"
        open_tail = self.scenario == "tail-open"
        gap = self.scenario == "gap-shot"
        return {"id": SHOT_ID, "recipe_id": "fixture-recipe", "recipe_revision": 2,
                "recipe": {"name": "Fixture espresso", "is_unspecified": False},
                "runtime_id": RUNTIME_ID, "firmware_revision": "fixture",
                "profile_revision": "fixture-profile", "start_monotonic_us": start,
                "start_utc_us": self.shot_start_utc_us,
                "end_monotonic_us": machine_end, "status": "complete",
                "quality_flags": 0, "scale_quality_flags": 8 if gap else 0,
                "scale_policy_revision": None if old else 1,
                "scale_baseline_weight_cg": None if old else 0,
                "scale_baseline_start_us": None if old else start - 2_000_000,
                "scale_baseline_end_us": None if old else start,
                "cup_onset_us": None if old else start + 7_000_000,
                "cup_duration_us": None if old or open_tail or gap else 12_000_000,
                "final_yield_cg": None if old or open_tail or gap else 3520,
                "last_weight_delta_cg": None if old else 3520,
                "scale_tail_end_us": None if old or open_tail else machine_end + 2_000_000,
                "scale_tail_reason": None if old else "open" if open_tail else "stable"}

    def execute_task_action(self, body):
        action = body["action"]
        if action == "right":
            self.scenario = "history"
            self.task_action_index = 0
        elif action == "left":
            self.scenario = "recipes"
            self.task_action_index = 0
        elif action in ("up", "down"):
            delta = -1 if action == "up" else 1
            self.task_action_index = max(0, self.task_action_index + delta)
        elif action == "center":
            self.scenario = "ready"
            self.task_action_index = 0
        elif action == "override":
            self.recipe_override = body["enabled"]
        elif action == "select_recipe":
            selected = self.recipe_revisions.get((body["recipe_id"], body["revision"]))
            if not selected or selected.get("profile_kind") == "draft":
                raise ValueError("Recipe revision is unavailable")
            self.selected_recipe = {key: value for key, value in selected.items() if key != "profile"}
            self.pump_pending_percent = None
            self.pump_idle_generation += 1
        elif action in ("pump_strength_override", "pump_strength_reset"):
            active = self.scenario in ("brew", "steam-shot", "trace-gaps")
            status = self.pump_strength_status(active)
            output_uncertain = self.pump_set_ack_uncertain
            if action == "pump_strength_override" and output_uncertain:
                raise ValueError("pump output is uncertain")
            if active:
                if body.get("expected_shot_id") != status["shot_id"] or \
                        body.get("expected_idle_generation") is not None:
                    raise ValueError("stale shot scope")
                if action == "pump_strength_override":
                    percent = body.get("percent")
                    if type(percent) is not int or not 0 <= percent <= 100:
                        raise ValueError("invalid pump strength")
                    self.pump_active_override_percent = percent
                    self.pump_desired_percent = percent
                else:
                    self.pump_active_override_percent = None
                    if not self.target_flow_enabled:
                        self.pump_desired_percent = self.selected_recipe.get(
                            "pump_strength_percent", 100)
                if not output_uncertain:
                    self.pump_acknowledged_percent = self.pump_desired_percent
            else:
                if body.get("expected_shot_id") is not None or \
                        body.get("expected_idle_generation") != status["idle_generation"]:
                    raise ValueError("stale idle scope")
                if action == "pump_strength_override":
                    percent = body.get("percent")
                    if type(percent) is not int or not 0 <= percent <= 100:
                        raise ValueError("invalid pump strength")
                    self.pump_pending_percent = percent
                    self.pump_idle_request_valid = True
                    self.pump_desired_percent = percent
                    if not output_uncertain:
                        self.pump_acknowledged_percent = percent
                    self.pump_pending_percent = None
                    self.pump_idle_generation += 1
                else:
                    self.pump_pending_percent = None
                    self.pump_idle_request_valid = False
                    self.pump_desired_percent = 100
                    if not output_uncertain:
                        self.pump_acknowledged_percent = 100
                    self.pump_idle_apply_pending = output_uncertain
                    self.pump_idle_generation += 1
            if output_uncertain:
                self.pump_recovery_pending = True
            else:
                self.pump_set_ack_uncertain = False
                self.pump_recovery_pending = False
        else:
            raise ValueError("unsupported task action")
        self.actions.append({"action": "task-view", "task_action": action})
        return {"accepted": True, "task_view": self.task_view()}

    def submit_workspace(self, request_id, code):
        job_id = len(self.workspace_jobs) + 1
        if ".create(" in code or ".revise(" in code:
            recipe_job = self._create_recipe_job(code)
            output = str(recipe_job) + "\n"
        elif "ujson.dumps(_job)" in code:
            match = re.search(r"recipes'\)\.job\((\d+)\)", code)
            native_job_id = int(match.group(1)) if match else 0
            native_job = self.native_recipe_jobs.get(native_job_id,
                {"state": "unknown", "value": None})
            output = json.dumps(native_job) + "\n"
        else:
            output = "\n"
        job = {"job_id": job_id, "request_id": request_id, "state": "completed",
            "result": {"status": "ok", "output": output}}
        self.workspace_jobs[job_id] = job
        self.workspace_requests[request_id] = job_id
        return {key: value for key, value in job.items() if key != "result"}

    def _create_recipe_job(self, code):
        try:
            tree = ast.parse(code)
            call = next(node for node in ast.walk(tree)
                if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and
                   node.func.attr in ("create", "revise"))
            method = call.func.attr
            args = [ast.literal_eval(argument) for argument in call.args]
        except (SyntaxError, StopIteration, ValueError, TypeError):
            return 0
        return self._save_recipe(method, args)

    def submit_recipe(self, body):
        if body.get("runtime_id") != RUNTIME_ID:
            raise ValueError("stale_runtime")
        method = body.get("action")
        expected = {"runtime_id", "action", "recipe_id"}
        revision = 0
        if method == "revise":
            expected.add("expected_revision")
            revision = body["expected_revision"]
            if type(revision) is not int or revision <= 0:
                raise ValueError("invalid recipe revision")
        if method not in ("create", "revise"):
            raise ValueError("invalid recipe action")
        if "profile" in body:
            expected.update(("name", "profile"))
            if not expected.issubset(body) or set(body) - expected - STAGE_RECIPE_FIELDS:
                raise ValueError("invalid stage recipe fields")
            profile = body["profile"]
            if len(json.dumps(profile).encode("utf-8")) > MAX_PROFILE_BYTES:
                raise ValueError("Recipe profile exceeds the stored detail size")
            kind, _program = prepare_profile(profile)
            recipe = {key: body[key] for key in STAGE_RECIPE_FIELDS if key in body}
            recipe.update(name=body["name"], profile=profile,
                profile_kind="stages" if kind == 1 else "draft",
                stage_count=len(profile["definition"]["stages"]) if kind == 1 else 0,
                pump_strength_percent=0)
        else:
            expected.update(SCALAR_RECIPE_FIELDS)
            if set(body).intersection(LEGACY_PREFILL_RECIPE_FIELDS):
                expected.update(LEGACY_PREFILL_RECIPE_FIELDS)
                if "pressurized_bloom_duration_s" in body:
                    expected.add("pressurized_bloom_duration_s")
            if set(body) != expected:
                raise ValueError("invalid recipe fields")
            recipe = dict(PREFILL_RECIPE_FIELDS)
            recipe.update((key, body[key]) for key in expected
                          if key in SCALAR_RECIPE_FIELDS or key in PREFILL_RECIPE_FIELDS)
        job_id = self._store_recipe(body["recipe_id"], revision, recipe)
        if not job_id:
            raise ValueError("recipe revision conflict")
        return {"job_id": job_id, "state": "queued"}

    def _save_recipe(self, method, args):
        revision = args[1] if method == "revise" else 0
        fields = args[2:] if method == "revise" else args[1:]
        if len(fields) != len(SCALAR_RECIPE_FIELDS):
            return 0
        return self._store_recipe(args[0], revision, dict(zip(SCALAR_RECIPE_FIELDS, fields)))

    def _store_recipe(self, recipe_id, revision, values):
        if not re.fullmatch(r"[a-z0-9_-]{1,32}", recipe_id) or recipe_id == "unspecified":
            raise ValueError("invalid recipe id")
        current = self.saved_recipes.get(recipe_id, {})
        if current.get("revision", 0) != revision:
            return 0
        recipe = dict(values, id=recipe_id, revision=revision + 1, is_unspecified=False)
        self.saved_recipes[recipe_id] = recipe
        self.recipe_revisions[(recipe_id, revision + 1)] = recipe
        return self._recipe_job({"recipe": recipe})

    def _recipe_job(self, value=None, error=None):
        native_job_id = self.recipe_job_id
        self.recipe_job_id += 1
        self.native_recipe_jobs[native_job_id] = {"state": "completed", "value": value} \
            if error is None else {"state": "failed", "error": error}
        return native_job_id

    def recipe_read(self, query):
        def read(key, default=None):
            return query.get(key, [default])[0]

        if read("selected") == "1":
            return 200, {"recipe": self.selected_recipe}
        recipe_id = read("recipe_id")
        if recipe_id:
            revision = int(read("revision", 0))
            recipe = self.recipe_revisions.get((recipe_id, revision)) if revision else self.saved_recipes.get(recipe_id)
            if recipe is None:
                job_id = self._recipe_job(error="Recipe revision does not exist.")
            else:
                detail = dict(recipe)
                if "profile" not in detail:
                    temperature = detail.get("target_temperature_c") or 94
                    target = detail.get("pump_strength_percent", 100)
                    finish = "%g g predicted" % detail["target_output_g"] \
                        if self.output_stop_enabled and detail.get("target_output_g") else "Manual stop"
                    stages = []
                    if detail.get("preinfusion_enabled"):
                        pressure = detail["preinfusion_target_pressure_mbar"]
                        stages.append({"name": "Preinfusion",
                            "target": "%g%% drive" % detail["preinfusion_start_percent"],
                            "conditions": [["Advance", "%g bar" % (pressure / 1000)]]})
                        hold = detail.get("pressurized_bloom_duration_s", 0)
                        if hold > 0:
                            stages.append({"name": "Pressurized bloom",
                                "target": "%g bar" % (pressure / 1000),
                                "conditions": [["Hold for", "%g s" % hold]]})
                        stages.append({"name": "Bloom", "target": "Pump off",
                            "conditions": [["Advance", "%g s" % detail["bloom_duration_s"]]]})
                    stages.append({"name": "Extraction", "target": "%g%% drive" % target, "conditions": []})
                    detail["effective_plan"] = {"temperature": "%g °C" % temperature,
                        "finish": finish, "stages": stages}
                job_id = self._recipe_job(detail)
        else:
            offset, limit = int(read("offset", 0)), int(read("limit", 8))
            if not 0 <= offset <= 100000 or not 1 <= limit <= 8:
                raise ValueError("invalid recipe page")
            items = sorted(self.saved_recipes.values(), key=lambda recipe: recipe["id"])
            next_offset = min(len(items), offset + limit)
            job_id = self._recipe_job({"items": [{key: value for key, value in recipe.items() if key != "profile"}
                for recipe in items[offset:next_offset]], "next_offset": next_offset, "eof": next_offset >= len(items)})
        return 202, {"job_id": job_id, "state": "queued"}

    def shot_samples(self):
        shot = self.shot()
        start = shot["start_monotonic_us"]
        items = [{"sample_index": index, "interval_start_us": start + index * 5_000_000,
                  "interval_end_us": start + (index + 1) * 5_000_000,
                  "cycle_count": 5, "temperature_mean_c": 93.5 + index * .2,
                  "display_offset_c": 0.0, "temperature_observations": 5,
                  "heat_percent": 0.0, "heater_observations": 5,
                  "quality_flags": 0} for index in range(4)]
        return {"offset": 0, "next_offset": len(items), "eof": True, "items": items}

    def scale_events(self):
        if self.scenario == "old-shot":
            return []
        shot = self.shot()
        start = shot["start_monotonic_us"]
        address = "A1:B2:C3:D4:E5:F6"
        events = []
        gap = self.scenario == "gap-shot"
        for index, weight in enumerate((0, 820, 1640)):
            events.append({"event_sequence": index, "kind": "sample",
                "received_us": start + index * 4_000_000, "connection_generation": 1,
                "scale_sequence": index + 1, "address_type": 1, "address": address,
                "quality_flags": 0, "loss_first_received_us": None,
                "loss_last_received_us": None, "weight_cg": weight,
                "filtered_weight_cg": weight, "reported_flow_cg_s": 200,
                "scale_timer_ms": index * 4000, "display_unit_code": 0,
                "battery_percent": 70, "smoothing": 1, "raw_byte_18": 0x2a})
        if gap:
            events.append({"event_sequence": 3, "kind": "quality",
                "received_us": start + 11_500_000, "connection_generation": 1,
                "scale_sequence": 0, "address_type": 1, "address": address,
                "quality_flags": 8, "loss_first_received_us": start + 11_000_000,
                "loss_last_received_us": start + 11_400_000, "reason": "gap",
                "count": 2, "request_id": 0, "detail_status": 0})
        for index, weight in enumerate((2540, 3520), 4):
            sequence = index if gap else index - 1
            events.append({"event_sequence": sequence, "kind": "sample",
                "received_us": start + index * 4_000_000, "connection_generation": 1,
                "scale_sequence": sequence + 1, "address_type": 1, "address": address,
                "quality_flags": 0, "loss_first_received_us": None,
                "loss_last_received_us": None, "weight_cg": weight,
                "filtered_weight_cg": weight, "reported_flow_cg_s": 200,
                "scale_timer_ms": index * 4000, "display_unit_code": 0,
                "battery_percent": 70, "smoothing": 1, "raw_byte_18": 0x2a})
        return events

    def execute_action(self, body):
        action = body["action"]
        if action == "start":
            self.scenario = "candidates"
            result = {"state": "starting"}
        elif action == "scan":
            self.scenario = "candidates"
            result = {"state": "selectable"}
        elif action == "select":
            if body["candidate_id"] != 2 or body["scan_generation"] != 17:
                raise ValueError("stale candidate")
            self.scenario = "connected"
            result = {"accepted": True, "selected_device": {
                "address": "A1:B2:C3:D4:E5:F6", "address_type": 1}}
        elif action == "tare":
            self.next_tare_id += 1
            self.scenario = "tare-submitted"
            result = {"request_id": self.next_tare_id - 1}
        else:
            raise ValueError("unsupported scale action")
        return result


class ScaleUIFixtureHandler(DashboardHandler):
    def __init__(self, *args, directory=None, **kwargs):
        super().__init__(*args, directory=str(directory or WEB_ROOT), **kwargs)

    @property
    def fixture(self):
        return self.server.fixture_state

    def _json(self, status, value):
        payload = _json_bytes(value)
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def _authorized(self):
        if self.headers.get("Authorization") == "Bearer " + FIXTURE_TOKEN:
            return True
        self._json(401, {"error": {"code": "unauthorized",
            "message": "fixture token required"}})
        return False

    def do_GET(self):
        parsed = urlsplit(self.path)
        path = parsed.path
        query = parse_qs(parsed.query)
        if path == "/__fixture/health":
            self._json(200, {"scenario": self.fixture.scenario,
                             "actions": list(self.fixture.actions),
                             "scenarios": list(SCENARIOS)})
            return
        if path == "/__fixture/scenario":
            name = query.get("name", [""])[0]
            try:
                self.fixture.set_scenario(name)
            except ValueError as exc:
                self._json(400, {"error": str(exc)})
                return
            self._json(200, {"scenario": name})
            return
        if path == "/v1/state":
            self._json(200, self.fixture.state())
            return
        if path == "/v1/task-view":
            self._json(200, self.fixture.task_view())
            return
        if path == "/v1/control":
            self._json(200, self.fixture.direct_control_snapshot())
            return
        if path == "/v1/auto-stop":
            self._json(200, {"runtime_id": RUNTIME_ID,
                "revision": self.fixture.output_stop_revision,
                "available": True, "enabled": self.fixture.output_stop_enabled,
                "runout_g": self.fixture.output_stop_runout_g,
                "delay_ms": self.fixture.output_stop_delay_ms,
                "settings_persistence":
                    "stored across restarts; defaults used when no record exists",
                "settings_persistence_state": "valid",
                "state": "armed" if self.fixture.output_stop_enabled else "disabled",
                "requests": []})
            return
        if path == "/v1/auto-flow":
            self._json(200, self.fixture.target_flow_status(
                self.fixture.task_view()))
            return
        if path == "/v1/wake":
            self._json(200, {"configured": self.fixture.wake_configured,
                "method": "POST", "state": "idle", "last_result": None})
            return
        if path == "/v1/recipes":
            if query.get("runtime_id", [None])[0] != RUNTIME_ID:
                self._json(409, {"error": {"code": "stale_runtime"}})
                return
            try:
                status, result = self.fixture.recipe_read(query)
            except (ValueError, TypeError) as exc:
                self._json(400, {"error": {"code": "invalid_recipe_query", "message": str(exc)}})
                return
            self._json(status, result)
            return
        if path.startswith("/v1/recipes/jobs/"):
            if query.get("runtime_id", [None])[0] != RUNTIME_ID:
                self._json(409, {"error": {"code": "stale_runtime"}})
                return
            try:
                job = self.fixture.native_recipe_jobs[int(path.rsplit("/", 1)[1])]
            except (ValueError, KeyError):
                self._json(404, {"error": {"code": "job_expired"}})
                return
            self._json(200, job)
            return
        if path.startswith("/v1/workspace/jobs/"):
            if not self._authorized():
                return
            try:
                job_id = int(path.rsplit("/", 1)[1])
                value = self.fixture.workspace_jobs[job_id]
            except (ValueError, KeyError):
                self._json(404, {"error": {"code": "job_expired"}})
                return
            self._json(200, value)
            return
        if path.startswith("/v1/workspace/requests/"):
            if not self._authorized():
                return
            request_id = path.rsplit("/", 1)[1]
            job_id = self.fixture.workspace_requests.get(request_id)
            job = self.fixture.workspace_jobs.get(job_id)
            self._json(200, {"status": "recorded", "request_id": request_id,
                "job": job} if job else {"status": "unknown", "request_id": request_id})
            return
        if path == "/v1/config":
            self._json(200, {"runtime_id": RUNTIME_ID, "revision": 1,
                "available": False, "enabled": False, "active": False,
                "phase": "disabled", "settings": {}})
            return
        if path == "/v1/logs":
            self._json(200, {"files": []})
            return
        if path == "/v1/shots":
            try:
                offset = int(query.get("offset", ["0"])[0])
                limit = int(query.get("limit", ["8"])[0])
            except ValueError:
                self._json(400, {"error": "invalid page"})
                return
            if offset < 0 or limit < 1 or limit > 8:
                self._json(400, {"error": "shot page bounds exceeded"})
                return
            items = [self.fixture.shot()][offset:offset + limit]
            self._json(200, {"offset": offset, "next_offset": offset + len(items),
                             "eof": offset + len(items) >= 1, "items": items})
            return
        if path == "/v1/shots/" + SHOT_ID + "/recording":
            self._json(200, {"shot": self.fixture.shot(),
                             "samples": self.fixture.shot_samples(), "error": None})
            return
        match = re.fullmatch(r"/v1/shots/([^/]+)/scale-events", path)
        if match:
            try:
                offset = int(query.get("offset", ["0"])[0])
                limit = int(query.get("limit", [str(MAX_EVENT_PAGE)])[0])
            except ValueError:
                self._json(400, {"error": "invalid page"})
                return
            if offset < 0 or limit < 1 or limit > MAX_EVENT_PAGE:
                self._json(400, {"error": "scale event page bounds exceeded"})
                return
            events = self.fixture.scale_events()
            items = events[offset:offset + limit]
            self._json(200, {"offset": offset, "next_offset": offset + len(items),
                             "eof": offset + len(items) >= len(events), "items": items})
            return
        match = re.fullmatch(r"/v1/scale/requests/([A-Za-z0-9_-]{1,96})", path)
        if match:
            if set(query) != {"client_id", "runtime_id"} or \
                    query.get("runtime_id", [""])[0] != RUNTIME_ID:
                self._json(400, {"error": {"code": "invalid_request"}})
                return
            client_id = query.get("client_id", [""])[0]
            request_id = match.group(1)
            for receipt in reversed(self.fixture.receipts):
                if receipt.get("client_id") == client_id and receipt.get("request_id") == request_id:
                    self._json(200, receipt)
                    return
            self._json(200, {"state": "not_found", "client_id": client_id,
                             "request_id": request_id})
            return
        super().do_GET()

    def do_POST(self):
        path = urlsplit(self.path).path
        if path == "/v1/control":
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if length < 1 or length > MAX_BODY_BYTES:
                    raise ValueError("direct control body limit exceeded")
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                if not isinstance(body, dict):
                    raise ValueError("direct control request must be an object")
                result = self.fixture.execute_direct_control(body)
            except ValueError as exc:
                message = str(exc)
                code = "request_id_conflict" if message == "request_id_conflict" else \
                    "invalid_direct_control"
                self._json(409 if code == "request_id_conflict" else 400,
                    {"error": {"code": code, "message": message}})
                return
            self._json(200, result)
            return
        if path == "/v1/task-view/actions":
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if length < 1 or length > MAX_BODY_BYTES:
                    raise ValueError("task action body limit exceeded")
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                if not isinstance(body, dict) or body.get("runtime_id") != RUNTIME_ID:
                    raise ValueError("invalid task action")
                action = body.get("action")
                allowed = {"left", "right", "up", "down", "center"}
                if action == "override":
                    if type(body.get("enabled")) is not bool:
                        raise ValueError("invalid override action")
                elif action == "pump_strength_override":
                    if type(body.get("percent")) is not int or \
                            not 0 <= body["percent"] <= 100 or \
                            not ((isinstance(body.get("expected_shot_id"), str) and
                                body.get("expected_idle_generation") is None) or
                                (body.get("expected_shot_id") is None and
                                type(body.get("expected_idle_generation")) is int)):
                        raise ValueError("invalid pump strength action")
                elif action == "pump_strength_reset":
                    if not ((isinstance(body.get("expected_shot_id"), str) and
                            body.get("expected_idle_generation") is None) or
                            (body.get("expected_shot_id") is None and
                            type(body.get("expected_idle_generation")) is int)):
                        raise ValueError("invalid pump strength reset")
                elif action == "select_recipe":
                    if not isinstance(body.get("recipe_id"), str) or \
                            not isinstance(body.get("revision"), int):
                        raise ValueError("invalid recipe action")
                elif action not in allowed:
                    raise ValueError("invalid task action")
                result = self.fixture.execute_task_action(body)
            except (ValueError, TypeError, json.JSONDecodeError) as exc:
                self._json(400, {"error": {"code": "invalid_task_action", "message": str(exc)}})
                return
            self._json(200, result)
            return
        if path == "/v1/wake":
            try:
                body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))))
                if set(body) != {"runtime_id", "request_id"} or body["runtime_id"] != RUNTIME_ID:
                    raise ValueError("invalid wake request")
            except (ValueError, TypeError, json.JSONDecodeError) as exc:
                self._json(400, {"error": {"code": "invalid_wake_request", "message": str(exc)}})
                return
            self.fixture.actions.append({"action": "wake", "request_id": body["request_id"]})
            self._json(202, {"state": "queued", "request_id": body["request_id"]})
            return
        if path == "/v1/auto-stop":
            try:
                body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))))
                expected = {"runtime_id", "client_id", "request_id",
                    "expected_revision", "enabled"}
                allowed = expected | {"runout_g", "delay_ms"}
                if not expected.issubset(body) or not set(body).issubset(allowed) or \
                        body["runtime_id"] != RUNTIME_ID:
                    raise ValueError("invalid stop policy request")
            except (ValueError, TypeError, json.JSONDecodeError) as exc:
                self._json(400, {"error": {"code": "invalid_output_stop_request",
                    "message": str(exc)}})
                return
            self.fixture.output_stop_enabled = body["enabled"] is True
            self.fixture.output_stop_runout_g = body.get(
                "runout_g", self.fixture.output_stop_runout_g)
            self.fixture.output_stop_delay_ms = body.get(
                "delay_ms", self.fixture.output_stop_delay_ms)
            self.fixture.output_stop_revision += 1
            self._json(200, {"runtime_id": RUNTIME_ID,
                "revision": self.fixture.output_stop_revision, "available": True,
                "enabled": self.fixture.output_stop_enabled,
                "runout_g": self.fixture.output_stop_runout_g,
                "delay_ms": self.fixture.output_stop_delay_ms,
                "settings_persistence":
                    "stored across restarts; defaults used when no record exists",
                "settings_persistence_state": "valid",
                "state": "armed" if self.fixture.output_stop_enabled else "disabled",
                "requests": [{"request_id": body["request_id"],
                    "client_id": body["client_id"], "state": "accepted"}]})
            return
        if path == "/v1/auto-flow":
            try:
                body = json.loads(self.rfile.read(int(
                    self.headers.get("Content-Length", "0"))))
                expected = {"runtime_id", "client_id", "request_id",
                    "expected_revision", "settings"}
                if not isinstance(body, dict) or set(body) != expected or \
                        body["runtime_id"] != RUNTIME_ID or \
                        isinstance(body["expected_revision"], bool) or \
                        not isinstance(body["expected_revision"], int):
                    raise ValueError("invalid target-flow request")
            except (ValueError, TypeError, KeyError, json.JSONDecodeError) as exc:
                self._json(400, {"error": {"code": "invalid_target_flow_request",
                    "message": str(exc)}})
                return
            try:
                settings = _normalize_target_flow_settings(body["settings"])
            except (TypeError, ValueError) as exc:
                self._json(400, {"error": {"code":
                    "invalid_target_flow_settings",
                    "message": str(exc)}})
                return
            fingerprint = (body["runtime_id"], body["expected_revision"],
                           tuple(sorted(settings.items())))
            for old in self.fixture.target_flow_requests:
                if old["client_id"] == body["client_id"] and \
                        old["request_id"] == body["request_id"]:
                    if old["fingerprint"] != fingerprint:
                        self._json(409, {"error": {"code": "request_id_conflict"}})
                        return
                    result = self.fixture.target_flow_status(
                        self.fixture.task_view())
                    result["duplicate"] = True
                    result["request_id"] = body["request_id"]
                    result["result"] = {"state": old["state"]}
                    self._json(200, result)
                    return
            if body["expected_revision"] != self.fixture.target_flow_revision:
                self._json(409, {"error": {"code": "stale_revision"}})
                return
            self.fixture.target_flow_settings = settings
            self.fixture.target_flow_enabled = settings["enabled"]
            self.fixture.target_flow_delay_ms = settings["delay_ms"]
            if not settings["enabled"]:
                self.fixture.target_flow_shot_enabled = False
            self.fixture.target_flow_revision += 1
            self.fixture.target_flow_storage["target_flow_settings"] = dict(
                settings)
            self.fixture.target_flow_persistence_state = "valid"
            record = {"client_id": body["client_id"],
                "request_id": body["request_id"], "fingerprint": fingerprint,
                "state": "saved"}
            self.fixture.target_flow_requests.append(record)
            self.fixture.target_flow_requests = \
                self.fixture.target_flow_requests[-16:]
            result = self.fixture.target_flow_status(self.fixture.task_view())
            result["request_id"] = body["request_id"]
            result["result"] = {"state": "saved",
                                 "native_state": "accepted"}
            self._json(200, result)
            return
        if path == "/v1/recipes":
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if not 0 < length <= MAX_RECIPE_BODY_BYTES:
                    raise ValueError("recipe body limit exceeded")
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                receipt = self.fixture.submit_recipe(body)
            except (ValueError, TypeError, KeyError) as exc:
                self._json(400, {"error": {"code": "invalid_recipe_request",
                    "message": str(exc)}})
                return
            self._json(202, receipt)
            return
        if path == "/v1/workspace/requests":
            if not self._authorized():
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if length < 1 or length > 32768:
                    raise ValueError("workspace body limit exceeded")
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                if not isinstance(body, dict) or body.get("expected_runtime") != RUNTIME_ID:
                    raise ValueError("invalid workspace request")
                receipt = self.fixture.submit_workspace(body["request_id"], body["code"])
            except (ValueError, TypeError, KeyError, json.JSONDecodeError) as exc:
                self._json(400, {"error": {"code": "invalid_workspace_request", "message": str(exc)}})
                return
            self._json(202, receipt)
            return
        if path != "/v1/scale/actions":
            self.send_error(404)
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if length < 1 or length > MAX_BODY_BYTES:
                raise ValueError("scale action body limit exceeded")
            body = json.loads(self.rfile.read(length).decode("utf-8"))
            if not isinstance(body, dict):
                raise ValueError("scale action must be an object")
            action = body.get("action")
            fields = {"runtime_id", "client_id", "request_id", "action"}
            if action == "select":
                fields.update(("candidate_id", "scan_generation"))
            if not isinstance(body, dict) or set(body) != fields or \
                    body.get("runtime_id") != RUNTIME_ID or \
                    not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", body.get("client_id", "")) or \
                    not re.fullmatch(r"[A-Za-z0-9_-]{1,96}", body.get("request_id", "")) or \
                    action not in ("start", "scan", "select", "tare"):
                raise ValueError("invalid typed scale action")
        except (ValueError, TypeError, json.JSONDecodeError) as exc:
            self._json(400, {"error": {"code": "invalid_request", "message": str(exc)}})
            return
        fingerprint = (action, body.get("candidate_id"), body.get("scan_generation"))
        for old in self.fixture.receipts:
            if old["client_id"] == body["client_id"] and old["request_id"] == body["request_id"]:
                if old["fingerprint"] != fingerprint:
                    self._json(409, {"error": {"code": "request_id_conflict"}})
                    return
                self._json(200, {key: value for key, value in old.items()
                                 if key != "fingerprint"} | {"duplicate": True})
                return
        try:
            result = self.fixture.execute_action(body)
        except ValueError as exc:
            self._json(409, {"error": {"code": "stale_candidate", "message": str(exc)}})
            return
        self.fixture.actions.append({key: body[key] for key in body})
        receipt = {"state": "completed", "runtime_id": body["runtime_id"],
            "client_id": body["client_id"], "request_id": body["request_id"],
            "action": action, "result": result, "fingerprint": fingerprint}
        self.fixture.receipts.append(receipt)
        del self.fixture.receipts[:-16]
        self._json(200, {key: value for key, value in receipt.items()
                         if key != "fingerprint"})

    def do_PUT(self):
        if urlsplit(self.path).path != "/v1/wake":
            self.send_error(404)
            return
        try:
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))))
            if set(body) != {"method", "url"} or body.get("method") != "POST" or \
                    not isinstance(body.get("url"), str) or \
                    not body["url"].startswith("http://"):
                raise ValueError("invalid local wake configuration")
        except (ValueError, TypeError, json.JSONDecodeError) as exc:
            self._json(400, {"error": {"code": "invalid_wake_config", "message": str(exc)}})
            return
        self.fixture.wake_configured = bool(body["url"])
        self.fixture.actions.append({"action": "wake-config", "configured": self.fixture.wake_configured})
        self._json(200, {"configured": self.fixture.wake_configured,
            "method": "POST", "state": "idle"})


def create_server(host="127.0.0.1", port=8765):
    if host not in ("127.0.0.1", "localhost"):
        raise ValueError("scale UI fixture binds to loopback only")
    server = ThreadingHTTPServer((host, port), ScaleUIFixtureHandler)
    server.fixture_state = FixtureState()
    return server


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()
    server = create_server(args.host, args.port)
    print("Serving production dashboard fixture at http://%s:%d/" % server.server_address)
    print("Scenario controls: http://%s:%d/__fixture/scenario?name=<scenario>" %
          server.server_address)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
