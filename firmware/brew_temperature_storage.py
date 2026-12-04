"""Versioned NVS storage and record codecs for brew temperature."""
import math
try:
    import ujson as _json
except ImportError:
    import json as _json
try:
    from . import flow_learning
except ImportError:
    import flow_learning

try:
    from .brew_temperature_config import (
        BrewTemperatureStorageError,
        DEFAULT_DISPLAY_ROTATION,
        DEFAULT_GRAPH_MASK,
        DEFAULT_SETTINGS,
        DEFAULT_TARGET_FLOW_SETTINGS,
        DISPLAY_ROTATION_COUNT,
        DISPLAY_ROTATION_KEY,
        ENABLED_PREFERENCE_KEY,
        GRAPH_MASK_BITS,
        GRAPH_MASK_KEY,
        LEGACY_GRAPH_MASK_KEY,
        LEGACY_TARGET_KEY,
        MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES,
        MAX_SETTINGS_BLOB_BYTES,
        DEFAULT_DISPLAY_SLEEP_SETTINGS,
        MAX_TARGET_FLOW_LEARNING_BLOB_BYTES,
        MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES,
        OUTPUT_STOP_SETTINGS_BLOB_KEY,
        OUTPUT_STOP_SETTINGS_VERSION,
        OUTPUT_STOP_SETTINGS_VERSION_KEY,
        PREHEAT_ENABLED_PREFERENCE_KEY,
        SETTINGS_BLOB_KEY,
        SETTINGS_VERSION,
        SETTINGS_VERSION_KEY,
        STEAM_ENABLED_PREFERENCE_KEY,
        TARGET_FLOW_ARCHIVE_BLOB_KEY,
        TARGET_FLOW_LEARNING_BLOB_KEY,
        TARGET_FLOW_LEARNING_VERSION,
        TARGET_FLOW_LEARNING_VERSION_KEY,
        TARGET_FLOW_SETTINGS_BLOB_KEY,
        TARGET_FLOW_SETTINGS_VERSION,
        TARGET_FLOW_SETTINGS_VERSION_KEY,
        validate_settings
    )
except ImportError:
    from brew_temperature_config import (
        BrewTemperatureStorageError,
        DEFAULT_DISPLAY_ROTATION,
        DEFAULT_GRAPH_MASK,
        DEFAULT_SETTINGS,
        DEFAULT_TARGET_FLOW_SETTINGS,
        DISPLAY_ROTATION_COUNT,
        DISPLAY_ROTATION_KEY,
        ENABLED_PREFERENCE_KEY,
        GRAPH_MASK_BITS,
        GRAPH_MASK_KEY,
        LEGACY_GRAPH_MASK_KEY,
        LEGACY_TARGET_KEY,
        MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES,
        MAX_SETTINGS_BLOB_BYTES,
        DEFAULT_DISPLAY_SLEEP_SETTINGS,
        MAX_TARGET_FLOW_LEARNING_BLOB_BYTES,
        MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES,
        OUTPUT_STOP_SETTINGS_BLOB_KEY,
        OUTPUT_STOP_SETTINGS_VERSION,
        OUTPUT_STOP_SETTINGS_VERSION_KEY,
        PREHEAT_ENABLED_PREFERENCE_KEY,
        SETTINGS_BLOB_KEY,
        SETTINGS_VERSION,
        SETTINGS_VERSION_KEY,
        STEAM_ENABLED_PREFERENCE_KEY,
        TARGET_FLOW_ARCHIVE_BLOB_KEY,
        TARGET_FLOW_LEARNING_BLOB_KEY,
        TARGET_FLOW_LEARNING_VERSION,
        TARGET_FLOW_LEARNING_VERSION_KEY,
        TARGET_FLOW_SETTINGS_BLOB_KEY,
        TARGET_FLOW_SETTINGS_VERSION,
        TARGET_FLOW_SETTINGS_VERSION_KEY,
        validate_settings
    )


