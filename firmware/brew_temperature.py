"""Python-owned, extraction-only brew-temperature controller and settings."""

import math
try:
    from . import flow_learning
except ImportError:
    import flow_learning
try:
    import ustruct as _struct
except ImportError:
    import struct as _struct

try:
    import ujson as _json
except ImportError:
    import json as _json

try:
    import _thread
except ImportError:
    _thread = None

try:
    import time
except ImportError:
    time = None

try:
    import uhashlib as _hashlib
except ImportError:
    import hashlib as _hashlib

try:
    import ubinascii as _binascii
except ImportError:
    import binascii as _binascii


try:
    from .brew_temperature_config import (
        BrewTemperatureError,
        BrewTemperatureStorageError,
        DEFAULT_DISPLAY_ROTATION,
        DEFAULT_GRAPH_MASK,
        DEFAULT_OUTPUT_STOP_SETTINGS,
        DEFAULT_SETTINGS,
        DEFAULT_TARGET_FLOW_SETTINGS,
        DERIVATIVE_FILTER_TAU_S,
        DISPLAY_ROTATION_COUNT,
        DISPLAY_ROTATION_KEY,
        ENABLED_PREFERENCE_KEY,
        GICAR_SIGNALS,
        GRAPH_MASK_BITS,
        GRAPH_MASK_KEY,
        LEGACY_GRAPH_MASK_KEY,
        LEGACY_TARGET_KEY,
        MAX_CONTROL_GAP_US,
        MAX_INPUT_AGE_MS,
        MAX_INPUT_AGE_US,
        MAX_JOBS,
        MAX_LEASE_MS,
        MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES,
        MAX_REQUESTS,
        MAX_SETTINGS_BLOB_BYTES,
        MAX_TARGET_FLOW_LEARNING_BLOB_BYTES,
        MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES,
        MAX_TARGET_FLOW_SETTINGS_JOBS,
        OUTPUT_STOP_SETTINGS_BLOB_KEY,
        OUTPUT_STOP_SETTINGS_VERSION,
        OUTPUT_STOP_SETTINGS_VERSION_KEY,
        OWNER_INPUT_BATCH_CAPACITY,
        PID_WINDOW_US,
        PUMP_SIGNALS,
        SETTINGS_BLOB_KEY,
        SETTINGS_VERSION,
        SETTINGS_VERSION_KEY,
        STEAM_ENABLED_PREFERENCE_KEY,
        STORAGE_WORKER_STACK_BYTES,
        TARGET_FLOW_ARCHIVE_BLOB_KEY,
        TARGET_FLOW_LEARNING_BLOB_KEY,
        TARGET_FLOW_LEARNING_VERSION,
        TARGET_FLOW_LEARNING_VERSION_KEY,
        TARGET_FLOW_SETTINGS_BLOB_KEY,
        TARGET_FLOW_SETTINGS_VERSION,
        TARGET_FLOW_SETTINGS_VERSION_KEY,
        _RANGES,
        _finite_number,
        boiler_target_c,
        custom_raw_target_allowed,
        intervention_band_c,
        validate_settings
    )
    from .brew_temperature_storage import (
        NVSConfigStorage,
        decode_record,
        encode_record
    )
    from .brew_temperature_runtime import (
        StorageWorkerState,
        _sleep_ms,
        _ticks_diff,
        _ticks_ms
    )
    from .controller_preferences import ControllerPreferences
    from .brew_temperature_settings import (
        _BrewTemperatureSettingsMixin
    )
    from .brew_temperature_worker import (
        _BrewTemperatureWorkerMixin
    )
    from .brew_temperature_lifecycle import (
        _BrewTemperatureLifecycleMixin
    )
    from .brew_temperature_events import (
        _BrewTemperatureEventsMixin
    )
    from .brew_temperature_control import (
        _BrewTemperatureControlMixin
    )
