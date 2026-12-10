"""Target-flow settings and learning-state normalization."""

import math

TARGET_FLOW_SETTING_LIMITS = {
    "drive_exponent": (0.1, 10.0),
    "pressure_coefficient_per_bar": (0.0, 2.0),
    "delay_learning_rate": (0.0, 1.0),
    "log_flow_observation_noise_sd": (0.005, 1.0),
    "learning_window_shots": (1, 10),
}
TARGET_FLOW_NATIVE_SETTING_FIELDS = (
    "enabled", "delay_ms", "drive_exponent",
    "pressure_coefficient_per_bar", "delay_learning_rate",
    "log_flow_observation_noise_sd", "learning_window_shots",
    "max_pressure_mbar", "handoff_pressure_mbar")
TARGET_FLOW_DEFAULT_SETTINGS = {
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
TARGET_FLOW_SETTING_FIELDS = set(TARGET_FLOW_DEFAULT_SETTINGS)


class InvalidFlowEnabled(ValueError):
    pass


def normalize_target_flow_settings(settings):
    if not isinstance(settings, dict) or \
            set(settings) != TARGET_FLOW_SETTING_FIELDS:
        raise ValueError("target-flow settings are invalid")
    enabled = settings.get("enabled")
    delay_ms = settings.get("delay_ms")
    if type(enabled) is not bool:
        raise InvalidFlowEnabled("enabled must be a boolean")
    if isinstance(delay_ms, bool) or not isinstance(delay_ms, int) or \
            not 0 <= delay_ms <= 5000:
        raise ValueError("delay_ms must be an integer from 0 to 5000")
    result = {"enabled": enabled, "delay_ms": delay_ms}
    for name, (minimum, maximum) in TARGET_FLOW_SETTING_LIMITS.items():
        value = settings.get(name)
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not minimum <= value <= maximum or not math.isfinite(value):
            raise ValueError("%s is out of range" % name)
        result[name] = float(value)
    if type(settings.get("learning_window_shots")) is not int:
        raise ValueError("learning_window_shots must be an integer")
    result["learning_window_shots"] = settings["learning_window_shots"]
    max_pressure_mbar = settings.get("max_pressure_mbar")
    if isinstance(max_pressure_mbar, bool) or \
            not isinstance(max_pressure_mbar, int) or \
            not 1000 <= max_pressure_mbar <= 12000:
        raise ValueError("max_pressure_mbar is out of range")
    result["max_pressure_mbar"] = max_pressure_mbar
    handoff_pressure_mbar = settings.get("handoff_pressure_mbar")
    if isinstance(handoff_pressure_mbar, bool) or \
            not isinstance(handoff_pressure_mbar, int) or \
            not 500 <= handoff_pressure_mbar <= 12000:
        raise ValueError("handoff_pressure_mbar is out of range")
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


def target_flow_settings_match(left, right):
    try:
        normalized_left = normalize_target_flow_settings(left)
        normalized_right = normalize_target_flow_settings(right)
    except (TypeError, ValueError):
        return False
    for name in TARGET_FLOW_SETTING_FIELDS:
        if name in TARGET_FLOW_SETTING_LIMITS:
            if abs(normalized_left[name] - normalized_right[name]) > 0.0005:
                return False
        elif normalized_left[name] != normalized_right[name]:
            return False
    return True


TARGET_FLOW_LEARNING_STATE_FIELDS = {
    "valid", "independent_observations", "delay_observations",
    "completed_shots", "delay_ms", "mean_drive_exponent",
    "mean_pressure_coefficient_per_bar", "covariance_nn", "covariance_nk",
    "covariance_kk", "delay_log_evidence",
}


def default_target_flow_learning_state(settings):
    settings = normalize_target_flow_settings(settings)
    return {
        "valid": True,
        "independent_observations": 0,
        "delay_observations": 0,
        "completed_shots": 0,
        "delay_ms": settings["delay_ms"],
        "mean_drive_exponent": settings["drive_exponent"],
        "mean_pressure_coefficient_per_bar":
            settings["pressure_coefficient_per_bar"],
        "covariance_nn": 4.0,
        "covariance_nk": 0.0,
        "covariance_kk": 0.25,
        "delay_log_evidence": [0.0] * 21,
    }


def normalize_target_flow_learning_state(learning, settings=None):
    if settings is not None:
        settings = normalize_target_flow_settings(settings)
    return learning_state_for_settings(learning, settings)


def learning_state_for_settings(learning, settings, native_input=False):
    """Validate a posterior, optionally against already admitted settings.

    Native configure takes an exact ABI shape and permits any positive
    covariance diagonal. Stored posteriors use the persistence precision floor
    and may carry metadata alongside the model.
    """
    if not isinstance(learning, dict) or not TARGET_FLOW_LEARNING_STATE_FIELDS.issubset(
            learning):
        raise ValueError("target-flow posterior is invalid")
    if native_input and len(learning) != len(TARGET_FLOW_LEARNING_STATE_FIELDS):
        raise ValueError("target-flow posterior is invalid")
    if learning.get("valid") is not True:
        raise ValueError("target-flow posterior is not valid")
    result = {"valid": True}
    for name in ("independent_observations", "delay_observations",
                 "completed_shots"):
        value = learning.get(name)
        if isinstance(value, bool) or not isinstance(value, int) or \
                not 0 <= value <= 0xffffffff:
            raise ValueError("%s is out of range" % name)
        result[name] = value
    delay = learning.get("delay_ms")
    if isinstance(delay, bool) or not isinstance(delay, int) or \
            not 0 <= delay <= 5000:
        raise ValueError("posterior delay is out of range")
    result["delay_ms"] = delay
    diagonal_min = 0.0 if native_input else 0.000001
    bounds = {
        "mean_drive_exponent": (0.1, 10.0),
        "mean_pressure_coefficient_per_bar": (0.0, 2.0),
        "covariance_nn": (diagonal_min, 100.0),
        "covariance_kk": (diagonal_min, 4.0),
    }
    for name, (minimum, maximum) in bounds.items():
        value = learning.get(name)
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not minimum <= value <= maximum or \
                not math.isfinite(float(value)):
            raise ValueError("%s is out of range" % name)
        result[name] = float(value)
    cross = learning["covariance_nk"]
    if isinstance(cross, bool) or not isinstance(cross, (int, float)) or \
            not math.isfinite(cross) or (not native_input and abs(cross) > 20.0):
        raise ValueError("covariance_nk is out of range")
    cross = float(cross)
    result["covariance_nk"] = cross
    determinant = result["covariance_nn"] * result["covariance_kk"] - cross * cross
    if result["covariance_nn"] <= 0 or result["covariance_kk"] <= 0 or determinant < -1e-5:
        raise ValueError("posterior covariance is not positive semidefinite")
    scores = learning.get("delay_log_evidence")
    if not isinstance(scores, (list, tuple)) or len(scores) != 21:
        raise ValueError("delay evidence must contain 21 candidates")
    result["delay_log_evidence"] = []
    for value in scores:
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not -32.0 <= value <= 0.0001 or \
                not math.isfinite(float(value)):
            raise ValueError("delay evidence is out of range")
        result["delay_log_evidence"].append(float(value))
    if settings is not None:
        if result["delay_ms"] != settings["delay_ms"] or \
                abs(result["mean_drive_exponent"] -
                    settings["drive_exponent"]) > 0.0001 or \
                abs(result["mean_pressure_coefficient_per_bar"] -
                    settings["pressure_coefficient_per_bar"]) > 0.0001:
            raise ValueError("posterior does not match flow settings")
    return result


def target_flow_native_settings_match(native, persisted):
    if not isinstance(native, dict):
        return False
    try:
        persisted = normalize_target_flow_settings(persisted)
    except (TypeError, ValueError):
        return False
    for name in TARGET_FLOW_NATIVE_SETTING_FIELDS:
        value = native.get(name)
        if name in TARGET_FLOW_SETTING_LIMITS:
            if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                    not math.isfinite(value) or \
                    abs(float(value) - persisted[name]) > 0.0005:
                return False
        elif value != persisted[name]:
            return False
    return True


def target_flow_native_model_matches(status, persisted):
    return isinstance(status, dict) and \
        status.get("flow_model_flow_valid") is \
            (len(persisted.get("flow_curve_cg_s", ())) == 10) and \
        status.get("flow_model_pressure_valid") is \
            (len(persisted.get("pressure_curve_mbar", ())) == 10)


def target_flow_native_learning_matches(status, persisted, settings):
    return isinstance(status, dict) and target_flow_learning_matches(
        status.get("flow_learning_state"), persisted, settings, compare_means=False)


def target_flow_learning_matches(left, right, settings, compare_means=True):
    # Native means are checked against the settings at admission. NVS readback
    # also compares the two stored means at the tighter round-trip tolerance.
    try:
        settings = normalize_target_flow_settings(settings)
        left = learning_state_for_settings(left, settings)
        right = learning_state_for_settings(right, settings)
    except (TypeError, ValueError):
        return False
    floats = ("covariance_nn", "covariance_nk", "covariance_kk")
    if compare_means:
        floats += ("mean_drive_exponent", "mean_pressure_coefficient_per_bar")
    for name in floats:
        if abs(left[name] - right[name]) > 0.00001:
            return False
    for name in ("independent_observations", "delay_observations",
                 "completed_shots", "delay_ms"):
        if left[name] != right[name]:
            return False
    return all(abs(a - b) <= 0.00001 for a, b in zip(
        left["delay_log_evidence"], right["delay_log_evidence"]))
