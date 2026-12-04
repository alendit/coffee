"""Recipe, pump, and shot storage APIs."""

try:
    from .native_transport_core import (
        MAX_LOG_PAGE_BYTES,
        MAX_RECIPE_PAGE,
        MAX_SHOT_PAGE,
        MAX_SHOT_PRESSURE_EVENT_PAGE,
        MAX_SHOT_RECORDING_COLUMNS_PAGE,
        MAX_SHOT_RECORDING_JOB_BYTES,
        MAX_SHOT_RECORDING_PAGE,
        MAX_SHOT_SAMPLE_PAGE,
        MAX_SHOT_SCALE_EVENT_PAGE,
        NativeTransportError
    )
except ImportError:
    from native_transport_core import (
        MAX_LOG_PAGE_BYTES,
        MAX_RECIPE_PAGE,
        MAX_SHOT_PAGE,
        MAX_SHOT_PRESSURE_EVENT_PAGE,
        MAX_SHOT_RECORDING_COLUMNS_PAGE,
        MAX_SHOT_RECORDING_JOB_BYTES,
        MAX_SHOT_RECORDING_PAGE,
        MAX_SHOT_SAMPLE_PAGE,
        MAX_SHOT_SCALE_EVENT_PAGE,
        NativeTransportError
    )

import math

try:
    from .recipe_profiles import prepare_profile, MAX_PROFILE_BYTES
except ImportError:
    from recipe_profiles import prepare_profile, MAX_PROFILE_BYTES

try:
    import ujson as _json
except ImportError:
    import json as _json