except ImportError:
    from brew_temperature_config import (
        BrewTemperatureError,
        BrewTemperatureStorageError,
        DEFAULT_DISPLAY_ROTATION,
        DEFAULT_GRAPH_MASK,
        DEFAULT_OUTPUT_STOP_SETTINGS,
        DEFAULT_SETTINGS,
        DEFAULT_TARGET_FLOW_SETTINGS,
        DERIVATIVE_FILTER_TAU_S,
        DISPLAY_ROTATION_COUNT,
        DISPLAY_ROTATION_KEY,
        ENABLED_PREFERENCE_KEY,
        GICAR_SIGNALS,
        GRAPH_MASK_BITS,
        GRAPH_MASK_KEY,
        LEGACY_GRAPH_MASK_KEY,
        LEGACY_TARGET_KEY,
        MAX_CONTROL_GAP_US,
        MAX_INPUT_AGE_MS,
        MAX_INPUT_AGE_US,
        MAX_JOBS,
        MAX_LEASE_MS,
        MAX_OUTPUT_STOP_SETTINGS_BLOB_BYTES,
        MAX_REQUESTS,
        MAX_SETTINGS_BLOB_BYTES,
        MAX_TARGET_FLOW_LEARNING_BLOB_BYTES,
        MAX_TARGET_FLOW_SETTINGS_BLOB_BYTES,
        MAX_TARGET_FLOW_SETTINGS_JOBS,
        OUTPUT_STOP_SETTINGS_BLOB_KEY,
        OUTPUT_STOP_SETTINGS_VERSION,
        OUTPUT_STOP_SETTINGS_VERSION_KEY,
        OWNER_INPUT_BATCH_CAPACITY,
        PID_WINDOW_US,
        PUMP_SIGNALS,
        SETTINGS_BLOB_KEY,
        SETTINGS_VERSION,
        SETTINGS_VERSION_KEY,
        STEAM_ENABLED_PREFERENCE_KEY,
        STORAGE_WORKER_STACK_BYTES,
        TARGET_FLOW_ARCHIVE_BLOB_KEY,
        TARGET_FLOW_LEARNING_BLOB_KEY,
        TARGET_FLOW_LEARNING_VERSION,
        TARGET_FLOW_LEARNING_VERSION_KEY,
        TARGET_FLOW_SETTINGS_BLOB_KEY,
        TARGET_FLOW_SETTINGS_VERSION,
        TARGET_FLOW_SETTINGS_VERSION_KEY,
        _RANGES,
        _finite_number,
        boiler_target_c,
        custom_raw_target_allowed,
        intervention_band_c,
        validate_settings
    )
    from brew_temperature_storage import (
        NVSConfigStorage,
        decode_record,
        encode_record
    )
    from brew_temperature_runtime import (
        StorageWorkerState,
        _sleep_ms,
        _ticks_diff,
        _ticks_ms
    )
    from controller_preferences import ControllerPreferences
    from brew_temperature_settings import (
        _BrewTemperatureSettingsMixin
    )
    from brew_temperature_worker import (
        _BrewTemperatureWorkerMixin
    )
    from brew_temperature_lifecycle import (
        _BrewTemperatureLifecycleMixin
    )
    from brew_temperature_events import (
        _BrewTemperatureEventsMixin
    )
    from brew_temperature_control import (
        _BrewTemperatureControlMixin
    )

_ACTIVE_MANAGEMENT_SERVICE = None

def register_active_management_service(service):
    """Publish the main firmware service for out-of-band management scripts."""
    global _ACTIVE_MANAGEMENT_SERVICE
    _ACTIVE_MANAGEMENT_SERVICE = service

def active_management_service():
    """Return the service explicitly registered by the firmware main module."""
    return _ACTIVE_MANAGEMENT_SERVICE