class NVSConfigStorage:
    """One versioned JSON blob in the shared `coffee` namespace.

    The small integer version key is a presence/type marker only. It lets this
    owner distinguish an absent record from a partial or wrong-type record.
    """

    def __init__(self, nvs_factory=None):
        self._nvs_factory = nvs_factory

    def _new_handle(self):
        if self._nvs_factory is not None:
            return self._nvs_factory()
        import esp32
        return esp32.NVS("coffee")

    @staticmethod
    def _blob(handle, key, capacity=MAX_SETTINGS_BLOB_BYTES):
        buffer = bytearray(capacity)
        length = handle.get_blob(key, buffer)
        if isinstance(length, bool) or not isinstance(length, int) or \
                length <= 0 or length > len(buffer):
            raise ValueError("NVS settings blob length is invalid")
        return bytes(buffer[:length])

    def _classify_without_version(self, handle):
        try:
            self._blob(handle, SETTINGS_BLOB_KEY)
            return {"state": "corrupt", "reason": "settings blob has no version marker"}
        except OSError:
            try:
                handle.get_i32(SETTINGS_BLOB_KEY)
                return {"state": "corrupt", "reason": "settings blob key has integer type"}
            except OSError:
                return {"state": "absent"}
        except Exception as exc:
            return {"state": "corrupt", "reason": type(exc).__name__}

    def load_record(self):
        handle = self._new_handle()
        try:
            version = handle.get_i32(SETTINGS_VERSION_KEY)
        except OSError:
            try:
                self._blob(handle, SETTINGS_VERSION_KEY)
                return {"state": "corrupt", "reason": "version marker has blob type"}
            except OSError:
                return self._classify_without_version(handle)
            except Exception as exc:
                return {"state": "corrupt", "reason": type(exc).__name__}
        except Exception as exc:
            return {"state": "corrupt", "reason": type(exc).__name__}
        if isinstance(version, bool) or not isinstance(version, int) or \
                version not in (1, 2, 3, 4, 5, 6, SETTINGS_VERSION):
            return {"state": "corrupt", "reason": "unsupported settings version"}
        try:
            blob = self._blob(handle, SETTINGS_BLOB_KEY)
            record = decode_record(blob, version)
        except Exception as exc:
            return {"state": "corrupt", "reason": type(exc).__name__}
        return {"state": "valid", "record": record, "blob": blob}

    def read_legacy_target(self):
        try:
            value = self._new_handle().get_i32(LEGACY_TARGET_KEY)
        except OSError:
            return None
        except Exception:
            return None
        if isinstance(value, bool) or not isinstance(value, int) or \
                not 0 <= value <= 1500:
            return None
        return value / 10.0

    def load_enabled_preference(self):
        return self._load_boolean_preference(ENABLED_PREFERENCE_KEY, True)

    def load_steam_enabled_preference(self):
        return self._load_boolean_preference(STEAM_ENABLED_PREFERENCE_KEY, False)

    def load_preheat_enabled_preference(self):
        return self._load_boolean_preference(PREHEAT_ENABLED_PREFERENCE_KEY, False)

    def _load_boolean_preference(self, key, default):
        handle = self._new_handle()
        try:
            value = handle.get_i32(key)
        except OSError:
            try:
                handle.get_blob(key, bytearray(4))
                return {"state": "corrupt", "error": "invalid_preference_type"}
            except OSError:
                return {"state": "absent", "enabled": default}
        except Exception as exc:
            return {"state": "corrupt", "error": type(exc).__name__}
        if isinstance(value, bool) or not isinstance(value, int) or value not in (0, 1):
            return {"state": "corrupt", "error": "invalid_preference"}
        return {"state": "valid", "enabled": bool(value)}

    def save_enabled_preference(self, enabled):
        return self._save_boolean_preference(ENABLED_PREFERENCE_KEY, enabled)

    def save_steam_enabled_preference(self, enabled):
        return self._save_boolean_preference(STEAM_ENABLED_PREFERENCE_KEY, enabled)

    def save_preheat_enabled_preference(self, enabled):
        return self._save_boolean_preference(PREHEAT_ENABLED_PREFERENCE_KEY,
                                             enabled)

    def _save_boolean_preference(self, key, enabled):
        if type(enabled) is not bool:
            raise BrewTemperatureStorageError(
                "invalid_enabled_preference", "enabled must be boolean")
        try:
            handle = self._new_handle()
            handle.set_i32(key, 1 if enabled else 0)
            handle.commit()
        except Exception as exc:
            current = self._load_boolean_preference(key, False)
            if current.get("state") == "valid" and \
                    current.get("enabled") is enabled:
                return {"state": "saved", "reconciled": True}
            raise BrewTemperatureStorageError(
                "enabled_preference_write_failed", type(exc).__name__, True)
        current = self._load_boolean_preference(key, False)
        if current.get("state") != "valid" or current.get("enabled") is not enabled:
            raise BrewTemperatureStorageError(
                "enabled_preference_readback_mismatch",
                "enabled preference did not read back", True)
        return {"state": "saved"}

    def load_graph_mask(self):
        """Read the five-line mask and migrate the prior all-lines choice once."""
        handle = self._new_handle()

        def read_key(key, allowed_bits):
            try:
                mask = handle.get_i32(key)
            except OSError:
                try:
                    handle.get_blob(key, bytearray(16))
                    return {"state": "corrupt", "mask": DEFAULT_GRAPH_MASK,
                            "error": "invalid_graph_mask_type"}
                except OSError:
                    return {"state": "absent", "mask": DEFAULT_GRAPH_MASK}
                except Exception as exc:
                    return {"state": "unavailable", "mask": DEFAULT_GRAPH_MASK,
                            "error": type(exc).__name__}
            except Exception as exc:
                return {"state": "unavailable", "mask": DEFAULT_GRAPH_MASK,
                        "error": type(exc).__name__}
            if isinstance(mask, bool) or not isinstance(mask, int) or \
                    mask < 0 or mask & ~allowed_bits:
                return {"state": "corrupt", "mask": DEFAULT_GRAPH_MASK,
                        "error": "invalid_graph_mask"}
            return {"state": "valid", "mask": mask}

        current = read_key(GRAPH_MASK_KEY, GRAPH_MASK_BITS)
        if current.get("state") != "absent":
            return current
        legacy = read_key(LEGACY_GRAPH_MASK_KEY, 0x0f)
        if legacy.get("state") != "valid":
            return legacy
        migrated = DEFAULT_GRAPH_MASK if legacy["mask"] == 0x0f else legacy["mask"]
        try:
            handle.set_i32(GRAPH_MASK_KEY, migrated)
            handle.commit()
            if handle.get_i32(GRAPH_MASK_KEY) != migrated:
                raise OSError("graph mask migration readback mismatch")
        except Exception as exc:
            return {"state": "unavailable", "mask": legacy["mask"],
                    "error": "graph_mask_migration_" + type(exc).__name__}
        return {"state": "valid", "mask": migrated, "migrated": True}

    def save_graph_mask(self, mask):
        """Write and read back the graph mask, reconciling a lost commit reply."""
        if isinstance(mask, bool) or not isinstance(mask, int) or \
                mask < 0 or mask & ~GRAPH_MASK_BITS:
            raise BrewTemperatureStorageError(
                "invalid_graph_mask", "graph mask must be an integer from 0 to 31")
        before = self.load_graph_mask()
        write_error = None
        try:
            handle = self._new_handle()
            handle.set_i32(GRAPH_MASK_KEY, mask)
            handle.commit()
        except Exception as exc:
            write_error = type(exc).__name__
        after = self.load_graph_mask()
        if after.get("state") == "valid" and after.get("mask") == mask:
            return {"state": "saved", "reconciled": write_error is not None}
        unchanged = before.get("state") in ("absent", "valid", "corrupt") and \
            before.get("state") == after.get("state") and \
            before.get("mask", DEFAULT_GRAPH_MASK) == \
                after.get("mask", DEFAULT_GRAPH_MASK) and \
            before.get("error") == after.get("error")
        if unchanged:
            raise BrewTemperatureStorageError(
                "graph_mask_write_failed",
                write_error or "graph mask did not change", False)
        return {"state": "unknown", "readback": after,
                "error": write_error or "graph mask did not read back"}

    def load_display_rotation(self):
        """Read the independent quarter-turn display preference."""
        handle = self._new_handle()
        try:
            value = handle.get_i32(DISPLAY_ROTATION_KEY)
        except OSError:
            try:
                handle.get_blob(DISPLAY_ROTATION_KEY, bytearray(4))
                return {"state": "corrupt", "rotation": DEFAULT_DISPLAY_ROTATION,
                        "error": "invalid_display_rotation_type"}
            except OSError:
                return {"state": "absent", "rotation": DEFAULT_DISPLAY_ROTATION}
            except Exception as exc:
                return {"state": "unavailable",
                        "rotation": DEFAULT_DISPLAY_ROTATION,
                        "error": type(exc).__name__}
        except Exception as exc:
            return {"state": "unavailable", "rotation": DEFAULT_DISPLAY_ROTATION,
                    "error": type(exc).__name__}
        if isinstance(value, bool) or not isinstance(value, int) or \
                not 0 <= value < DISPLAY_ROTATION_COUNT:
            return {"state": "corrupt", "rotation": DEFAULT_DISPLAY_ROTATION,
                    "error": "invalid_display_rotation"}
        return {"state": "valid", "rotation": value}

    def save_display_rotation(self, rotation):
        """Persist and read back orientation, reconciling an uncertain commit."""
        if isinstance(rotation, bool) or not isinstance(rotation, int) or \
                not 0 <= rotation < DISPLAY_ROTATION_COUNT:
            raise BrewTemperatureStorageError(
                "invalid_display_rotation", "rotation must be an integer from 0 to 3")
        before = self.load_display_rotation()
        write_error = None
        try:
            handle = self._new_handle()
            handle.set_i32(DISPLAY_ROTATION_KEY, rotation)
            handle.commit()
        except Exception as exc:
            write_error = type(exc).__name__
        after = self.load_display_rotation()
        if after.get("state") == "valid" and after.get("rotation") == rotation:
            return {"state": "saved", "reconciled": write_error is not None}
        unchanged = before.get("state") in ("absent", "valid", "corrupt") and \
            before.get("state") == after.get("state") and \
            before.get("rotation", DEFAULT_DISPLAY_ROTATION) == \
                after.get("rotation", DEFAULT_DISPLAY_ROTATION) and \
            before.get("error") == after.get("error")
        if unchanged:
            raise BrewTemperatureStorageError(
                "display_rotation_write_failed",
                write_error or "display rotation did not read back", False)
        return {"state": "unknown", "readback": after,
                "error": write_error or "display rotation did not read back"}

    @staticmethod
    def _normalize_output_stop_settings(settings):
        if not isinstance(settings, dict) or set(settings) != {
                "enabled", "runout_cg", "delay_ms"}:
            raise ValueError("output-stop settings are invalid")
        enabled = settings.get("enabled")
        runout_cg = settings.get("runout_cg")
        delay_ms = settings.get("delay_ms")
        if type(enabled) is not bool or isinstance(runout_cg, bool) or \
                not isinstance(runout_cg, int) or not 0 <= runout_cg <= 1000 or \
                runout_cg % 10 != 0 or isinstance(delay_ms, bool) or \
                not isinstance(delay_ms, int) or not 0 <= delay_ms <= 5000:
            raise ValueError("output-stop settings are out of range")
        return {"enabled": enabled, "runout_cg": runout_cg,
                "delay_ms": delay_ms}

    def load_output_stop_settings(self):
        """Read one atomic, independently versioned output-stop record."""
        handle = self._new_handle()
        try:
            version = handle.get_i32(OUTPUT_STOP_SETTINGS_VERSION_KEY)
        except OSError:
            try:
                self._blob(handle, OUTPUT_STOP_SETTINGS_VERSION_KEY)
                return {"state": "corrupt", "error": "invalid_version_type"}
            except OSError:
                pass
            except Exception as exc:
                return {"state": "corrupt", "error": type(exc).__name__}
            try:
                self._blob(handle, OUTPUT_STOP_SETTINGS_BLOB_KEY)
                return {"state": "corrupt", "error": "missing_version_marker"}
            except OSError:
                try:
                    handle.get_i32(OUTPUT_STOP_SETTINGS_BLOB_KEY)
                    return {"state": "corrupt", "error": "invalid_blob_type"}
                except OSError:
                    return {"state": "absent"}
                except Exception as exc:
                    return {"state": "corrupt", "error": type(exc).__name__}
            except Exception as exc:
                return {"state": "corrupt", "error": type(exc).__name__}
        except Exception as exc:
            return {"state": "unavailable", "error": type(exc).__name__}
        if version != OUTPUT_STOP_SETTINGS_VERSION:
            return {"state": "corrupt", "error": "unsupported_version"}
        try:
            blob = self._blob(handle, OUTPUT_STOP_SETTINGS_BLOB_KEY)
            if len(blob) > MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES:
                raise ValueError("output-stop settings blob is too large")
            record = _json.loads(blob.decode("utf-8"))
            if not isinstance(record, dict) or \
                    type(record.get("version")) is not int or \
                    record.get("version") != OUTPUT_STOP_SETTINGS_VERSION:
                raise ValueError("output-stop settings version is invalid")
            settings = self._normalize_output_stop_settings({
                "enabled": record.get("enabled"),
                "runout_cg": record.get("runout_cg"),
                "delay_ms": record.get("delay_ms"),
            })
        except Exception as exc:
            return {"state": "corrupt", "error": type(exc).__name__}
        return {"state": "valid", "settings": settings, "blob": blob}

    def save_output_stop_settings(self, settings):
        """Save and read back one bounded output-stop record without replay."""
        settings = self._normalize_output_stop_settings(settings)
        record = {"version": OUTPUT_STOP_SETTINGS_VERSION}
        record.update(settings)
        blob = _json.dumps(record).encode("utf-8")
        if len(blob) > MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES:
            raise BrewTemperatureStorageError(
                "output_stop_settings_too_large", "output-stop settings are too large")
        before = self.load_output_stop_settings()
        write_error = None
        try:
            handle = self._new_handle()
            handle.set_blob(OUTPUT_STOP_SETTINGS_BLOB_KEY, blob)
            handle.set_i32(OUTPUT_STOP_SETTINGS_VERSION_KEY,
                           OUTPUT_STOP_SETTINGS_VERSION)
            handle.commit()
        except Exception as exc:
            write_error = type(exc).__name__
        after = self.load_output_stop_settings()
        if after.get("state") == "valid" and \
                after.get("settings") == settings:
            return {"state": "saved", "reconciled": write_error is not None}
        unchanged = before.get("state") in ("absent", "valid", "corrupt") and \
            before.get("state") == after.get("state") and \
            before.get("settings") == after.get("settings") and \
            before.get("error") == after.get("error")
        if unchanged:
            raise BrewTemperatureStorageError(
                "output_stop_settings_write_failed",
                write_error or "output-stop settings did not change", False)
        raise BrewTemperatureStorageError(
            "output_stop_settings_outcome_unknown",
            write_error or "output-stop settings did not read back", True)

    @staticmethod
    def _normalize_target_flow_settings(settings):
        if not isinstance(settings, dict) or set(settings) != set(
                DEFAULT_TARGET_FLOW_SETTINGS):
            raise ValueError("target-flow settings are invalid")
        enabled = settings.get("enabled")
        delay_ms = settings.get("delay_ms")
        if type(enabled) is not bool or isinstance(delay_ms, bool) or \
                not isinstance(delay_ms, int) or not 0 <= delay_ms <= 5000:
            raise ValueError("target-flow settings are out of range")
        result = {"enabled": enabled, "delay_ms": delay_ms}
        limits = {
            "drive_exponent": (0.1, 10.0),
            "pressure_coefficient_per_bar": (0.0, 2.0),
            "delay_learning_rate": (0.0, 1.0),
            "log_flow_observation_noise_sd": (0.005, 1.0),
            "learning_window_shots": (1, 10),
        }
        for name, (minimum, maximum) in limits.items():
            value = settings.get(name)
            if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                    not minimum <= value <= maximum or not math.isfinite(value):
                raise ValueError("target-flow setting %s is out of range" % name)
            result[name] = float(value)
        window = settings.get("learning_window_shots")
        if type(window) is not int:
            raise ValueError("learning_window_shots must be an integer")
        result["learning_window_shots"] = window
        max_pressure_mbar = settings.get("max_pressure_mbar")
        if isinstance(max_pressure_mbar, bool) or \
                not isinstance(max_pressure_mbar, int) or \
                not 1000 <= max_pressure_mbar <= 12000:
            raise ValueError("target-flow max_pressure_mbar is out of range")
        result["max_pressure_mbar"] = max_pressure_mbar
        handoff_pressure_mbar = settings.get("handoff_pressure_mbar")
        if isinstance(handoff_pressure_mbar, bool) or \
                not isinstance(handoff_pressure_mbar, int) or \
                not 500 <= handoff_pressure_mbar <= 12000:
            raise ValueError("target-flow handoff_pressure_mbar is out of range")
        result["handoff_pressure_mbar"] = handoff_pressure_mbar
        for name, maximum in (("flow_curve_cg_s", 2000),
                              ("pressure_curve_mbar", 12000)):
            values = settings.get(name)
            if not isinstance(values, (tuple, list)) or len(values) not in (0, 10):
                raise ValueError("%s must contain zero or ten points" % name)
            normalized = []
            for value in values:
                if isinstance(value, bool) or not isinstance(value, int) or \
                        not 0 <= value <= maximum:
                    raise ValueError("%s contains an invalid measurement" % name)
                normalized.append(value)
            result[name] = normalized
        return result

    @staticmethod
    def _default_target_flow_learning_state(settings):
        return {"valid": True, "independent_observations": 0,
                "delay_observations": 0, "completed_shots": 0,
                "delay_ms": settings["delay_ms"],
                "mean_drive_exponent": settings["drive_exponent"],
                "mean_pressure_coefficient_per_bar":
                    settings["pressure_coefficient_per_bar"],
                "covariance_nn": 4.0, "covariance_nk": 0.0,
                "covariance_kk": 0.25,
                "delay_log_evidence": [0.0] * 21}

    @staticmethod
    def _normalize_target_flow_learning_state(learning, settings):
        if not isinstance(learning, dict) or learning.get("valid") is not True:
            raise ValueError("target-flow posterior is invalid")
        result = {"valid": True}
        for name in ("independent_observations", "delay_observations",
                     "completed_shots"):
            value = learning.get(name)
            if isinstance(value, bool) or not isinstance(value, int) or \
                    not 0 <= value <= 0xffffffff:
                raise ValueError("target-flow posterior count is invalid")
            result[name] = value
        delay = learning.get("delay_ms")
        if isinstance(delay, bool) or not isinstance(delay, int) or \
                not 0 <= delay <= 5000:
            raise ValueError("target-flow posterior delay is invalid")
        result["delay_ms"] = delay
        limits = {"mean_drive_exponent": (0.1, 10.0),
                  "mean_pressure_coefficient_per_bar": (0.0, 2.0),
                  "covariance_nn": (0.000001, 100.0),
                  "covariance_nk": (-20.0, 20.0),
                  "covariance_kk": (0.000001, 4.0)}
        for name, (minimum, maximum) in limits.items():
            value = learning.get(name)
            if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                    not minimum <= value <= maximum or not math.isfinite(value):
                raise ValueError("target-flow posterior covariance is invalid")
            result[name] = float(value)
        if result["covariance_nn"] * result["covariance_kk"] - \
                result["covariance_nk"] ** 2 < -1e-5:
            raise ValueError("target-flow posterior is not positive semidefinite")
        scores = learning.get("delay_log_evidence")
        if not isinstance(scores, (tuple, list)) or len(scores) != 21:
            raise ValueError("target-flow delay evidence is invalid")
        result["delay_log_evidence"] = []
        for value in scores:
            if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                    not -32.0 <= value <= 0.0001 or not math.isfinite(value):
                raise ValueError("target-flow delay evidence is invalid")
            result["delay_log_evidence"].append(float(value))
        if result["delay_ms"] != settings["delay_ms"] or \
                abs(result["mean_drive_exponent"] -
                    settings["drive_exponent"]) > 0.0001 or \
                abs(result["mean_pressure_coefficient_per_bar"] -
                    settings["pressure_coefficient_per_bar"]) > 0.0001:
            raise ValueError("target-flow posterior does not match settings")
        return result

    @staticmethod
    def _target_flow_settings_match(left, right):
        try:
            left = NVSConfigStorage._normalize_target_flow_settings(left)
            right = NVSConfigStorage._normalize_target_flow_settings(right)
        except (TypeError, ValueError):
            return False
        for name in left:
            if isinstance(left[name], float):
                if abs(left[name] - right[name]) > 0.0005:
                    return False
            elif left[name] != right[name]:
                return False
        return True

    @staticmethod
    def _target_flow_learning_state_match(left, right, settings):
        try:
            left = NVSConfigStorage._normalize_target_flow_learning_state(
                left, settings)
            right = NVSConfigStorage._normalize_target_flow_learning_state(
                right, settings)
        except (TypeError, ValueError):
            return False
        for name in ("valid", "independent_observations",
                     "delay_observations", "completed_shots", "delay_ms"):
            if left[name] != right[name]:
                return False
        float_fields = ("mean_drive_exponent",
                        "mean_pressure_coefficient_per_bar",
                        "covariance_nn", "covariance_nk", "covariance_kk")
        if any(abs(left[name] - right[name]) > 0.00001
               for name in float_fields):
            return False
        return all(abs(a - b) <= 0.00001 for a, b in zip(
            left["delay_log_evidence"], right["delay_log_evidence"]))

    @staticmethod
    def _target_flow_optional_settings_match(left, right):
        if left is None or right is None:
            return left is right
        return NVSConfigStorage._target_flow_settings_match(left, right)

    @staticmethod
    def _target_flow_optional_learning_match(left, right, settings):
        if left is None or right is None:
            return left is right
        return NVSConfigStorage._target_flow_learning_state_match(
            left, right, settings)

    @staticmethod
    def _target_flow_native_matches(status, settings):
        if not isinstance(status, dict) or not isinstance(
                status.get("flow_settings"), dict):
            return False
        native = status["flow_settings"]
        for name in ("enabled", "delay_ms", "drive_exponent",
                     "pressure_coefficient_per_bar",
                     "delay_learning_rate", "log_flow_observation_noise_sd",
                     "learning_window_shots", "max_pressure_mbar",
                     "handoff_pressure_mbar"):
            if name not in native:
                return False
            if name in ("drive_exponent", "pressure_coefficient_per_bar",
                        "delay_learning_rate", "log_flow_observation_noise_sd"):
                value = native[name]
                if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                        not math.isfinite(value) or abs(value - settings[name]) > 0.0005:
                    return False
            elif native[name] != settings[name]:
                return False
        return status.get("flow_model_flow_valid") is \
            (len(settings["flow_curve_cg_s"]) == 10) and \
            status.get("flow_model_pressure_valid") is \
            (len(settings["pressure_curve_mbar"]) == 10)

    @staticmethod
    def _target_flow_native_learning_matches(status, learning, settings):
        if not isinstance(status, dict):
            return False
        try:
            native = NVSConfigStorage._normalize_target_flow_learning_state(
                status.get("flow_learning_state"), settings)
            persisted = NVSConfigStorage._normalize_target_flow_learning_state(
                learning, settings)
        except (TypeError, ValueError):
            return False
        for name in ("independent_observations", "delay_observations",
                     "completed_shots", "delay_ms"):
            if native[name] != persisted[name]:
                return False
        for name in ("covariance_nn", "covariance_nk", "covariance_kk"):
            if abs(native[name] - persisted[name]) > 0.00001:
                return False
        return all(abs(left - right) <= 0.00001 for left, right in zip(
            native["delay_log_evidence"], persisted["delay_log_evidence"]))

    @staticmethod
    def _target_flow_nvs_error_kind(exc):
        """Classify pinned MicroPython NVS missing/type errors, not generic I/O."""
        if not isinstance(exc, OSError):
            return "unavailable"
        code = exc.args[0] if exc.args else None
        message = str(exc)
        # build-firmware.sh pins ESP-IDF 5.5.4 and MicroPython 1.27.0. The
        # pinned NVS port passes ESP-IDF errors to check_esp_err_; that helper
        # raises OSError with the negative esp_err_t unless specially mapped.
        if code in (-0x1102, 0x1102) or \
                "ESP_ERR_NVS_NOT_FOUND" in message:
            return "missing"
        if code in (-0x1103, 0x1103) or \
                "ESP_ERR_NVS_TYPE_MISMATCH" in message:
            return "type_mismatch"
        if code in (-0x110c, 0x110c) or \
                "ESP_ERR_NVS_INVALID_LENGTH" in message:
            return "invalid_length"
        return "unavailable"

    def load_target_flow_settings(self):
        """Read one independently versioned target-flow preference record."""
        try:
            handle = self._new_handle()
        except Exception as exc:
            return {"state": "unavailable", "error": type(exc).__name__}
        try:
            version = handle.get_i32(TARGET_FLOW_SETTINGS_VERSION_KEY)
        except OSError as exc:
            kind = self._target_flow_nvs_error_kind(exc)
            if kind == "type_mismatch":
                return {"state": "corrupt", "error": "invalid_version_type"}
            if kind != "missing":
                return {"state": "unavailable", "error": type(exc).__name__}
            try:
                self._blob(handle, TARGET_FLOW_SETTINGS_VERSION_KEY)
                return {"state": "corrupt", "error": "invalid_version_type"}
            except OSError as blob_exc:
                blob_kind = self._target_flow_nvs_error_kind(blob_exc)
                if blob_kind in ("type_mismatch", "invalid_length"):
                    return {"state": "corrupt", "error": "invalid_version_type"}
                if blob_kind != "missing":
                    return {"state": "unavailable",
                            "error": type(blob_exc).__name__}
            except ValueError as exc:
                return {"state": "corrupt", "error": type(exc).__name__}
            except Exception as exc:
                return {"state": "unavailable", "error": type(exc).__name__}
            try:
                self._blob(handle, TARGET_FLOW_SETTINGS_BLOB_KEY)
                return {"state": "corrupt", "error": "missing_version_marker"}
            except OSError as blob_exc:
                blob_kind = self._target_flow_nvs_error_kind(blob_exc)
                if blob_kind == "missing":
                    return {"state": "absent"}
                if blob_kind in ("type_mismatch", "invalid_length"):
                    return {"state": "corrupt", "error": "invalid_blob_type"}
                return {"state": "unavailable",
                        "error": type(blob_exc).__name__}
            except ValueError as exc:
                return {"state": "corrupt", "error": type(exc).__name__}
            except Exception as exc:
                return {"state": "unavailable", "error": type(exc).__name__}
        except Exception as exc:
            return {"state": "unavailable", "error": type(exc).__name__}
        if type(version) is not int or version not in (
                1, 2, 3, 4, 5, 6, TARGET_FLOW_SETTINGS_VERSION):
            return {"state": "corrupt", "error": "unsupported_version"}
        try:
            blob = self._blob(handle, TARGET_FLOW_SETTINGS_BLOB_KEY)
            if len(blob) > MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES:
                raise ValueError("target-flow settings blob is too large")
        except OSError as exc:
            kind = self._target_flow_nvs_error_kind(exc)
            return {"state": "corrupt" if kind in (
                "missing", "type_mismatch", "invalid_length")
                    else "unavailable", "error": type(exc).__name__}
        except ValueError as exc:
            return {"state": "corrupt", "error": type(exc).__name__}
        except Exception as exc:
            return {"state": "unavailable", "error": type(exc).__name__}
        try:
            record = _json.loads(blob.decode("utf-8"))
            if not isinstance(record, dict) or \
                    type(record.get("version")) is not int or \
                    record.get("version") != version:
                raise ValueError("target-flow settings version is invalid")
            if version == 1:
                settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                settings.update({"enabled": record.get("enabled")})
            elif version == 2:
                settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                settings.update({"enabled": record.get("enabled")})
            elif version == 3:
                settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                for name in ("enabled",
                        "delay_learning_rate", "max_pressure_mbar",
                        "flow_curve_cg_s", "pressure_curve_mbar"):
                    settings[name] = record.get(name)
            elif version == 4:
                settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                for name in ("enabled", "delay_ms",
                        "drive_exponent",
                        "pressure_coefficient_per_bar", "delay_learning_rate",
                        "max_pressure_mbar", "flow_curve_cg_s",
                        "pressure_curve_mbar"):
                    settings[name] = record.get(name)
            elif version == 5:
                settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                for name in DEFAULT_TARGET_FLOW_SETTINGS:
                    if name not in ("learning_window_shots",
                                    "handoff_pressure_mbar"):
                        settings[name] = record.get(name)
            elif version == 6:
                settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
                for name in DEFAULT_TARGET_FLOW_SETTINGS:
                    if name != "handoff_pressure_mbar":
                        settings[name] = record.get(name)
            else:
                settings = {name: record.get(name)
                            for name in DEFAULT_TARGET_FLOW_SETTINGS}
            settings = self._normalize_target_flow_settings(settings)
        except Exception as exc:
            return {"state": "corrupt", "error": type(exc).__name__}
        learning_state = self._default_target_flow_learning_state(settings)
        learning_reset = version < 5
        if version >= 5:
            try:
                learning_version = handle.get_i32(
                    TARGET_FLOW_LEARNING_VERSION_KEY)
                learning_blob = self._blob(handle,
                    TARGET_FLOW_LEARNING_BLOB_KEY)
                if learning_version != TARGET_FLOW_LEARNING_VERSION or \
                        len(learning_blob) > MAX_TARGET_FLOW_LEARNING_BLOB_BYTES:
                    raise ValueError("target-flow posterior version is invalid")
                learning_record = _json.loads(learning_blob.decode("utf-8"))
                if not isinstance(learning_record, dict) or \
                        learning_record.get("version") != \
                            TARGET_FLOW_LEARNING_VERSION:
                    raise ValueError("target-flow posterior record is invalid")
                learning_state = self._normalize_target_flow_learning_state(
                    learning_record.get("state"), settings)
            except Exception:
                learning_state = self._default_target_flow_learning_state(settings)
                learning_reset = True
        result = {"state": "valid", "settings": settings,
                  "learning_state": learning_state, "blob": blob}
        if version >= 6:
            try:
                archive = self._blob(handle, TARGET_FLOW_ARCHIVE_BLOB_KEY,
                                     flow_learning.MAX_ARCHIVE_BYTES)
                flow_learning.decode(archive, settings)
                result["learning_archive"] = archive
            except OSError as exc:
                if self._target_flow_nvs_error_kind(exc) != "missing":
                    return {"state": "corrupt", "error": "invalid_learning_archive"}
                result["legacy"] = True
            except Exception:
                return {"state": "corrupt", "error": "invalid_learning_archive"}
        if learning_reset:
            result["learning_state_reset"] = True
        if version != TARGET_FLOW_SETTINGS_VERSION:
            result["legacy"] = True
        return result

    def save_target_flow_settings(self, settings, learning_state=None,
                                  learning_archive=None):
        """Commit settings and matching posterior in one NVS transaction."""
        settings = self._normalize_target_flow_settings(settings)
        if learning_state is None:
            learning_state = self._default_target_flow_learning_state(settings)
        learning_state = self._normalize_target_flow_learning_state(
            learning_state, settings)
        if learning_archive is None:
            learning_archive = flow_learning.encode(flow_learning.empty(settings))
        flow_learning.decode(learning_archive, settings)
        before = self.load_target_flow_settings()
        if before.get("state") not in ("absent", "valid"):
            raise BrewTemperatureStorageError(
                "target_flow_settings_storage_unavailable",
                "target-flow settings storage is not safe to update")
        if before.get("state") == "valid" and \
                self._target_flow_settings_match(
                    before.get("settings"), settings) and \
                self._target_flow_learning_state_match(
                    before.get("learning_state"), learning_state, settings) and \
                before.get("legacy") is not True and \
                before.get("learning_archive") == learning_archive:
            return {"state": "saved", "unchanged": True}
        record = {"version": TARGET_FLOW_SETTINGS_VERSION}
        record.update(settings)
        blob = _json.dumps(record).encode("utf-8")
        learning_blob = _json.dumps({
            "version": TARGET_FLOW_LEARNING_VERSION,
            "state": learning_state}).encode("utf-8")
        if len(blob) > MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES:
            raise BrewTemperatureStorageError(
                "target_flow_settings_too_large",
                "target-flow settings are too large")
        if len(learning_blob) > MAX_TARGET_FLOW_LEARNING_BLOB_BYTES:
            raise BrewTemperatureStorageError(
                "target_flow_learning_state_too_large",
                "target-flow posterior is too large")
        write_error = None
        try:
            handle = self._new_handle()
            handle.set_blob(TARGET_FLOW_SETTINGS_BLOB_KEY, blob)
            handle.set_i32(TARGET_FLOW_SETTINGS_VERSION_KEY,
                           TARGET_FLOW_SETTINGS_VERSION)
            handle.set_blob(TARGET_FLOW_LEARNING_BLOB_KEY, learning_blob)
            handle.set_i32(TARGET_FLOW_LEARNING_VERSION_KEY,
                           TARGET_FLOW_LEARNING_VERSION)
            handle.set_blob(TARGET_FLOW_ARCHIVE_BLOB_KEY, learning_archive)
            handle.commit()
        except Exception as exc:
            write_error = type(exc).__name__
        after = self.load_target_flow_settings()
        if after.get("state") == "valid" and \
                self._target_flow_settings_match(
                    after.get("settings"), settings) and \
                self._target_flow_learning_state_match(
                    after.get("learning_state"), learning_state, settings) and \
                after.get("learning_archive") == learning_archive:
            return {"state": "saved", "reconciled": write_error is not None}
        unchanged = before.get("state") == after.get("state") and \
            self._target_flow_optional_settings_match(
                before.get("settings"), after.get("settings")) and \
            self._target_flow_optional_learning_match(
                before.get("learning_state"), after.get("learning_state"),
                settings) and \
            before.get("error") == after.get("error") and \
            before.get("learning_archive") == after.get("learning_archive")
        if unchanged:
            raise BrewTemperatureStorageError(
                "target_flow_settings_write_failed",
                write_error or "target-flow settings did not change")
        raise BrewTemperatureStorageError(
            "target_flow_settings_outcome_unknown",
            write_error or "target-flow settings did not read back", True)

    def save_record(self, record):
        blob = encode_record(record)
        before = self.load_record()
        try:
            handle = self._new_handle()
            handle.set_blob(SETTINGS_BLOB_KEY, blob)
            handle.set_i32(SETTINGS_VERSION_KEY, SETTINGS_VERSION)
            handle.commit()
            return {"state": "saved"}
        except Exception as exc:
            # A fresh handle resolves a lost/uncertain commit reply without
            # replaying the mutation.
            after = self.load_record()
            if after.get("state") == "valid" and after.get("blob") == blob:
                return {"state": "saved", "reconciled": True}
            if before.get("state") == after.get("state") and \
                    before.get("blob") == after.get("blob"):
                raise BrewTemperatureStorageError(
                    "storage_write_failed", type(exc).__name__, False)
            raise BrewTemperatureStorageError(
                "storage_outcome_unknown", type(exc).__name__, True)


