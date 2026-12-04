"""Python-owned control sessions over the bounded native UART executor."""

import math
import time

try:
    import _thread
except ImportError:
    _thread = None

try:
    from . import lcc_protocol
except ImportError:
    import lcc_protocol

try:
    from .coffee_control_flow_settings import (
        TARGET_FLOW_DEFAULT_SETTINGS,
        default_target_flow_learning_state
    )
except ImportError:
    from coffee_control_flow_settings import (
        TARGET_FLOW_DEFAULT_SETTINGS,
        default_target_flow_learning_state
    )

try:
    from .native_transport import (CONTROL_OWNER_WAKE_FLOW_LEARNING,
                                   CONTROL_OWNER_WAKE_UI)
except ImportError:
    from native_transport import (CONTROL_OWNER_WAKE_FLOW_LEARNING,
                                  CONTROL_OWNER_WAKE_UI)


try:
    from .coffee_control_core import (
        ACTION_CODES,
        CONTROL_OWNER_QUEUE_CAPACITY,
        CONTROL_OWNER_RELEASE_CAPACITY,
        CONTROL_OWNER_SYNC_WAIT_MS,
        ControlError,
        DIRECTIONS,
        MANUAL_CONTROL_CLIENTS,
        MANUAL_CONTROL_LEASE_MS,
        MANUAL_CONTROL_REQUESTS,
        MANUAL_CONTROL_SIGNALS,
        MANUAL_HEAT_CYCLE_FRAMES,
        MANUAL_LIGHT_SIGNALS,
        MANUAL_SIGNALS,
        MAX_HOLD_US,
        MAX_INJECTION_DEADLINE_MS,
        MAX_LEASE_MS,
        MAX_NATIVE_RECEIPTS,
        MAX_POLL_EVENTS,
        MAX_RULES_PER_DIRECTION,
        MIN_HOLD_US,
        MIN_INJECTION_DEADLINE_MS,
        MIN_LEASE_MS,
        OUTPUT_STOP_REQUESTS,
        _DIRECTION_INDEX,
        _SIGNAL_RULE_IDS,
        _append_service_descriptor,
        _append_u32,
        _byte_array,
        _compile_match,
        _compile_patches,
        _compile_plan,
        _compile_rule,
        _compile_service_claim_request,
        _compile_service_program_request,
        _compile_simple_service_request,
        _descriptor_equal,
        _integer,
        _put_u32,
        _serialize_control_api,
        _service_prefix
    )
    from .coffee_control_sessions import (
        ControlSession,
        SignalClaim
    )
    from .coffee_control_owner_queue import (
        _ControlOwnerQueueMixin
    )
    from .coffee_control_output_stop import (
        _ControlOutputStopMixin
    )
    from .coffee_control_pump_flow import (
        PumpFlowControl,
        _ControlPumpFlowMixin
    )
    from .coffee_control_manual import (
        ManualControl,
        _ControlManualMixin
    )
    from .coffee_control_owner_step import (
        _ControlOwnerStepMixin
    )
    from .coffee_control_runtime import (
        ControlApiGuard,
        _read_ticks_ms as _ticks_ms,
        _ticks_add,
        _ticks_diff
    )
except ImportError:
    from coffee_control_core import (
        ACTION_CODES,
        CONTROL_OWNER_QUEUE_CAPACITY,
        CONTROL_OWNER_RELEASE_CAPACITY,
        CONTROL_OWNER_SYNC_WAIT_MS,
        ControlError,
        DIRECTIONS,
        MANUAL_CONTROL_CLIENTS,
        MANUAL_CONTROL_LEASE_MS,
        MANUAL_CONTROL_REQUESTS,
        MANUAL_CONTROL_SIGNALS,
        MANUAL_HEAT_CYCLE_FRAMES,
        MANUAL_LIGHT_SIGNALS,
        MANUAL_SIGNALS,
        MAX_HOLD_US,
        MAX_INJECTION_DEADLINE_MS,
        MAX_LEASE_MS,
        MAX_NATIVE_RECEIPTS,
        MAX_POLL_EVENTS,
        MAX_RULES_PER_DIRECTION,
        MIN_HOLD_US,
        MIN_INJECTION_DEADLINE_MS,
        MIN_LEASE_MS,
        OUTPUT_STOP_REQUESTS,
        _DIRECTION_INDEX,
        _SIGNAL_RULE_IDS,
        _append_service_descriptor,
        _append_u32,
        _byte_array,
        _compile_match,
        _compile_patches,
        _compile_plan,
        _compile_rule,
        _compile_service_claim_request,
        _compile_service_program_request,
        _compile_simple_service_request,
        _descriptor_equal,
        _integer,
        _put_u32,
        _serialize_control_api,
        _service_prefix
    )
    from coffee_control_sessions import (
        ControlSession,
        SignalClaim
    )
    from coffee_control_owner_queue import (
        _ControlOwnerQueueMixin
    )
    from coffee_control_output_stop import (
        _ControlOutputStopMixin
    )
    from coffee_control_pump_flow import (
        PumpFlowControl,
        _ControlPumpFlowMixin
    )
    from coffee_control_manual import (
        ManualControl,
        _ControlManualMixin
    )
    from coffee_control_owner_step import (
        _ControlOwnerStepMixin
    )
    from coffee_control_runtime import (
        ControlApiGuard,
        _read_ticks_ms as _ticks_ms,
        _ticks_add,
        _ticks_diff
    )