class _NativeTransportRecipesMixin:
    @staticmethod
    def _recipe_id(recipe_id):
        if not isinstance(recipe_id, str) or not 1 <= len(recipe_id) <= 32 or \
                any(character not in "abcdefghijklmnopqrstuvwxyz0123456789-_"
                    for character in recipe_id):
            raise NativeTransportError("invalid_recipe_id",
                                       "recipe id must use lowercase letters, digits, - or _")
        return recipe_id

    @staticmethod
    def _recipe_text(value, field, maximum):
        if not isinstance(value, str) or not 1 <= len(value) < maximum or \
                any(ord(character) < 32 or ord(character) == 127
                    for character in value):
            raise NativeTransportError("invalid_recipe_field",
                                       "%s must be nonempty bounded text" % field)
        return value

    @staticmethod
    def _recipe_number(value, field, minimum, maximum):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not math.isfinite(float(value)) or \
                not minimum <= float(value) <= maximum:
            raise NativeTransportError("invalid_recipe_field",
                                       "%s is outside its valid range" % field)
        return float(value)

    @classmethod
    def _recipe_fields(cls, name, coffee_kind, coffee_beans,
                       coffee_weight_g, grind_number, grind_letter,
                       target_time_s, target_output_g,
                       target_temperature_c=None,
                       pump_strength_percent=100,
                       preinfusion_enabled=False,
                       preinfusion_start_percent=30,
                       preinfusion_target_pressure_mbar=3000,
                       bloom_duration_s=5.0,
                       pressurized_bloom_duration_s=0.0):
        name = cls._recipe_text(name, "name", 65)
        coffee_kind = cls._recipe_text(coffee_kind, "coffee_kind", 33)
        coffee_beans = cls._recipe_text(coffee_beans, "coffee_beans", 129)
        coffee_weight_g = cls._recipe_number(coffee_weight_g,
            "coffee_weight_g", 0.001, 100.0)
        if isinstance(grind_number, bool) or not isinstance(grind_number, int) or \
                not 1 <= grind_number <= 31:
            raise NativeTransportError("invalid_recipe_field",
                                       "grind_number must be from 1 to 31")
        if not isinstance(grind_letter, str) or len(grind_letter) != 1 or \
                grind_letter not in "ABCDEFGHI":
            raise NativeTransportError("invalid_recipe_field",
                                       "grind_letter must be A through I")
        target_time_s = cls._recipe_number(target_time_s, "target_time_s",
                                           0.001, 600.0)
        target_output_g = cls._recipe_number(target_output_g,
            "target_output_g", 0.001, 2000.0)
        if target_temperature_c is None:
            target_temperature_c = 0.0
        else:
            target_temperature_c = cls._recipe_number(
                target_temperature_c, "target_temperature_c", 0.0, 150.0)
        if isinstance(pump_strength_percent, bool) or \
                not isinstance(pump_strength_percent, int) or \
                not 0 <= pump_strength_percent <= 100:
            raise NativeTransportError("invalid_recipe_field",
                                       "pump_strength_percent must be an integer from 0 to 100")
        if not isinstance(preinfusion_enabled, bool):
            raise NativeTransportError("invalid_recipe_field",
                                       "preinfusion_enabled must be a boolean")
        if isinstance(preinfusion_start_percent, bool) or \
                not isinstance(preinfusion_start_percent, int) or \
                not 1 <= preinfusion_start_percent <= 100:
            raise NativeTransportError("invalid_recipe_field",
                                       "preinfusion_start_percent must be from 1 to 100")
        if isinstance(preinfusion_target_pressure_mbar, bool) or \
                not isinstance(preinfusion_target_pressure_mbar, int) or \
                not 100 <= preinfusion_target_pressure_mbar <= 11000:
            raise NativeTransportError("invalid_recipe_field",
                "preinfusion_target_pressure_mbar must be from 100 to 11000")
        bloom_duration_s = cls._recipe_number(bloom_duration_s,
            "bloom_duration_s", 0.1, 30.0)
        pressurized_bloom_duration_s = cls._recipe_number(
            pressurized_bloom_duration_s, "pressurized_bloom_duration_s",
            0.0, 30.0)
        return (name, coffee_kind, coffee_beans, coffee_weight_g,
                grind_number, grind_letter, target_time_s, target_output_g,
                target_temperature_c, pump_strength_percent,
                preinfusion_enabled, preinfusion_start_percent,
                preinfusion_target_pressure_mbar, bloom_duration_s,
                pressurized_bloom_duration_s)

    @staticmethod
    def _positive_job(job_id, operation):
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0:
            raise NativeTransportError("shot_request_failed",
                                       "%s returned an invalid job id" % operation)
        return {"job_id": job_id, "state": "queued"}

    def recipe_selected(self):
        try:
            value = self._require_driver().recipe_selected()
            return _json.loads(value)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("recipe_selection_unavailable", str(exc))

    def shot_live_recipe(self):
        try:
            value = self._require_driver().shot_live_recipe()
            if value is None:
                return None
            if isinstance(value, bytes):
                value = value.decode("utf-8")
            return _json.loads(value)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("shot_live_recipe_unavailable", str(exc))

    def pump_strength_status(self):
        try:
            value = self._require_driver().pump_strength_status()
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("pump_strength_status_unavailable", str(exc))
        if not isinstance(value, dict):
            raise NativeTransportError("pump_strength_status_invalid",
                                       "native pump strength status is not a mapping")
        return dict(value)

    def pressure_status(self):
        try:
            value = self._require_driver().pressure_status()
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("pressure_status_unavailable", str(exc))
        if not isinstance(value, dict):
            raise NativeTransportError("pressure_status_invalid",
                                       "native pressure status is not a mapping")
        return dict(value)

    def pump_interface_select(self, mode, expected_idle_generation):
        if mode not in ("uart", "i2c"):
            raise NativeTransportError("invalid_pump_interface",
                                       "mode must be uart or i2c")
        if isinstance(expected_idle_generation, bool) or \
                not isinstance(expected_idle_generation, int) or \
                not 1 <= expected_idle_generation <= 0xffffffff:
            raise NativeTransportError("invalid_idle_generation",
                                       "a positive idle generation is required")
        try:
            accepted = self._require_driver().pump_interface_select(
                mode, expected_idle_generation)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("pump_interface_select_failed", str(exc))
        if accepted is not True:
            raise NativeTransportError("pump_interface_busy",
                "pump interface changes require the current idle generation")
        return True

    def pump_flow_shot_fit(self, shot_id, revision):
        return self._require_driver().pump_flow_shot_fit(shot_id, revision)

    def pump_flow_learning_commit(self, shot_id, revision, learning):
        values = (1, learning["independent_observations"],
            learning["delay_observations"], learning["completed_shots"],
            learning["delay_ms"], learning["mean_drive_exponent"],
            learning["mean_pressure_coefficient_per_bar"],
            learning["covariance_nn"], learning["covariance_nk"],
            learning["covariance_kk"]) + tuple(learning["delay_log_evidence"])
        return self._require_driver().pump_flow_learning_commit(
            shot_id, revision, values)

    def pump_flow_configure(self, settings, expected_revision,
                            learning_state=None):
        names = {"enabled", "delay_ms", "drive_exponent",
                 "pressure_coefficient_per_bar",
                 "delay_learning_rate", "log_flow_observation_noise_sd",
                 "learning_window_shots",
                 "max_pressure_mbar", "handoff_pressure_mbar",
                 "flow_curve_cg_s",
                 "pressure_curve_mbar"}
        if not isinstance(settings, dict) or set(settings) != names:
            raise NativeTransportError("invalid_target_flow_settings",
                                       "target-flow settings are invalid")
        enabled = settings["enabled"]
        delay_ms = settings["delay_ms"]
        if type(enabled) is not bool:
            raise NativeTransportError("invalid_enabled",
                                       "enabled must be a boolean")
        if isinstance(delay_ms, bool) or not isinstance(delay_ms, int) or \
                not 0 <= delay_ms <= 5000:
            raise NativeTransportError("invalid_target_flow_settings",
                                       "delay_ms must be an integer from 0 to 5000")
        limits = {
            "drive_exponent": (0.1, 10.0),
            "pressure_coefficient_per_bar": (0.0, 2.0),
            "delay_learning_rate": (0.0, 1.0),
            "log_flow_observation_noise_sd": (0.005, 1.0),
            "learning_window_shots": (1, 10),
        }
        normalized = {"enabled": enabled, "delay_ms": delay_ms}
        for name, (minimum, maximum) in limits.items():
            value = settings[name]
            if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                    not minimum <= value <= maximum or \
                    not math.isfinite(float(value)):
                raise NativeTransportError("invalid_target_flow_settings",
                                           "%s is out of range" % name)
            normalized[name] = float(value)
        if type(settings.get("learning_window_shots")) is not int:
            raise NativeTransportError("invalid_target_flow_settings",
                                       "learning window must be an integer")
        normalized["learning_window_shots"] = settings["learning_window_shots"]
        max_pressure_mbar = settings["max_pressure_mbar"]
        if isinstance(max_pressure_mbar, bool) or \
                not isinstance(max_pressure_mbar, int) or \
                not 1000 <= max_pressure_mbar <= 12000:
            raise NativeTransportError("invalid_target_flow_settings",
                                       "max_pressure_mbar is out of range")
        normalized["max_pressure_mbar"] = max_pressure_mbar
        handoff_pressure_mbar = settings["handoff_pressure_mbar"]
        if isinstance(handoff_pressure_mbar, bool) or \
                not isinstance(handoff_pressure_mbar, int) or \
                not 500 <= handoff_pressure_mbar <= 12000:
            raise NativeTransportError("invalid_target_flow_settings",
                "handoff_pressure_mbar is out of range")
        normalized["handoff_pressure_mbar"] = handoff_pressure_mbar
        for name, maximum in (("flow_curve_cg_s", 2000),
                              ("pressure_curve_mbar", 12000)):
            values = settings[name]
            if not isinstance(values, (list, tuple)) or len(values) not in (0, 10):
                raise NativeTransportError("invalid_target_flow_settings",
                    "%s must contain zero or ten points" % name)
            points = []
            for value in values:
                if isinstance(value, bool) or not isinstance(value, int) or \
                        not 0 <= value <= maximum:
                    raise NativeTransportError("invalid_target_flow_settings",
                        "%s contains an invalid measurement" % name)
                points.append(value)
            normalized[name] = points
        native_learning = None
        if learning_state is not None:
            learning_names = {
                "valid", "independent_observations", "delay_observations",
                "completed_shots", "delay_ms", "mean_drive_exponent",
                "mean_pressure_coefficient_per_bar", "covariance_nn",
                "covariance_nk", "covariance_kk", "delay_log_evidence"}
            if not isinstance(learning_state, dict) or \
                    set(learning_state) != learning_names:
                raise NativeTransportError("invalid_target_flow_learning_state",
                    "target-flow posterior is invalid")
            valid = learning_state["valid"]
            if type(valid) is not bool or not valid:
                raise NativeTransportError("invalid_target_flow_learning_state",
                    "target-flow posterior must be valid")
            counts = []
            for name in ("independent_observations", "delay_observations",
                         "completed_shots"):
                value = learning_state[name]
                if isinstance(value, bool) or not isinstance(value, int) or \
                        not 0 <= value <= 0xffffffff:
                    raise NativeTransportError("invalid_target_flow_learning_state",
                        "%s is out of range" % name)
                counts.append(value)
            delay = learning_state["delay_ms"]
            if isinstance(delay, bool) or not isinstance(delay, int) or \
                    not 0 <= delay <= 5000:
                raise NativeTransportError("invalid_target_flow_learning_state",
                    "posterior delay is out of range")
            means = []
            for name, minimum, maximum in (
                    ("mean_drive_exponent", 0.1, 10.0),
                    ("mean_pressure_coefficient_per_bar", 0.0, 2.0)):
                value = learning_state[name]
                if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                        not minimum <= value <= maximum or \
                        not math.isfinite(float(value)):
                    raise NativeTransportError("invalid_target_flow_learning_state",
                        "%s is out of range" % name)
                means.append(float(value))
            covariance = []
            for name in ("covariance_nn", "covariance_nk", "covariance_kk"):
                value = learning_state[name]
                if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                        not math.isfinite(float(value)):
                    raise NativeTransportError("invalid_target_flow_learning_state",
                        "%s is invalid" % name)
                covariance.append(float(value))
            if covariance[0] <= 0.0 or covariance[2] <= 0.0 or \
                    covariance[0] * covariance[2] - covariance[1] ** 2 < -1e-5 or \
                    covariance[0] > 100.0 or covariance[2] > 4.0:
                raise NativeTransportError("invalid_target_flow_learning_state",
                    "posterior covariance is invalid")
            scores = learning_state["delay_log_evidence"]
            if not isinstance(scores, (list, tuple)) or len(scores) != 21:
                raise NativeTransportError("invalid_target_flow_learning_state",
                    "delay evidence must contain 21 candidates")
            normalized_scores = []
            for value in scores:
                if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                        not math.isfinite(float(value)) or not -32.0 <= value <= 0.0001:
                    raise NativeTransportError("invalid_target_flow_learning_state",
                        "delay evidence is out of range")
                normalized_scores.append(float(value))
            if delay != normalized["delay_ms"] or \
                    abs(means[0] - normalized["drive_exponent"]) > 0.0001 or \
                    abs(means[1] - normalized["pressure_coefficient_per_bar"]) > 0.0001:
                raise NativeTransportError("invalid_target_flow_learning_state",
                    "posterior does not match flow settings")
            native_learning = (1, counts[0], counts[1], counts[2], delay,
                means[0], means[1], covariance[0], covariance[1],
                covariance[2]) + tuple(normalized_scores)
        if isinstance(expected_revision, bool) or \
                not isinstance(expected_revision, int) or \
                not 0 <= expected_revision <= 0x7ffffffe:
            raise NativeTransportError("invalid_revision",
                                       "expected_revision is invalid")
        try:
            accepted = self._require_driver().pump_flow_configure(
                normalized["enabled"], normalized["delay_ms"],
                normalized["drive_exponent"],
                normalized["pressure_coefficient_per_bar"],
                normalized["delay_learning_rate"],
                normalized["log_flow_observation_noise_sd"],
                normalized["learning_window_shots"],
                normalized["max_pressure_mbar"],
                normalized["handoff_pressure_mbar"],
                normalized["flow_curve_cg_s"],
                normalized["pressure_curve_mbar"], expected_revision,
                native_learning)
        except NativeTransportError:
            raise
        except Exception as exc:
            message = str(exc)
            code = "stale_revision" if "stale_revision" in message else \
                "flow_revision_exhausted" if "flow_revision_exhausted" in message else \
                "pump_flow_update_failed"
            raise NativeTransportError(code, message)
        if accepted is not True:
            raise NativeTransportError("pump_flow_update_rejected",
                                       "controller did not accept target-flow settings")
        return True

    def pump_strength_override(self, percent, expected_shot_id=None,
                               expected_idle_generation=None):
        if isinstance(percent, bool) or not isinstance(percent, int) or \
                not 0 <= percent <= 100:
            raise NativeTransportError("invalid_pump_strength",
                                       "percent must be an integer from 0 to 100")
        shot_id, idle_generation = self._pump_strength_scope(
            expected_shot_id, expected_idle_generation)
        try:
            accepted = self._require_driver().pump_strength_override(
                percent, shot_id, idle_generation)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("pump_strength_override_failed", str(exc))
        if accepted is not True:
            raise NativeTransportError("pump_strength_override_rejected",
                                       "controller did not accept the scoped override")
        return True

    def pump_strength_reset(self, expected_shot_id=None,
                            expected_idle_generation=None):
        shot_id, idle_generation = self._pump_strength_scope(
            expected_shot_id, expected_idle_generation)
        try:
            accepted = self._require_driver().pump_strength_reset(
                shot_id, idle_generation)
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("pump_strength_reset_failed", str(exc))
        if accepted is not True:
            raise NativeTransportError("pump_strength_reset_rejected",
                                       "controller did not accept the scoped reset")
        return True

    def recipe_page(self, offset=0, limit=MAX_RECIPE_PAGE,
                    include_archived=False, include_drafts=False):
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or not 1 <= limit <= MAX_RECIPE_PAGE or \
                not isinstance(include_archived, bool) or not isinstance(include_drafts, bool):
            raise NativeTransportError("invalid_recipe_page",
                                       "recipe page bounds are invalid")
        args = (offset, limit, include_archived)
        if include_drafts:
            args += (True,)
        return self._submit_shot_request("recipe_page", *args)

    def recipe_detail(self, recipe_id, revision=0):
        recipe_id = self._recipe_id(recipe_id)
        if isinstance(revision, bool) or not isinstance(revision, int) or \
                not 0 <= revision <= 0xffffffff:
            raise NativeTransportError("invalid_recipe_revision",
                                       "revision must be zero or a positive integer")
        return self._submit_shot_request("recipe_detail", recipe_id, revision)

    def recipe_profile_save(self, recipe_id, revision, name, coffee_weight_g,
                            target_output_g, target_time_s, target_temperature_c, profile):
        recipe_id = self._recipe_id(recipe_id)
        if type(revision) is not int or not 0 <= revision <= 0xffffffff:
            raise NativeTransportError("invalid_recipe_revision", "Invalid recipe revision")
        name = self._recipe_text(name, "name", 65)
        if len(name.encode("utf-8")) > 64:
            raise NativeTransportError("invalid_recipe_field", "Name exceeds 64 UTF-8 bytes")
        quantities = (
            (coffee_weight_g, "coffee_weight_g", 0.001, 100.0),
            (target_output_g, "target_output_g", 0.001, 2000.0),
            (target_time_s, "target_time_s", 0.001, 600.0),
            (target_temperature_c, "target_temperature_c", 1.0, 150.0),
        )
        summary = tuple(None if value is None else self._recipe_number(
            value, field, minimum, maximum) for value, field, minimum, maximum in quantities)
        try:
            kind, program = prepare_profile(profile)
            document = _json.dumps(profile)
            if len(document.encode("utf-8")) > MAX_PROFILE_BYTES:
                raise ValueError("Recipe profile exceeds the stored detail size")
        except (TypeError, ValueError, OverflowError) as error:
            raise NativeTransportError("invalid_recipe_profile", str(error))
        return self._submit_shot_request("recipe_profile_save", recipe_id, revision,
            name, *summary, kind, program, document)

    def recipe_create(self, recipe_id, name, coffee_kind, coffee_beans,
                      coffee_weight_g, grind_number, grind_letter,
                      target_time_s, target_output_g,
                      target_temperature_c=None, pump_strength_percent=100,
                      preinfusion_enabled=False,
                      preinfusion_start_percent=30,
                      preinfusion_target_pressure_mbar=3000,
                      bloom_duration_s=5.0,
                      pressurized_bloom_duration_s=0.0):
        recipe_id = self._recipe_id(recipe_id)
        fields = self._recipe_fields(name, coffee_kind, coffee_beans,
            coffee_weight_g, grind_number, grind_letter, target_time_s,
            target_output_g, target_temperature_c, pump_strength_percent,
            preinfusion_enabled, preinfusion_start_percent,
            preinfusion_target_pressure_mbar, bloom_duration_s,
            pressurized_bloom_duration_s)
        return self._submit_shot_request("recipe_create", recipe_id, *fields)

    def recipe_revise(self, recipe_id, expected_revision, name, coffee_kind,
                      coffee_beans, coffee_weight_g, grind_number,
                      grind_letter, target_time_s, target_output_g,
                      target_temperature_c=None, pump_strength_percent=100,
                      preinfusion_enabled=False,
                      preinfusion_start_percent=30,
                      preinfusion_target_pressure_mbar=3000,
                      bloom_duration_s=5.0,
                      pressurized_bloom_duration_s=0.0):
        recipe_id = self._recipe_id(recipe_id)
        if isinstance(expected_revision, bool) or \
                not isinstance(expected_revision, int) or \
                not 1 <= expected_revision <= 0xffffffff:
            raise NativeTransportError("invalid_recipe_revision",
                                       "expected_revision must be positive")
        fields = self._recipe_fields(name, coffee_kind, coffee_beans,
            coffee_weight_g, grind_number, grind_letter, target_time_s,
            target_output_g, target_temperature_c, pump_strength_percent,
            preinfusion_enabled, preinfusion_start_percent,
            preinfusion_target_pressure_mbar, bloom_duration_s,
            pressurized_bloom_duration_s)
        return self._submit_shot_request("recipe_revise", recipe_id,
                                         expected_revision, *fields)

    def recipe_archive(self, recipe_id, expected_revision):
        recipe_id = self._recipe_id(recipe_id)
        if recipe_id == "unspecified" or isinstance(expected_revision, bool) or \
                not isinstance(expected_revision, int) or \
                not 1 <= expected_revision <= 0xffffffff:
            raise NativeTransportError("invalid_recipe_archive",
                                       "archive requires an ordinary recipe and revision")
        return self._submit_shot_request("recipe_archive", recipe_id,
                                         expected_revision)

    def recipe_select(self, recipe_id, revision):
        recipe_id = self._recipe_id(recipe_id)
        if isinstance(revision, bool) or not isinstance(revision, int) or \
                not 1 <= revision <= 0xffffffff:
            raise NativeTransportError("invalid_recipe_revision",
                                       "selected revision must be positive")
        return self._submit_shot_request("recipe_select", recipe_id, revision)

    def shot_page(self, offset=0, limit=MAX_SHOT_PAGE):
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or not 1 <= limit <= MAX_SHOT_PAGE:
            raise NativeTransportError("invalid_shot_page",
                                       "shot page bounds are invalid")
        return self._submit_shot_request("shot_page", offset, limit)

    def shot_statistics_page(self, from_utc_us, to_utc_us,
                             snapshot_rowid=None, before_start_utc_us=None,
                             before_id=None, limit=MAX_SHOT_PAGE):
        maximum = 0x7fffffffffffffff
        if isinstance(from_utc_us, bool) or not isinstance(from_utc_us, int) or \
                isinstance(to_utc_us, bool) or not isinstance(to_utc_us, int) or \
                not 0 <= from_utc_us < to_utc_us <= maximum or \
                isinstance(limit, bool) or not isinstance(limit, int) or \
                not 1 <= limit <= MAX_SHOT_PAGE:
            raise NativeTransportError("invalid_shot_statistics_page",
                                       "statistics range or page size is invalid")
        if snapshot_rowid is not None and (isinstance(snapshot_rowid, bool) or \
                not isinstance(snapshot_rowid, int) or \
                not 0 <= snapshot_rowid <= maximum):
            raise NativeTransportError("invalid_shot_statistics_page",
                                       "statistics snapshot is invalid")
        has_cursor = before_start_utc_us is not None or before_id is not None
        if has_cursor:
            if snapshot_rowid is None or \
                    before_start_utc_us is None or before_id is None or \
                    isinstance(before_start_utc_us, bool) or \
                    not isinstance(before_start_utc_us, int) or \
                    not from_utc_us <= before_start_utc_us < to_utc_us:
                raise NativeTransportError("invalid_shot_statistics_page",
                                           "statistics cursor is invalid")
            before_id = self._recipe_id(before_id)
        return self._submit_shot_request(
            "shot_statistics_page", str(from_utc_us), str(to_utc_us),
            None if snapshot_rowid is None else str(snapshot_rowid),
            None if before_start_utc_us is None else str(before_start_utc_us),
            before_id, limit)

    def shot_detail(self, shot_id):
        return self._submit_shot_request("shot_detail", self._recipe_id(shot_id))

    def shot_review(self, shot_id, *fields):
        return self._submit_shot_request("shot_review", self._recipe_id(shot_id), *fields)

    def shot_samples(self, shot_id, offset=0, limit=MAX_SHOT_SAMPLE_PAGE):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or \
                not 1 <= limit <= MAX_SHOT_SAMPLE_PAGE:
            raise NativeTransportError("invalid_shot_sample_page",
                                       "sample page bounds are invalid")
        return self._submit_shot_request("shot_samples", shot_id, offset, limit)

    def shot_scale_events(self, shot_id, offset=0,
                          limit=MAX_SHOT_SCALE_EVENT_PAGE):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or \
                not 1 <= limit <= MAX_SHOT_SCALE_EVENT_PAGE:
            raise NativeTransportError("invalid_shot_scale_event_page",
                                       "scale event page bounds are invalid")
        return self._submit_shot_request("shot_scale_events", shot_id,
                                         offset, limit)

    def shot_pressure_events(self, shot_id, offset=0,
                             limit=MAX_SHOT_PRESSURE_EVENT_PAGE):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or \
                not 1 <= limit <= MAX_SHOT_PRESSURE_EVENT_PAGE:
            raise NativeTransportError("invalid_shot_pressure_event_page",
                                       "pressure event page bounds are invalid")
        return self._submit_shot_request("shot_pressure_events", shot_id,
                                         offset, limit)

    def shot_recording_samples(self, shot_id, offset=0,
                               limit=MAX_SHOT_RECORDING_PAGE,
                               columns=False, thermal=False):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or \
                type(columns) is not bool or not 1 <= limit <= (
                    MAX_SHOT_RECORDING_COLUMNS_PAGE if columns else
                    MAX_SHOT_RECORDING_PAGE):
            raise NativeTransportError("invalid_recording_sample_page",
                                       "recording sample page bounds are invalid")
        args = (shot_id, offset, limit, True, True) if thermal else \
            (shot_id, offset, limit, True) if columns else \
            (shot_id, offset, limit)
        return self._submit_shot_request("recording_samples", *args)

    def shot_recording_scale_events(self, shot_id, offset=0,
                                    limit=MAX_SHOT_RECORDING_PAGE,
                                    columns=False):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or \
                type(columns) is not bool or not 1 <= limit <= (
                    MAX_SHOT_RECORDING_COLUMNS_PAGE if columns else
                    MAX_SHOT_RECORDING_PAGE):
            raise NativeTransportError("invalid_recording_scale_event_page",
                                       "recording scale event page bounds are invalid")
        args = (shot_id, offset, limit, True) if columns else \
            (shot_id, offset, limit)
        return self._submit_shot_request("recording_scale_events", *args)

    def shot_recording_pressure_events(self, shot_id, offset=0,
                                       limit=MAX_SHOT_RECORDING_PAGE,
                                       columns=False):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or \
                type(columns) is not bool or not 1 <= limit <= (
                    MAX_SHOT_RECORDING_COLUMNS_PAGE if columns else
                    MAX_SHOT_RECORDING_PAGE):
            raise NativeTransportError("invalid_recording_pressure_event_page",
                                       "recording pressure event page bounds are invalid")
        args = (shot_id, offset, limit, True) if columns else \
            (shot_id, offset, limit)
        return self._submit_shot_request("recording_pressure_events", *args)

    def shot_flow_debug_page(self, shot_id, offset=0, limit=4):
        shot_id = self._recipe_id(shot_id)
        if isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset <= 100000 or isinstance(limit, bool) or \
                not isinstance(limit, int) or not 1 <= limit <= 4:
            raise NativeTransportError("invalid_flow_debug_page",
                                       "flow debug page bounds are invalid")
        return self._submit_shot_request("shot_flow_debug_page", shot_id,
                                         offset, limit)

    def stop_learning_update(self, profile_key, shot_id, target_cg,
                              final_yield_cg):
        if not isinstance(profile_key, str) or not profile_key or \
                len(profile_key) >= 192 or not isinstance(shot_id, str) or \
                not shot_id or len(shot_id) >= 64:
            raise NativeTransportError("invalid_stop_learning_identity",
                                       "stop learning identity is invalid")
        if isinstance(target_cg, bool) or not isinstance(target_cg, int) or \
                not 1 <= target_cg <= 1000000 or \
                isinstance(final_yield_cg, bool) or \
                not isinstance(final_yield_cg, int) or \
                not 0 <= final_yield_cg <= 1000000:
            raise NativeTransportError("invalid_stop_learning_yield",
                                       "stop learning yield is invalid")
        try:
            job_id = self._require_driver().stop_learning_update(
                profile_key, shot_id, target_cg, final_yield_cg)
        except Exception as exc:
            raise NativeTransportError("stop_learning_update_failed", str(exc))
        return self._positive_job(job_id, "stop_learning_update")

    def stop_learning_reset(self, profile_key=None):
        if profile_key is not None and (
                not isinstance(profile_key, str) or
                len(profile_key) >= 192):
            raise NativeTransportError("invalid_stop_learning_identity",
                                       "stop learning profile is invalid")
        try:
            job_id = self._require_driver().stop_learning_reset(profile_key)
        except Exception as exc:
            raise NativeTransportError("stop_learning_reset_failed", str(exc))
        return self._positive_job(job_id, "stop_learning_reset")

    def stop_learning_status(self):
        try:
            value = dict(self._require_driver().stop_learning_status())
        except Exception as exc:
            raise NativeTransportError("stop_learning_status_failed", str(exc))
        fields = ("loaded", "pending", "available", "revision", "correction_cg",
                  "profile_key", "last_trained_shot_id", "error")
        if any(key not in value for key in fields):
            raise NativeTransportError("invalid_stop_learning_status",
                                       "native stop learning status is incomplete")
        return {key: value[key] for key in fields}

    def stop_learning_completion(self, sequence):
        if isinstance(sequence, bool) or not isinstance(sequence, int) or \
                not 1 <= sequence <= 0xffffffff:
            raise NativeTransportError("invalid_stop_learning_completion",
                                       "completion sequence is invalid")
        try:
            value = self._require_driver().stop_learning_completion(sequence)
        except Exception as exc:
            raise NativeTransportError("stop_learning_completion_failed",
                                       str(exc))
        if value is None:
            return None
        if not isinstance(value, dict):
            raise NativeTransportError("invalid_stop_learning_completion",
                                       "native completion summary is invalid")
        fields = ("sequence", "shot_id", "recipe_identity_hash",
                  "recipe_revision",
                  "terminal_status",
                  "scale_tail_reason", "has_final_yield", "final_yield_cg",
                  "quality_flags", "scale_quality_flags", "scale_generation",
                  "scale_address_type", "scale_address", "machine_end_us",
                  "tail_end_us")
        if any(key not in value for key in fields):
            raise NativeTransportError("invalid_stop_learning_completion",
                                       "native completion summary is incomplete")
        return {key: value[key] for key in fields}

    def temperature_learning_reset(self, profile_key=None):
        if profile_key is not None and (
                not isinstance(profile_key, str) or
                len(profile_key) >= 192):
            raise NativeTransportError("invalid_temperature_learning_profile",
                                       "temperature profile key is invalid")
        try:
            reset = getattr(self._require_driver(),
                            "temperature_learning_reset", None)
            if not callable(reset):
                raise RuntimeError("native temperature learning reset unavailable")
            job_id = reset(profile_key)
        except Exception as exc:
            raise NativeTransportError(
                "temperature_learning_reset_failed", str(exc))
        return self._positive_job(job_id, "temperature_learning_reset")

    def shot_health(self):
        value = self.data_status()
        return {key: value.get(key) for key in (
            "shot_store_state", "shot_store_error", "shot_queue_depth",
            "shot_queue_high_water", "shot_queue_dropped",
            "shot_admission_dropped", "shot_loss_generation",
            "scale_input_capacity",
            "scale_input_depth", "scale_input_high_water",
            "scale_input_dropped", "scale_pending_capacity",
            "scale_pending_depth", "scale_pending_high_water",
            "scale_pending_dropped")}

    def shot_live_summary(self):
        value = self.data_status()
        keys = (
            "shot_live_phase", "shot_live_id", "shot_live_scale_eligible",
            "shot_live_has_machine_end", "shot_live_start_monotonic_us",
            "shot_live_machine_end_us", "shot_live_has_cup_onset",
            "shot_live_cup_onset_us", "shot_live_has_bloom_start_us",
            "shot_live_bloom_start_us", "shot_live_has_bloom_end_us",
            "shot_live_bloom_end_us",
            "shot_live_has_normal_brew_start_us",
            "shot_live_normal_brew_start_us",
            "shot_live_preinfusion_failure_reason",
            "shot_live_preinfusion_stop_request_failed",
            "shot_live_has_last_weight_delta",
            "shot_live_last_weight_delta_cg", "shot_live_scale_quality_flags",
            "shot_live_scale_tail_reason", "shot_live_scale_policy_revision",
            "shot_live_tail_deadline_us",
        )
        return {key[10:]: value.get(key) for key in keys}

    def stop_input_snapshot(self):
        """Read one lifecycle-fenced native observation for output-stop policy."""
        driver = self._require_driver()
        getter = getattr(driver, "stop_input_snapshot", None)
        if not callable(getter):
            return None
        try:
            value = getter()
        except Exception as exc:
            raise NativeTransportError("native_stop_input_failed", str(exc))
        if value is None:
            return None
        if not isinstance(value, dict):
            raise NativeTransportError("invalid_native_stop_input",
                                       "native stop input is not a mapping")
        if value.get("ready") is False:
            diagnostic = ("run_generation", "lifecycle_epoch",
                          "publication_generation", "telemetry_gap_generation",
                          "admission_us", "read_us")
            if all(key in value for key in diagnostic):
                return value
            raise NativeTransportError("invalid_native_stop_input",
                                       "native stop diagnostic is incomplete")
        required = (
            "run_generation", "lifecycle_epoch", "publication_generation",
            "telemetry_gap_generation", "admission_us", "read_us", "ready",
            "gicar_known", "steam_mode_known", "steam_mode",
            "lcc_known", "timer_known", "timer_state",
            "brew_button", "brew_button_rx_us", "brew_rise_rx_us",
            "steam_button", "steam_button_rx_us",
            "hot_water_button", "hot_water_button_rx_us",
            "last_gicar_rx_us", "last_lcc_rx_us", "shot_phase", "shot_id",
            "shot_completed_sequence", "shot_recipe_identity_hash",
            "shot_recipe_revision",
            "shot_start_us", "shot_scale_eligible", "shot_has_delta",
            "shot_delta_cg", "shot_scale_quality_flags", "target_valid",
            "target_output_g", "scale_sample_valid", "scale_address_type",
            "scale_address", "scale_generation", "scale_sequence",
            "scale_received_us",
        )
        if any(key not in value for key in required):
            raise NativeTransportError("invalid_native_stop_input",
                                       "native stop input is incomplete")
        return value

    def brew_status(self):
        return self._require_driver().brew_status()

    def brew_output_stop(self, enabled, shot_id, run_generation, lifecycle_epoch,
                         runout_cg, delay_ms, learned_correction_cg,
                         scale_generation, connection_generation,
                         target_cg, timeout_ms=5000):
        return self._require_driver().brew_output_stop(
            enabled, shot_id, run_generation, lifecycle_epoch, runout_cg,
            delay_ms, learned_correction_cg, scale_generation,
            connection_generation, target_cg, timeout_ms)

    def brew_weight_stop(self, session_id, shot_id, run_generation,
                         lifecycle_epoch, timeout_ms=5000):
        if not isinstance(session_id, str) or not session_id or \
                not isinstance(shot_id, str) or not shot_id or \
                type(run_generation) is not int or run_generation <= 0 or \
                type(lifecycle_epoch) is not int or lifecycle_epoch <= 0 or \
                type(timeout_ms) is not int or not 1 <= timeout_ms <= 30000:
            raise NativeTransportError("invalid_brew_weight_stop",
                                       "weight-stop identity is invalid")
        try:
            result = self._require_driver().brew_weight_stop(
                session_id, shot_id, run_generation, lifecycle_epoch,
                timeout_ms)
        except Exception as exc:
            raise NativeTransportError("brew_weight_stop_failed", str(exc))
        if not isinstance(result, dict):
            raise NativeTransportError("invalid_brew_weight_stop_result",
                                       "native weight-stop result is invalid")
        return result

    def _submit_shot_request(self, operation, *args):
        try:
            method = getattr(self._require_driver(), operation)
            job_id = method(*args)
        except Exception as exc:
            raise NativeTransportError("shot_request_failed", str(exc))
        return self._positive_job(job_id, operation)

    def shot_job(self, job_id):
        receipt = self.job(job_id)
        if receipt.get("kind") in ("recipe", "shot"):
            try:
                payload = receipt.get("bytes", b"")
                length = receipt.get("length", 0)
                if receipt.get("state") == "completed" and \
                        length > len(payload):
                    result = bytearray()
                    while len(result) < length:
                        chunk = self._require_driver().job_payload(job_id, len(result))
                        if not chunk or len(result) + len(chunk) > length:
                            raise ValueError("Recipe detail payload is incomplete")
                        result.extend(chunk)
                    payload = result
                if payload:
                    if isinstance(payload, (bytes, bytearray)):
                        payload = payload.decode("utf-8")
                    receipt["value"] = _json.loads(payload)
            except Exception as exc:
                raise NativeTransportError("invalid_shot_job_result", str(exc))
        return receipt

    def shot_recording_job(self, job_id):
        """Read recording-page metadata without decoding or copying its full payload."""
        receipt = self.job(job_id)
        if receipt.get("kind") != "shot":
            raise NativeTransportError("invalid_recording_job_result",
                                       "recording page has the wrong job kind")
        if receipt.get("state") != "completed":
            return receipt
        length = receipt.get("length")
        if isinstance(length, bool) or not isinstance(length, int) or \
                not 0 <= length <= MAX_SHOT_RECORDING_JOB_BYTES:
            raise NativeTransportError("invalid_recording_job_result",
                                       "recording page exceeds its result bound")
        inline_payload = receipt.get("bytes")
        if not isinstance(inline_payload, bytes) or \
                len(inline_payload) not in (0, length) or \
                len(inline_payload) > MAX_LOG_PAGE_BYTES:
            raise NativeTransportError("invalid_recording_job_result",
                                       "recording page inline metadata is invalid")
        return receipt

    def shot_recording_job_payload(self, job_id, offset):
        if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0 or \
                isinstance(offset, bool) or not isinstance(offset, int) or \
                not 0 <= offset < MAX_SHOT_RECORDING_JOB_BYTES:
            raise NativeTransportError("invalid_recording_job_payload",
                                       "recording payload range is invalid")
        try:
            payload = self._require_driver().job_payload(job_id, offset)
        except Exception as exc:
            raise NativeTransportError("recording_job_payload_failed", str(exc))
        if not isinstance(payload, bytes) or not 1 <= len(payload) <= MAX_LOG_PAGE_BYTES:
            raise NativeTransportError("invalid_recording_job_payload",
                                       "recording payload chunk is invalid")
        return payload