class BrewTemperatureService(
        _BrewTemperatureSettingsMixin, _BrewTemperatureWorkerMixin,
        _BrewTemperatureLifecycleMixin, _BrewTemperatureEventsMixin,
        _BrewTemperatureControlMixin):
    """Own durable settings and expose lifecycle/status for the native owner."""

    def __init__(self, control, transport, machine_data=None, storage=None,
                 runtime_id=None, clock_ms=None, clock_us=None,
                 start_worker=True, native_required=False):
        self.control = control
        self.transport = transport
        self.machine_data = machine_data or getattr(control, "machine_data", None)
        self.storage = storage or NVSConfigStorage()
        self.runtime_id = runtime_id or getattr(transport, "runtime_id", "")
        self._clock_ms = clock_ms or _ticks_ms
        self._clock_us = clock_us
        self._native_required = bool(native_required)
        self._native_error = "native_brew_api_unavailable"
        self._native_error_detail = None
        self._native_asset_ready = False
        self._native_attempted = False
        self._native_retryable = False
        self._native_retry_at_ms = 0
        self._native_last_status = None
        self._native_pending_command_before_id = None
        self._native_methods = (
            "brew_replace", "brew_configure", "brew_steam_configure",
            "brew_preheat_configure",
            "brew_arm", "brew_weight_stop", "brew_disarm",
            "brew_unload", "brew_update_begin", "brew_update_end",
            "brew_asset_prepare", "brew_asset_begin", "brew_asset_write",
            "brew_asset_commit", "brew_asset_abort", "brew_revoke",
            "brew_status")
        self._native_driver = None
        try:
            candidate_driver = transport._require_driver()
        except Exception:
            candidate_driver = None
        if candidate_driver is not None and all(callable(getattr(
                candidate_driver, name, None)) for name in self._native_methods):
            self._native_driver = candidate_driver
            self._native_error = None
        self._lock = _thread.allocate_lock() if _thread is not None else None
        self.storage_worker_state = StorageWorkerState()
        self._settings = dict(DEFAULT_SETTINGS)
        self._revision = 0
        self._available = False
        self._storage_uncertain = False
        self._error = None
        self._mirror_error = None
        self._steam_target_mirror_error = None
        self._mirror_job_id = None
        self._mirror_state = "synced"
        self._enabled = False
        self._enabled_preference = False
        self._enabled_preference_state = "unavailable"
        self._enabled_preference_error = None
        self._boot_enable_pending = False
        self._boot_enable_attempted = False
        self._steam_enabled = False
        self._steam_enabled_preference = False
        self._steam_enabled_preference_state = "unavailable"
        self._steam_enabled_preference_error = None
        self._boot_steam_enable_pending = False
        self._boot_steam_enable_attempted = False
        self._preheat_enabled = False
        self._preheat_enabled_preference = False
        self._preheat_enabled_preference_state = "unavailable"
        self._preheat_enabled_preference_error = None
        self._boot_preheat_enable_pending = False
        self._boot_preheat_enable_attempted = False
        self._armed = False
        self._phase = "disabled"
        self._reason = "disabled"
        self._claim = None
        self._claim_pending_generation = None
        self._pending_control_actions = []
        # All queue edits happen under _lock; the owner skips empty flushes.
        self._control_actions_pending = False
        # Internal MachineData callbacks run on the control owner. This small
        # owner-local queue is drained under the periodic state transaction;
        # disable/re-enable leaves it intact and generations discard stale data.
        self._owner_input_batches = []
        self._owner_input_overflow_generation = None
        self._gicar_subscription = None
        self._lcc_subscription = None
        self._gicar = {}
        self._lcc = {}
        self._last_gicar_rx_us = None
        self._last_lcc_rx_us = None
        self._last_rx_by_direction = {}
        self._lcc_rx_by_signal = {}
        self._last_sensor_rx_us = None
        self._latest_native_rx_us = None
        self._last_sensor_event_sequence = None
        self._sensor_temperature_c = None
        self._sensor_age_ms = None
        self._last_control_rx_us = None
        self._last_control_temperature_c = None
        self._integral = 0.0
        self._filtered_derivative = 0.0
        self._pid_duty = 0.0
        self._feedforward_duty = 0.0
        self._demand = 0.0
        self._estimated_flow_ml_s = 0.0
        self._window_origin_us = None
        self._last_program_tick = None
        self._last_renew_tick = None
        self._last_successful_renew_tick = None
        self._last_successful_renew_gap_ms = None
        self._max_successful_renew_gap_ms = None
        self._last_program_value = None
        self._awaiting_start = True
        self._start_rx_us = None
        self._pending_brew_rise_rx_us = None
        self._cleaning_mode_seen = False
        self._cleaning_release_seen = False
        self._arm_native_us = None
        self._native_now_us = None
        self._logical_shot_active = False
        self._idle_ready = False
        self._blocked_until_idle = False
        self._enable_generation = 0
        self._brew_button_down = False
        self._pump_on = False
        self._valve_on = False
        self._touch_or_mode_blocked = False
        self._input_dirty = False
        self._jobs = []
        self._job_waiters = {}
        self._requests = []
        self._pending = None
        self._next_job_id = 1
        self._next_compat_request = 1
        self._load_configuration()
        self._apply_device_settings(self._settings)
        self._load_enabled_preference()
        self._load_steam_enabled_preference()
        self._load_preheat_enabled_preference()
        self.preferences = ControllerPreferences(
            self.storage, self.transport, self.runtime_id, self._lock,
            self.storage_worker_state)
        binder = getattr(control, "bind_output_stop_settings_store", None)
        if callable(binder):
            try:
                binder(self.preferences)
            except Exception:
                pass
        flow_binder = getattr(control, "bind_target_flow_settings_store", None)
        if callable(flow_binder):
            try:
                flow_binder(self.preferences)
            except Exception:
                pass
        if start_worker:
            self.start_worker()

    @staticmethod
    def _rx_is_fresh(rx_us, native_now_us):
        return BrewTemperatureService._native_time(rx_us) and \
            BrewTemperatureService._native_time(native_now_us) and \
            rx_us <= native_now_us and native_now_us - rx_us <= MAX_INPUT_AGE_US