class ControlService(
        _ControlOwnerQueueMixin, _ControlOutputStopMixin,
        _ControlPumpFlowMixin, _ControlManualMixin,
        _ControlOwnerStepMixin):
    """Python policy owner with a bounded handoff for synchronous callers."""

    def __init__(self, transport, registry=None):
        self.transport = transport
        self.registry = (lcc_protocol.builtin_registry(native=transport)
                         if registry is None else registry)
        self._owner_lock = _thread.allocate_lock() if _thread is not None else None
        self._owner_waiting = False
        self._owner_last_wake_reasons = 0
        self._owner_ui_wake = None
        self._asyncio_wake_main_task = None
        self._api_guard = ControlApiGuard()
        self._owner_requests = []
        # Producers update these under _owner_lock; the sole owner can skip
        # the lock when a false bit confirms there is no queued work.
        self._owner_requests_pending = False
        self._owner_releases = []
        self._owner_releases_pending = False
        self._owner_release_error = None
        self._owner_state = "stopped"
        self._owner_thread_id = None
        self._owner_error = None
        # Owner-only timing is published as one immutable sample so a status
        # read stays coherent without a queue-lock handoff on every cycle.
        self._owner_metrics = (None, 0, 0, 0, None, 0,
                               0, 0, 0, 0, 0, 0, 0, 0)
        self._last_step_result = None
        self._step_active = False
        self._owner_step_pending = False
        self.manual_control = ManualControl(
            transport, self.registry, self._api_guard,
            self._notify_owner_work)
        self.pump_flow = PumpFlowControl(
            transport, self.manual_control, self._api_guard)
        self._output_stop_scale_provider = None
        self._output_stop_policy_class = None
        self._output_stop = None
        self._output_stop_load_failed = False
        self._output_stop_settings_snapshot = None
        self._submit_output_stop_settings = None
        self._output_stop_initial_settings = {
            "enabled": True, "runout_cg": 0, "delay_ms": 500}
        self._output_stop_persistence_state = "unavailable"
        self._output_stop_persistence_error = "storage_not_bound"
        self._output_stop_pending = None
        self._output_stop_persist_completion = None
        self._output_stop_persist_completion_pending = False
        self._output_stop_requests = []
        self._output_stop_public = {
            "available": False, "runtime_id": self.transport.runtime_id,
            "enabled": True, "runout_g": 0.0, "delay_ms": 500,
            "settings_persistence":
                "stored across restarts; defaults used when no record exists",
            "settings_persistence_state": "unavailable",
            "settings_persistence_error": "storage_not_bound",
            "target_g": None,
            "revision": 0, "state": "waiting_for_idle", "reason": None,
            "shot_id": None, "output_g": None,
            "predicted_yield_g": None, "correction_g": None,
            "stop_decision": None,
            "last_stop": {"state": "none", "shot_id": None,
                          "reason": None}, "requests": []}
        try:
            from .machine_data import MachineDataService
        except ImportError:
            from machine_data import MachineDataService
        self.machine_data = MachineDataService(
            transport, self.registry, _owner_wakeup=self._notify_owner_work)

def describe_limits():
    try:
        from .machine_data import MAX_SUBSCRIBERS
    except ImportError:
        from machine_data import MAX_SUBSCRIBERS
    return {"frame_bytes": lcc_protocol.MAX_FRAME_BYTES,
            "rules_per_direction": MAX_RULES_PER_DIRECTION,
            "observation_records": 32, "poll_records": MAX_POLL_EVENTS,
            "directions": len(DIRECTIONS), "rule_id_history": 64,
            "native_receipts": MAX_NATIVE_RECEIPTS,
            "signal_owners": 8, "program_steps": 8,
            "machine_event_ring": 32, "machine_event_poll": 16,
            "machine_subscribers": MAX_SUBSCRIBERS,
            "plan_bytes": 4608,
            "hold_us": [MIN_HOLD_US, MAX_HOLD_US],
            "lease_ms": [MIN_LEASE_MS, MAX_LEASE_MS],
            "injection_deadline_ms": [MIN_INJECTION_DEADLINE_MS,
                                      MAX_INJECTION_DEADLINE_MS],
            "sessions": 1}