def encode_record(record):
    value = {"version": SETTINGS_VERSION,
             "revision": int(record["revision"]),
             "settings": validate_settings(record["settings"])}
    return _json.dumps(value).encode("utf-8")


def decode_record(blob, expected_version=None):
    if not isinstance(blob, (bytes, bytearray)):
        raise ValueError("settings record must be bytes")
    value = _json.loads(bytes(blob).decode("utf-8"))
    version = value.get("version") if isinstance(value, dict) else None
    if isinstance(version, bool) or not isinstance(version, int) or \
            version not in (1, 2, 3, 4, 5, 6, SETTINGS_VERSION):
        raise ValueError("settings record version is invalid")
    if expected_version is not None and version != expected_version:
        raise ValueError("settings version marker does not match the record")
    revision = value.get("revision")
    if isinstance(revision, bool) or not isinstance(revision, int) or \
            not 1 <= revision <= 0x7fffffff:
        raise ValueError("settings revision is invalid")
    settings = value.get("settings")
    if not isinstance(settings, dict):
        raise ValueError("settings fields are incomplete")
    retired_physics = {
        "inlet_temperature_c", "heater_power_w", "efficiency", "loss_w",
        "feedforward_scale"}
    retired_schedule = {"heat_schedule_enabled", "heat_boost_s",
                        "heat_boost_duty", "heat_taper_s",
                        "heat_trim_limit"}
    expected = set(DEFAULT_SETTINGS.keys())
    if version < 5:
        expected |= retired_physics
    if version in (3, 4):
        expected |= retired_schedule
    if version < 4:
        expected -= {"sound_volume", "sound_muted"}
    if version == 1:
        expected -= {"steam_target_c", "steam_kp", "steam_ki", "steam_kd"}
    if version < 6:
        expected -= {"preheat_kp", "preheat_ki", "preheat_kd"}
    if version < 7:
        expected -= set(DEFAULT_DISPLAY_SLEEP_SETTINGS)
    if set(settings.keys()) != expected:
        raise ValueError("settings fields are incomplete")
    current_settings = {key: value for key, value in settings.items()
                        if key in DEFAULT_SETTINGS}
    return {"revision": revision, "settings": validate_settings(current_settings)}
