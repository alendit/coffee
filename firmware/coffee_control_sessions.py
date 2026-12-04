"""Independent control session and signal-claim value owners."""

try:
    from .coffee_control_core import (
        ControlError,
        DIRECTIONS,
        MAX_INJECTION_DEADLINE_MS,
        MAX_LEASE_MS,
        MAX_NATIVE_RECEIPTS,
        MAX_POLL_EVENTS,
        MIN_INJECTION_DEADLINE_MS,
        MIN_LEASE_MS,
        _compile_plan,
        _compile_service_program_request,
        _compile_simple_service_request,
        _descriptor_equal,
        _integer,
        _serialize_control_api
    )
except ImportError:
    from coffee_control_core import (
        ControlError,
        DIRECTIONS,
        MAX_INJECTION_DEADLINE_MS,
        MAX_LEASE_MS,
        MAX_NATIVE_RECEIPTS,
        MAX_POLL_EVENTS,
        MIN_INJECTION_DEADLINE_MS,
        MIN_LEASE_MS,
        _compile_plan,
        _compile_service_program_request,
        _compile_simple_service_request,
        _descriptor_equal,
        _integer,
        _serialize_control_api
    )

try:
    from .coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_add
    )
except ImportError:
    from coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_add
    )

class ControlSession:
    def __init__(self, manual_control, session_id, lease_ms, opened):
        self.manual_control = manual_control
        self.registry = manual_control.registry
        self._api_guard = manual_control._api_guard
        self.session_id = session_id
        self.lease_ms = lease_ms
        self.generation = opened.get("generation", 0)
        self.run_generation = opened.get("run_generation")
        self._signals = {}
        self._rules = []
        self._descriptors = {}
        self._last_observation_sequence = 0
        self._last_lost_count = 0
        self._callback = None
        self._input_freshness_ms = None
        self._closed = False
        self._policy_error = None
        self._last_receipts = {}
        self._receipt_order = []
        self._max_request_id = 0

    def _driver(self, allow_closed=False):
        if self._closed and not allow_closed:
            raise ControlError("session_closed", "control session is closed")
        return self.manual_control.transport._require_driver()

    def _remember_receipt(self, request_id, receipt):
        if request_id not in self._last_receipts:
            self._receipt_order.append(request_id)
        self._last_receipts[request_id] = receipt
        while len(self._receipt_order) > MAX_NATIVE_RECEIPTS:
            oldest = self._receipt_order.pop(0)
            self._last_receipts.pop(oldest, None)

    def _request(self, request_id):
        request_id = _integer(request_id, "request_id", 1, 0x7fffffff)
        if request_id > self._max_request_id:
            self._max_request_id = request_id
        return request_id

    def _publish(self, rules, signals, expected_generation, request_id,
                 descriptors):
        expected_generation = _integer(expected_generation, "generation", 0,
                                       0xffffffff)
        request_id = self._request(request_id)
        payload, _, selected_descriptors = _compile_plan(
            rules, signals, descriptors, self.registry)
        try:
            receipt = self._driver().control_publish(
                self.session_id, expected_generation, request_id, payload)
        except ControlError:
            raise
        except Exception as exc:
            raise ControlError("publish_failed", str(exc))
        if not isinstance(receipt, dict):
            raise ControlError("invalid_receipt", "native publish receipt is invalid")
        if receipt.get("duplicate") is True:
            next_generation = receipt.get("generation", self.generation)
            if next_generation > self.generation:
                try:
                    current = self._driver().control_status(self.session_id)
                except Exception:
                    current = {}
                if current.get("generation") == next_generation:
                    self.generation = next_generation
                    self._rules = list(rules)
                    self._signals = dict(signals)
                    self._descriptors = selected_descriptors
            self._remember_receipt(request_id, receipt)
            return receipt
        if receipt.get("state") != "accepted":
            raise ControlError(receipt.get("error") or "publish_failed",
                               "native rejected the control plan")
        next_generation = receipt.get("generation", expected_generation)
        if next_generation <= self.generation:
            raise ControlError("invalid_receipt", "native generation moved unexpectedly")
        self.generation = next_generation
        self._rules = list(rules)
        self._signals = dict(signals)
        self._descriptors = selected_descriptors
        self._remember_receipt(request_id, receipt)
        return receipt

    @_serialize_control_api
    def apply(self, rules, expected_generation, request_id, descriptors=None):
        """Replace the authored rule set after validating the complete plan."""
        return self._publish(list(rules), {}, expected_generation, request_id,
                             descriptors)

    @_serialize_control_api
    def observe(self, direction, frame_descriptor, expected_generation,
                request_id):
        """Admit a direction descriptor for bounded ingress observations only."""
        if direction not in DIRECTIONS:
            raise ControlError("invalid_direction", "descriptor direction is invalid")
        descriptors = dict(self._descriptors)
        descriptors[direction] = frame_descriptor
        return self._publish(self._rules, self._signals, expected_generation,
                             request_id, descriptors)

    @_serialize_control_api
    def set(self, signal, value, expected_generation, request_id):
        """Set one named field while preserving the other current overrides."""
        next_signals = dict(self._signals)
        next_signals[signal] = value
        try:
            signal_descriptor = self.registry.signal_descriptor(signal)
        except ValueError as exc:
            raise ControlError("invalid_signal", str(exc))
        descriptors = dict(self._descriptors)
        direction = signal_descriptor["direction"]
        descriptors[direction] = signal_descriptor["frame_descriptor"]
        return self._publish(self._rules, next_signals,
                             expected_generation, request_id, descriptors)

    @_serialize_control_api
    def clear(self, signal, expected_generation, request_id):
        next_signals = dict(self._signals)
        if signal not in next_signals:
            raise ControlError("unknown_override", "named override is not active")
        del next_signals[signal]
        try:
            signal_descriptor = self.registry.signal_descriptor(signal)
        except ValueError as exc:
            raise ControlError("invalid_signal", str(exc))
        direction = signal_descriptor["direction"]
        descriptors = dict(self._descriptors)
        current = descriptors.get(direction)
        declared = signal_descriptor["frame_descriptor"]
        if current is not None and not _descriptor_equal(current, declared):
            raise ControlError("descriptor_conflict",
                               "signal uses a different direction descriptor")
        descriptors[direction] = declared
        return self._publish(self._rules, next_signals,
                             expected_generation, request_id, descriptors)

    @_serialize_control_api
    def inject(self, direction, frame, request_id, deadline_ms=1000):
        if direction not in DIRECTIONS:
            raise ControlError("invalid_direction", "injection direction is invalid")
        descriptor = self._descriptors.get(direction)
        if descriptor is None:
            raise ControlError("descriptor_required",
                               "injection direction has no admitted descriptor")
        if not self.registry.validate_frame(descriptor, frame):
            raise ControlError("invalid_frame", "injected bytes are not a valid frame")
        request_id = self._request(request_id)
        deadline_ms = _integer(deadline_ms, "injection_deadline_ms",
                               MIN_INJECTION_DEADLINE_MS,
                               MAX_INJECTION_DEADLINE_MS)
        try:
            receipt = self._driver().control_inject(
                self.session_id, direction, bytes(frame), request_id, deadline_ms)
        except Exception as exc:
            raise ControlError("inject_failed", str(exc))
        if not isinstance(receipt, dict) or receipt.get("state") not in (
                "queued", "started", "completed", "partial"):
            error = receipt.get("error") if isinstance(receipt, dict) else None
            raise ControlError(error or "inject_failed",
                               "native rejected the control injection")
        self._remember_receipt(request_id, receipt)
        return receipt

    @_serialize_control_api
    def poll(self, limit=MAX_POLL_EVENTS):
        limit = _integer(limit, "poll_limit", 1, MAX_POLL_EVENTS)
        try:
            result = self._driver().control_poll(self.session_id, limit)
        except Exception as exc:
            raise ControlError("poll_failed", str(exc))
        if isinstance(result, list):
            records, lost = result, self._last_lost_count
        elif isinstance(result, dict):
            records = result.get("records", [])
            lost = result.get("lost", self._last_lost_count)
        else:
            raise ControlError("invalid_poll", "native poll response is invalid")
        if len(records) > limit:
            raise ControlError("invalid_poll", "native poll exceeded its event bound")
        gaps = []
        for record in records:
            sequence = record.get("sequence")
            if not isinstance(sequence, int) or sequence <= 0:
                raise ControlError("invalid_poll", "observation sequence is invalid")
            if self._last_observation_sequence and \
                    sequence != self._last_observation_sequence + 1:
                gaps.append({"expected": self._last_observation_sequence + 1,
                             "actual": sequence})
            self._last_observation_sequence = sequence
        if lost > self._last_lost_count and not gaps:
            gaps.append({"lost": lost - self._last_lost_count})
        self._last_lost_count = lost
        return {"records": records, "gaps": gaps, "lost": lost}

    @_serialize_control_api
    def renew(self, request_id, lease_ms=None):
        request_id = self._request(request_id)
        lease_ms = self.lease_ms if lease_ms is None else _integer(
            lease_ms, "lease_ms", MIN_LEASE_MS, MAX_LEASE_MS)
        try:
            receipt = self._driver().control_renew(
                self.session_id, request_id, lease_ms)
        except Exception as exc:
            raise ControlError("renew_failed", str(exc))
        if not isinstance(receipt, dict) or receipt.get("state") != "accepted":
            error = receipt.get("error") if isinstance(receipt, dict) else None
            raise ControlError(error or "renew_failed",
                               "native rejected the control lease renewal")
        if receipt.get("duplicate") is True:
            self._remember_receipt(request_id, receipt)
            return receipt
        self.lease_ms = lease_ms
        self._remember_receipt(request_id, receipt)
        return receipt

    @_serialize_control_api
    def status(self):
        try:
            return self._driver(allow_closed=True).control_status(self.session_id)
        except Exception as exc:
            raise ControlError("status_failed", str(exc))

    @_serialize_control_api
    def receipt(self, request_id):
        request_id = self._request(request_id)
        try:
            value = self._driver(allow_closed=True).control_receipt(
                self.session_id, request_id)
        except Exception as exc:
            raise ControlError("receipt_failed", str(exc))
        if isinstance(value, dict) and value.get("request_id") == request_id:
            self._remember_receipt(request_id, value)
        return value

    def close(self, request_id):
        self._api_guard.acquire()
        try:
            request_id = self._request(request_id)
            self.manual_control._revoke_native_brew_hold(self.session_id,
                "explicit_close", "coffee_control.ControlSession.close")
            try:
                receipt = self._driver(allow_closed=True).control_close(
                    self.session_id, request_id)
            except Exception as exc:
                raise ControlError("close_failed", str(exc))
            if not isinstance(receipt, dict) or receipt.get("state") != "closed":
                error = receipt.get("error") if isinstance(receipt, dict) else None
                raise ControlError(error or "close_failed",
                                   "native rejected the control close")
            self._remember_receipt(request_id, receipt)
            self._closed = True
            self.manual_control._sessions.pop(self.session_id, None)
        finally:
            self._api_guard.release()
        self.manual_control._notify_owner_work()
        return receipt

    def on_policy(self, callback, input_freshness_ms=250):
        if callback is not None and not callable(callback):
            raise ControlError("invalid_callback", "policy callback must be callable or None")
        if callback is not None:
            input_freshness_ms = _integer(input_freshness_ms,
                "input_freshness_ms", 1, MAX_LEASE_MS)
        else:
            input_freshness_ms = None
        self._api_guard.acquire()
        try:
            changed = self._callback is not callback
            self._callback = callback
            self._input_freshness_ms = input_freshness_ms
        finally:
            self._api_guard.release()
        if changed:
            self.manual_control._notify_owner_work()
        return callback

