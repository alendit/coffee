"""Shared brew temperature settings, validation, and schema constants."""

import math

SETTINGS_VERSION = 7
SETTINGS_BLOB_KEY = "brew_cfg_blob"
SETTINGS_VERSION_KEY = "brew_cfg_ver"
LEGACY_TARGET_KEY = "target_tenths"
ENABLED_PREFERENCE_KEY = "brew_enabled"
STEAM_ENABLED_PREFERENCE_KEY = "steam_enabled"
PREHEAT_ENABLED_PREFERENCE_KEY = "preheat_enabled"
GRAPH_MASK_KEY = "graph_mask_v2"
LEGACY_GRAPH_MASK_KEY = "graph_mask_v1"
DEFAULT_GRAPH_MASK = 0x1f
GRAPH_MASK_BITS = 0x1f
DISPLAY_ROTATION_KEY = "display_rot_v1"
DEFAULT_DISPLAY_ROTATION = 1
DISPLAY_ROTATION_COUNT = 4
MAX_SETTINGS_BLOB_BYTES = 2048
OUTPUT_STOP_SETTINGS_VERSION = 1
OUTPUT_STOP_SETTINGS_BLOB_KEY = "stop_cfg_blob"
OUTPUT_STOP_SETTINGS_VERSION_KEY = "stop_cfg_ver"
MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES = 128
TARGET_FLOW_SETTINGS_VERSION = 7
TARGET_FLOW_SETTINGS_BLOB_KEY = "flow_cfg_blob"
TARGET_FLOW_SETTINGS_VERSION_KEY = "flow_cfg_ver"
MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES = 640
TARGET_FLOW_LEARNING_VERSION = 1
TARGET_FLOW_LEARNING_BLOB_KEY = "flow_pst_blob"
TARGET_FLOW_LEARNING_VERSION_KEY = "flow_pst_ver"
MAX_TARGET_FLOW_LEARNING_BLOB_BYTES = 768
TARGET_FLOW_ARCHIVE_BLOB_KEY = "flow_win_blob"
MAX_TARGET_FLOW_SETTINGS_JOBS = 8
DEFAULT_OUTPUT_STOP_SETTINGS = {
    "enabled": True, "runout_cg": 0, "delay_ms": 500,
}
DEFAULT_TARGET_FLOW_SETTINGS = {
    "enabled": True,
    "delay_ms": 2750,
    "drive_exponent": 1.7822627,
    "pressure_coefficient_per_bar": 0.1591696,
    "delay_learning_rate": 0.1,
    "log_flow_observation_noise_sd": 0.08,
    "learning_window_shots": 10,
    "max_pressure_mbar": 9000,
    "handoff_pressure_mbar": 4000,
    "flow_curve_cg_s": [],
    "pressure_curve_mbar": [],
}
MAX_REQUESTS = 16
MAX_JOBS = 8
# Startup module management descends through native status/configuration calls.
# Give this worker its own budget instead of inheriting MicroPython's 5 KiB.
STORAGE_WORKER_STACK_BYTES = 8 * 1024
OWNER_INPUT_BATCH_CAPACITY = 8
MAX_LEASE_MS = 500
MAX_INPUT_AGE_MS = 500
MAX_INPUT_AGE_US = MAX_INPUT_AGE_MS * 1000
MAX_CONTROL_GAP_US = 500000
PID_WINDOW_US = 1000000
DERIVATIVE_FILTER_TAU_S = 2.0
PUMP_SIGNALS = ("brew_path_pump", "brew_path_valve")
GICAR_SIGNALS = ("brew_button", "steam_button", "hot_water_button")

DEFAULT_DISPLAY_SLEEP_SETTINGS = {
    "display_idle_sleep": 1,
    "display_sleep_schedule": 1,
    "display_sleep_start_minute": 22 * 60,
    "display_sleep_end_minute": 7 * 60,
}
DEVICE_SETTING_KEYS = tuple(DEFAULT_DISPLAY_SLEEP_SETTINGS) + ("sound_volume", "sound_muted")

