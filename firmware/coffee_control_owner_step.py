"""Synchronous owner-step dispatch and bounded polling."""

try:
    from .coffee_control_core import (
        ControlError,
        MAX_POLL_EVENTS,
        _integer
    )
except ImportError:
    from coffee_control_core import (
        ControlError,
        MAX_POLL_EVENTS,
        _integer
    )

class _ControlOwnerStepMixin:
    def step(self, max_events=MAX_POLL_EVENTS):
        """Run policy work on its owner; other callers use a bounded handoff."""
        max_events = _integer(max_events, "max_events", 1, MAX_POLL_EVENTS)
        if self._owner_state in ("starting", "ready") and \
                not self._owner_is_current():
            request = self._enqueue_owner_request("step", (max_events,))
            return self._wait_owner_request(request)
        if self._owner_state == "failed" and not self._owner_is_current():
            raise ControlError("control_worker_unavailable",
                               "control worker failed")
        return self._step_once(max_events)

    def _step_once(self, max_events):
        if self._step_active:
            return self._last_step_result or {
                "processed": 0, "remaining": max_events,
                "sessions": len(self.manual_control._sessions),
                "machine_callbacks": 0}
        self._step_active = True
        try:
            result = self._step_direct(max_events)
            self._last_step_result = result
            return result
        finally:
            self._step_active = False

    def _step_direct(self, max_events):
        self._owner_step_pending = False
        machine_dispatch = self.machine_data.dispatch(max_events)
        remaining = max_events
        processed = 0
        session_work_pending = False
        sessions = tuple(self.manual_control._sessions.values())
        for session_index, session in enumerate(sessions):
            if remaining <= 0:
                session_work_pending = session_work_pending or any(
                    pending._callback is not None and not pending._closed
                    for pending in sessions[session_index:])
                break
            callback = session._callback
            if callback is None or session._closed:
                continue
            limit = min(remaining, MAX_POLL_EVENTS)
            try:
                batch = session.poll(limit)
            except ControlError as exc:
                if session._closed or exc.code == "session_closed":
                    continue
                session._policy_error = exc.code
                try:
                    session.close(self.manual_control._automatic_id())
                except Exception:
                    pass
                continue
            records = batch["records"]
            if len(records) >= limit:
                session_work_pending = True
            if not records:
                continue
            processed += len(records)
            remaining -= len(records)
            latest_rx_us = records[-1].get("rx_us")
            status = session.status()
            now_us = status.get("now_us")
            if not isinstance(latest_rx_us, int) or not isinstance(now_us, int):
                session._policy_error = "missing_monotonic_timestamp"
                session.close(self.manual_control._automatic_id())
                continue
            age_us = now_us - latest_rx_us
            batch["now_us"] = now_us
            batch["latest_age_ms"] = max(0, age_us) // 1000
            batch["input_fresh"] = age_us >= 0 and \
                age_us <= session._input_freshness_ms * 1000
            try:
                decision = callback(session, batch)
                if not isinstance(decision, dict):
                    raise ControlError("invalid_policy_result",
                                       "policy must return a decision dictionary")
                if batch["gaps"] and decision.get("continue_on_gap") is not True:
                    session._policy_error = "observation_gap"
                    session.close(self.manual_control._automatic_id())
                    continue
                if decision.get("revoke") is True:
                    session.close(self.manual_control._automatic_id())
                    continue
                if not batch["input_fresh"]:
                    session._policy_error = "stale_input"
                    session.close(self.manual_control._automatic_id())
                    continue
                current_status = session.status()
                current_now_us = current_status.get("now_us")
                if not isinstance(current_now_us, int) or \
                        current_now_us - latest_rx_us < 0 or \
                        current_now_us - latest_rx_us > \
                            session._input_freshness_ms * 1000:
                    session._policy_error = "stale_input"
                    session.close(self._automatic_id())
                    continue
                if "rules" in decision:
                    session.apply(decision["rules"], session.generation,
                                  self.manual_control._automatic_id())
                if decision.get("fresh") is True:
                    session.renew(self.manual_control._automatic_id())
            except Exception as exc:
                session._policy_error = type(exc).__name__
                try:
                    session.close(self.manual_control._automatic_id())
                except Exception:
                    pass
        output_stop = self._ensure_output_stop()
        if output_stop is not None:
            output_stop.step()
        self.pump_flow._pump_flow_learning_monitor_step()
        self.pump_flow._pump_flow_calibration_step()
        self._owner_step_pending = session_work_pending or \
            self.machine_data.dispatch_pending()
        return {"processed": processed, "remaining": remaining,
                "sessions": len(self.manual_control._sessions),
                "machine_callbacks": machine_dispatch["delivered"]}