class SignalClaim:
    """One native mask owner with an independent lease and frame program."""

    def __init__(self, manual_control, name, owner_id, groups, signal_names,
                 signal_descriptors, lease_ms):
        self.manual_control = manual_control
        self._api_guard = manual_control._api_guard
        self.name = name
        self.owner_id = owner_id
        self.groups = groups
        self.signal_names = signal_names
        self.signal_descriptors = signal_descriptors
        self.lease_ms = lease_ms
        self._lease_deadline_ms = _ticks_add(_ticks_ms(), lease_ms)
        self._released = False

    def _require_live(self):
        if self._released:
            raise ControlError("claim_released", "signal claim has been released")

    @_serialize_control_api
    def program(self, steps, direction=None, after_frames=0,
                repeat=False, hold=False, auto_stop_context=None):
        self._require_live()
        if direction is None:
            directions = []
            for name in self.signal_names:
                value = self.signal_descriptors[name]["direction"]
                if value not in directions:
                    directions.append(value)
            if len(directions) != 1:
                raise ControlError("direction_required",
                                   "select one direction for this frame program")
            direction = directions[0]
        payload = _compile_service_program_request(
            self.owner_id, direction, self.signal_names,
            self.signal_descriptors, steps, after_frames, repeat, hold,
            self.manual_control.registry, auto_stop_context)
        return self.manual_control._service_request(payload)

    schedule = program

    @_serialize_control_api
    def cancel(self):
        self._require_live()
        try:
            return self.manual_control._service_request(
                _compile_simple_service_request(3, self.owner_id))
        except ControlError as exc:
            if exc.code not in ("expired_claim", "stale_session"):
                raise
            self._released = True
            self.manual_control._owners.pop(self.owner_id, None)
            self.manual_control._close_service_session_if_idle()
            return {"state": "expired"}

    @_serialize_control_api
    def renew(self, lease_ms=None):
        self._require_live()
        lease_ms = self.lease_ms if lease_ms is None else _integer(
            lease_ms, "lease_ms", MIN_LEASE_MS, MAX_LEASE_MS)
        session = self.manual_control._ensure_service_session()
        self._require_live()
        session.renew(self.manual_control._automatic_id(), MAX_LEASE_MS)
        try:
            result = self.manual_control._service_request(
                _compile_simple_service_request(4, self.owner_id, lease_ms))
        except ControlError as exc:
            if exc.code in ("expired_claim", "stale_session"):
                self._released = True
                self.manual_control._owners.pop(self.owner_id, None)
                self.manual_control._close_service_session_if_idle()
            raise
        session.renew(self.manual_control._automatic_id(), MAX_LEASE_MS)
        self.lease_ms = lease_ms
        self._lease_deadline_ms = _ticks_add(_ticks_ms(), lease_ms)
        return result

    @_serialize_control_api
    def release(self):
        self._require_live()
        try:
            result = self.manual_control._service_request(
                _compile_simple_service_request(5, self.owner_id))
        except ControlError as exc:
            if exc.code not in ("expired_claim", "stale_session"):
                raise
            result = {"state": "expired"}
        self._released = True
        self.manual_control._owners.pop(self.owner_id, None)
        self.manual_control._close_service_session_if_idle()
        return result