DEFAULT_SETTINGS = {
    "target_temperature_c": 94.0,
    "kp": 0.2,
    "ki": 0.07,
    "kd": 12.0,
    "b_f": 30.0,
    "e_c": 10.0,
    "f01": 1,
    "f02_s": 20,
    "flow_ml_s": 2.0,
    "steam_target_c": 140.0,
    "steam_kp": 0.2,
    "steam_ki": 0.07,
    "steam_kd": 12.0,
    "preheat_kp": 0.022,
    "preheat_ki": 0.000075,
    "preheat_kd": 0.0,
    "sound_volume": 80,
    "sound_muted": 0,
}
DEFAULT_SETTINGS.update(DEFAULT_DISPLAY_SLEEP_SETTINGS)

_RANGES = {
    "target_temperature_c": (0.0, 150.0),
    "kp": (0.0, 5.0),
    "ki": (0.0, 2.0),
    "kd": (0.0, 120.0),
    "b_f": (0.0, 100.0),
    "e_c": (0.0, 30.0),
    "f01": (0, 10),
    "f02_s": (1, 600),
    "flow_ml_s": (0.1, 20.0),
    "steam_target_c": (0.0, 150.0),
    "steam_kp": (0.0, 5.0),
    "steam_ki": (0.0, 2.0),
    "steam_kd": (0.0, 120.0),
    "preheat_kp": (0.0, 5.0),
    "preheat_ki": (0.0, 2.0),
    "preheat_kd": (0.0, 120.0),
    "sound_volume": (0, 255),
    "sound_muted": (0, 1),
    "display_idle_sleep": (0, 1),
    "display_sleep_schedule": (0, 1),
    "display_sleep_start_minute": (0, 1439),
    "display_sleep_end_minute": (0, 1439),
}


class BrewTemperatureError(Exception):
    def __init__(self, code, message):
        self.code = code
        self.message = str(message)
        self.args = (self.message,)


class BrewTemperatureStorageError(Exception):
    def __init__(self, code, message, uncertain=False):
        self.code = code
        self.message = str(message)
        self.uncertain = bool(uncertain)
        self.args = (self.message,)

def _finite_number(value, name, minimum, maximum, integer=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise BrewTemperatureError("invalid_setting", "%s must be numeric" % name)
    number = float(value)
    if not math.isfinite(number) or number < minimum or number > maximum:
        raise BrewTemperatureError("invalid_setting", "%s is out of range" % name)
    if integer:
        if number != int(number):
            raise BrewTemperatureError("invalid_setting", "%s must be an integer" % name)
        return int(number)
    return number


def validate_settings(values, base=None):
    """Return a complete validated settings record; unknown keys are rejected."""
    if not isinstance(values, dict):
        raise BrewTemperatureError("invalid_settings", "settings must be an object")
    candidate = dict(DEFAULT_SETTINGS if base is None else base)
    normalized = dict(values)
    if "brew_target_c" in normalized:
        if "target_temperature_c" in normalized:
            raise BrewTemperatureError("invalid_settings", "target is duplicated")
        normalized["target_temperature_c"] = normalized.pop("brew_target_c")
    unknown = set(normalized.keys()) - set(DEFAULT_SETTINGS.keys())
    if unknown:
        raise BrewTemperatureError("invalid_settings", "unknown setting: %s" % sorted(unknown)[0])
    for name, value in normalized.items():
        minimum, maximum = _RANGES[name]
        candidate[name] = _finite_number(value, name, minimum, maximum,
            name in ("f01", "f02_s") or name in DEVICE_SETTING_KEYS)
    if candidate["display_idle_sleep"] and candidate["display_sleep_schedule"] and \
            candidate["display_sleep_start_minute"] == candidate["display_sleep_end_minute"]:
        raise BrewTemperatureError("invalid_setting", "Display sleep start and end must differ")
    return candidate


def boiler_target_c(settings):
    return float(settings["target_temperature_c"]) + float(settings["e_c"])


def custom_raw_target_allowed(settings):
    return boiler_target_c(settings) <= 150.0


def intervention_band_c(settings):
    """Convert B's machine reference without treating it as an LCC algorithm."""
    return float(settings["b_f"]) / 1.8
