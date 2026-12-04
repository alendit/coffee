"""Typed, bounded control for native capture, storage, display, and UART owners."""
import math

try:
    import _thread
except ImportError:
    _thread = None

try:
    import ujson as _json
except ImportError:
    import json as _json

try:
    from .hardware_profile import (ProfileError, decode_profile,
                                   profile_revision, validate_profile)
except ImportError:
    from hardware_profile import (ProfileError, decode_profile,
                                  profile_revision, validate_profile)


try:
    from .native_transport_core import (
        CAPTURE_SCHEMA_REVISION,
        COMMAND_DIRECTIONS,
        CONTROL_OWNER_WAKE_CONTROL,
        CONTROL_OWNER_WAKE_FLOW_LEARNING,
        CONTROL_OWNER_WAKE_UI,
        DISPLAY_CAPTURE_BYTES,
        DISPLAY_CAPTURE_HEIGHT,
        DISPLAY_CAPTURE_WIDTH,
        MAX_COMMAND_BYTES,
        MAX_DISPLAY_CAPTURE_READ_BYTES,
        MAX_DISPLAY_UI_COMMANDS,
        MAX_LOG_PAGE_BYTES,
        MAX_OTA_IMAGE_BYTES,
        MAX_RECIPE_PAGE,
        MAX_RESOURCE_LOG_LINE_BYTES,
        MAX_SHOT_PAGE,
        MAX_SHOT_PRESSURE_EVENT_PAGE,
        MAX_SHOT_RECORDING_COLUMNS_PAGE,
        MAX_SHOT_RECORDING_JOB_BYTES,
        MAX_SHOT_RECORDING_PAGE,
        MAX_SHOT_SAMPLE_PAGE,
        MAX_SHOT_SCALE_EVENT_PAGE,
        NativeTransportError,
        RESOURCE_LOG_NAMES,
        TRANSPORT_REVISION
    )
    from .native_transport_profile import (
        _NativeTransportProfileMixin,
        _profile_baseline,
        _runtime_profile_sample
    )
    from .native_transport_recipes import (
        _NativeTransportRecipesMixin
    )
    from .native_transport_events import (
        _NativeTransportEventsMixin
    )
    from .native_transport_ota import (
        _NativeTransportOtaMixin
    )
    from .native_transport_display import (
        _NativeTransportDisplayMixin
    )
except ImportError:
    from native_transport_core import (
        CAPTURE_SCHEMA_REVISION,
        COMMAND_DIRECTIONS,
        CONTROL_OWNER_WAKE_CONTROL,
        CONTROL_OWNER_WAKE_FLOW_LEARNING,
        CONTROL_OWNER_WAKE_UI,
        DISPLAY_CAPTURE_BYTES,
        DISPLAY_CAPTURE_HEIGHT,
        DISPLAY_CAPTURE_WIDTH,
        MAX_COMMAND_BYTES,
        MAX_DISPLAY_CAPTURE_READ_BYTES,
        MAX_DISPLAY_UI_COMMANDS,
        MAX_LOG_PAGE_BYTES,
        MAX_OTA_IMAGE_BYTES,
        MAX_RECIPE_PAGE,
        MAX_RESOURCE_LOG_LINE_BYTES,
        MAX_SHOT_PAGE,
        MAX_SHOT_PRESSURE_EVENT_PAGE,
        MAX_SHOT_RECORDING_COLUMNS_PAGE,
        MAX_SHOT_RECORDING_JOB_BYTES,
        MAX_SHOT_RECORDING_PAGE,
        MAX_SHOT_SAMPLE_PAGE,
        MAX_SHOT_SCALE_EVENT_PAGE,
        NativeTransportError,
        RESOURCE_LOG_NAMES,
        TRANSPORT_REVISION
    )
    from native_transport_profile import (
        _NativeTransportProfileMixin,
        _profile_baseline,
        _runtime_profile_sample
    )
    from native_transport_recipes import (
        _NativeTransportRecipesMixin
    )
    from native_transport_events import (
        _NativeTransportEventsMixin
    )
    from native_transport_ota import (
        _NativeTransportOtaMixin
    )
    from native_transport_display import (
        _NativeTransportDisplayMixin
    )

class NativeTransport(
        _NativeTransportProfileMixin, _NativeTransportRecipesMixin,
        _NativeTransportEventsMixin, _NativeTransportOtaMixin,
        _NativeTransportDisplayMixin):
    """Validate typed controller requests; native tasks own every hardware path."""

    def __init__(self, hardware_profile, profile_revision, runtime_id,
                 native_driver=None, profile_bytes=None):
        self._hardware_profile = hardware_profile
        self.profile_revision = profile_revision
        self.runtime_id = runtime_id
        self._native_driver = native_driver
        self._profile_bytes = profile_bytes
        self._profile_lock = _thread.allocate_lock() if _thread is not None else None
        self._profile_previous = None
        # Status reads are frequent, but this boot-loaded profile is stable for
        # the lifetime of a transport instance. Admission paths still validate
        # it every time before starting or enqueueing a native command.
        self._bench_status_profile_ready = None

    @staticmethod
    def _pump_strength_scope(expected_shot_id, expected_idle_generation):
        if expected_shot_id is not None:
            if expected_idle_generation is not None:
                raise NativeTransportError(
                    "invalid_pump_strength_scope",
                    "active shot id and idle generation are mutually exclusive")
            try:
                shot_id = NativeTransport._recipe_id(expected_shot_id)
            except NativeTransportError as exc:
                raise NativeTransportError("invalid_pump_strength_scope",
                                           str(exc))
            return shot_id, None
        if isinstance(expected_idle_generation, bool) or \
                not isinstance(expected_idle_generation, int) or \
                not 1 <= expected_idle_generation <= 0xffffffff:
            raise NativeTransportError(
                "invalid_pump_strength_scope",
                "idle scope requires a positive idle generation")
        return None, expected_idle_generation
