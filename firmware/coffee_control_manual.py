"""Service sessions, signal claims, and manual controls."""

try:
    from .coffee_control_core import (
        ControlError,
        MANUAL_CONTROL_CLIENTS,
        MANUAL_CONTROL_LEASE_MS,
        MANUAL_CONTROL_REQUESTS,
        MANUAL_CONTROL_SIGNALS,
        MANUAL_HEAT_CYCLE_FRAMES,
        MANUAL_LIGHT_SIGNALS,
        MANUAL_SIGNALS,
        MAX_LEASE_MS,
        MIN_LEASE_MS,
        _compile_service_claim_request,
        _integer,
        _manual_text as _validate_manual_text,
        _serialize_control_api
    )
except ImportError:
    from coffee_control_core import (
        ControlError,
        MANUAL_CONTROL_CLIENTS,
        MANUAL_CONTROL_LEASE_MS,
        MANUAL_CONTROL_REQUESTS,
        MANUAL_CONTROL_SIGNALS,
        MANUAL_HEAT_CYCLE_FRAMES,
        MANUAL_LIGHT_SIGNALS,
        MANUAL_SIGNALS,
        MAX_LEASE_MS,
        MIN_LEASE_MS,
        _compile_service_claim_request,
        _integer,
        _manual_text as _validate_manual_text,
        _serialize_control_api
    )

try:
    from .coffee_control_sessions import (
        ControlSession,
        SignalClaim
    )
except ImportError:
    from coffee_control_sessions import (
        ControlSession,
        SignalClaim
    )

try:
    from .coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_diff
    )
except ImportError:
    from coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_diff
    )

class ManualControl:
    """Own public signal sessions, local claims and manual client receipts."""

    def __init__(self, transport, registry, api_guard, wake_owner):
        self.transport = transport
        self.registry = registry
        self._api_guard = api_guard
        self._wake_owner = wake_owner
        self._sessions = {}
        self._next_request_id = 0
        self._next_service_session = 0
        self._next_owner_id = 0
        self._service_session = None
        self._native_brew_hold = None
        self._owners = {}
        self._manual_clients = {}
        self._manual_requests = []

    def _notify_owner_work(self):
        if callable(self._wake_owner):
            self._wake_owner()

    @_serialize_control_api
    def _ensure_service_session(self):
        session = self._service_session
        if session is not None and not session._closed:
            # An unavailable observation is not evidence of lost authority.
            # Leave the native worker and its independent renewal untouched.
            status = session.status()
            if not isinstance(status, dict):
                raise ControlError("status_invalid", "control status is unavailable")
            lease_expires_us = status.get("lease_expires_us")
            now_us = status.get("now_us")
            if type(status.get("active")) is not bool or \
                    type(status.get("expired")) is not bool or \
                    type(lease_expires_us) is not int or lease_expires_us < 0 or \
                    type(now_us) is not int or now_us < 0:
                raise ControlError("status_invalid", "control status is incomplete")
            lease_live = now_us < lease_expires_us
            if status.get("active") is True and \
                    status.get("expired") is not True and lease_live:
                return session
            reason = "session_expired" if status["expired"] else \
                "lease_elapsed" if not lease_live else "session_inactive"
            self._revoke_native_brew_hold(session.session_id, reason,
                "coffee_control._ensure_service_session")
            try:
                session.close(self._automatic_id())
            except ControlError:
                session._closed = True
                self._sessions.pop(session.session_id, None)
            self._service_session = None
            for claim in self._owners.values():
                claim._released = True
            self._owners = {}
        self._next_service_session += 1
        session_id = "machine-signals-%08x" % self._next_service_session
        session = self._open_service_session(
            session_id, self.transport.runtime_id,
            self.transport.profile_revision, MAX_LEASE_MS)
        self._service_session = session
        return session

    @_serialize_control_api
    def _service_request(self, payload):
        session = self._ensure_service_session()
        request_id = self._automatic_id()
        try:
            receipt = self.transport.service_request(
                session.session_id, request_id, payload)
        except Exception as exc:
            raise ControlError("service_request_failed", str(exc))
        if not isinstance(receipt, dict) or receipt.get("state") != "accepted":
            result_code = receipt.get("control_result") if isinstance(
                receipt, dict) else None
            codes = {1: "invalid_service_request", 2: "service_busy",
                     3: "stale_session", 4: "expired_claim",
                     6: "service_capacity", 7: "descriptor_conflict",
                     8: "override_conflict"}
            code = codes.get(result_code, "service_request_rejected")
            raise ControlError(code, "native rejected the signal service request")
        return receipt

    def _prune_local_claims(self):
        """Drop expired Python handles; native time remains expiry authority."""
        now = _ticks_ms()
        for owner_id, claim in tuple(self._owners.items()):
            if _ticks_diff(now, claim._lease_deadline_ms) >= 0:
                claim._released = True
                self._owners.pop(owner_id, None)

    @_serialize_control_api
    def claim(self, name, signals, lease_ms=1000):
        self._prune_local_claims()
        if not isinstance(name, str) or not name or len(name) > 64:
            raise ControlError("invalid_owner_name",
                               "claim owner name must contain 1..64 characters")
        self._next_owner_id += 1
        if self._next_owner_id > 0xffffffff:
            raise ControlError("owner_sequence_exhausted",
                               "native claim identity sequence is exhausted")
        payload, groups, signal_names = _compile_service_claim_request(
            self._next_owner_id, signals, lease_ms, self.registry)
        self._service_request(payload)
        session = self._service_session
        try:
            session.renew(self._automatic_id(), MAX_LEASE_MS)
        except ControlError:
            try:
                session.close(self._automatic_id())
            except ControlError:
                pass
            raise
        signal_descriptors = {}
        for signal in signal_names:
            try:
                signal_descriptors[signal] = self.registry.signal_descriptor(signal)
            except ValueError as exc:
                raise ControlError("invalid_signal", str(exc))
        claim = SignalClaim(self, name, self._next_owner_id, groups,
                            signal_names, signal_descriptors, lease_ms)
        self._owners[claim.owner_id] = claim
        return claim

    def _close_service_session_if_idle(self):
        if self._owners or self._native_brew_hold is not None or \
                self._service_session is None:
            return
        session = self._service_session
        if not session._closed:
            try:
                session.close(self._automatic_id())
            except ControlError:
                session._closed = True
                self._sessions.pop(session.session_id, None)
        self._service_session = None

    @_serialize_control_api
    def _native_brew_session_for_arm(self, owner_id):
        session = self._ensure_service_session()
        if self._native_brew_hold is not None and \
                self._native_brew_hold.get("session_id") != session.session_id:
            self._revoke_native_brew_hold(
                self._native_brew_hold.get("session_id"), "session_replaced",
                "coffee_control._native_brew_session_for_arm")
        self._native_brew_hold = {
            "session_id": session.session_id,
            "owner_id": owner_id,
        }
        return session

    @_serialize_control_api
    def _native_brew_hold_settle(self, session_id, owner_id):
        hold = self._native_brew_hold
        if hold is not None and hold.get("session_id") == session_id and \
                hold.get("owner_id") == owner_id:
            self._native_brew_hold = None
            self._close_service_session_if_idle()
            return True
        return False

    @_serialize_control_api
    def _native_brew_hold_snapshot(self):
        return None if self._native_brew_hold is None else \
            dict(self._native_brew_hold)

    @_serialize_control_api
    def native_brew_weight_stop(self, shot_id, run_generation,
                                lifecycle_epoch):
        hold = self._native_brew_hold
        if hold is None or hold.get("owner_id") != 0x42525701:
            raise ControlError("native_brew_owner_unavailable",
                               "native brew owner is not armed")
        result = self.transport.brew_weight_stop(hold.get("session_id"),
            shot_id, run_generation, lifecycle_epoch)
        if result.get("command_result") != 0:
            raise ControlError("native_brew_weight_stop_rejected",
                               result.get("reason") or
                               "native brew owner rejected weight stop")
        return result

    @_serialize_control_api
    def _revoke_native_brew_hold(self, session_id, reason="explicit_revoke",
            source="coffee_control._revoke_native_brew_hold"):
        if not isinstance(session_id, str) or not session_id:
            return False
        hold = self._native_brew_hold
        if hold is None or hold.get("session_id") != session_id:
            return False
        self._native_brew_hold = None
        try:
            driver = self.transport._require_driver()
            revoke = getattr(driver, "brew_revoke", None)
            if callable(revoke):
                revoke(session_id, reason, source)
        except Exception:
            pass
        return True

    @_serialize_control_api
    def open(self, session_id, expected_runtime, expected_profile_revision,
             lease_ms=1000):
        return self._open_session(session_id, expected_runtime,
            expected_profile_revision, lease_ms, service_session=False)

    def _open_service_session(self, session_id, expected_runtime,
                              expected_profile_revision, lease_ms=1000):
        return self._open_session(session_id, expected_runtime,
            expected_profile_revision, lease_ms, service_session=True)

    def _open_session(self, session_id, expected_runtime,
                      expected_profile_revision, lease_ms, service_session):
        if expected_runtime != self.transport.runtime_id or \
                expected_profile_revision != self.transport.profile_revision:
            raise ControlError("stale_identity", "control open targets a different runtime or profile")
        if not isinstance(session_id, str) or not session_id or len(session_id) > 63:
            raise ControlError("invalid_session_id", "session ID must contain 1..63 characters")
        lease_ms = _integer(lease_ms, "lease_ms", MIN_LEASE_MS, MAX_LEASE_MS)
        if session_id in self._sessions:
            raise ControlError("session_exists", "session ID is already open")
        try:
            driver = self.transport._require_driver()
            if service_session:
                opened = driver.control_open(session_id, expected_runtime,
                    expected_profile_revision, lease_ms, True)
            else:
                opened = driver.control_open(session_id, expected_runtime,
                    expected_profile_revision, lease_ms)
        except Exception as exc:
            raise ControlError("open_failed", str(exc))
        session = ControlSession(self, session_id, lease_ms, opened)
        self._sessions[session_id] = session
        self._notify_owner_work()
        return session

    @_serialize_control_api
    def _automatic_id(self):
        for session in self._sessions.values():
            if session._max_request_id > self._next_request_id:
                self._next_request_id = session._max_request_id
        self._next_request_id += 1
        if self._next_request_id > 0x7fffffff:
            raise ControlError("request_sequence_exhausted",
                               "control request sequence is exhausted")
        return self._next_request_id

    @staticmethod
    def _manual_text(value, name):
        return _validate_manual_text(value, name)

    def _manual_available(self):
        if not callable(getattr(self.transport, "service_request", None)):
            return False, "native service request transport is unavailable"
        try:
            driver = self.transport._require_driver()
        except Exception as exc:
            return False, str(exc)[:160]
        for method in ("control_open", "control_service", "control_renew",
                       "control_close"):
            if not callable(getattr(driver, method, None)):
                return False, "native control operation %s is unavailable" % method
        return True, None

    def _manual_expire(self):
        """Forget locally expired handles without querying or renewing native state."""
        self._prune_local_claims()
        now = _ticks_ms()
        for client_id, state in tuple(self._manual_clients.items()):
            for group, claim in tuple(state["claims"].items()):
                if claim._released or \
                        _ticks_diff(now, claim._lease_deadline_ms) >= 0:
                    self._manual_drop_group(state, group)
            if not state["claims"] and not state["signals"] and \
                    state["heat_percent"] is None:
                self._manual_clients.pop(client_id, None)

    @staticmethod
    def _manual_drop_group(state, group):
        state["claims"].pop(group, None)
        state["uncertain"].discard(group)
        if group == "lights":
            for name in MANUAL_LIGHT_SIGNALS:
                state["signals"].pop(name, None)
        elif group == "heat":
            state["heat_percent"] = None
        else:
            state["signals"].pop(group, None)

    def _manual_state(self, client_id, create=False):
        state = self._manual_clients.get(client_id)
        if state is None and create:
            if len(self._manual_clients) >= MANUAL_CONTROL_CLIENTS:
                raise ControlError("manual_client_capacity",
                                   "manual control client capacity is full")
            state = {"claims": {}, "signals": {}, "heat_percent": None,
                     "uncertain": set()}
            self._manual_clients[client_id] = state
        return state

    @staticmethod
    def _manual_remaining(claim, now):
        if claim is None or claim._released:
            return 0
        return max(0, _ticks_diff(claim._lease_deadline_ms, now))

    def manual_snapshot(self):
        return self._manual_snapshot_direct()

    @_serialize_control_api
    def _manual_snapshot_direct(self):
        """Return current manual ownership without opening or renewing a lease."""
        self._manual_expire()
        available, reason = self._manual_available()
        now = _ticks_ms()
        signals = {}
        for name in MANUAL_SIGNALS:
            current = None
            for client_id, state in self._manual_clients.items():
                if name not in state["signals"]:
                    continue
                group = "lights" if name in MANUAL_LIGHT_SIGNALS else name
                claim = state["claims"].get(group)
                if claim is None or claim._released:
                    continue
                current = {
                    "mode": "on" if state["signals"][name] else "off",
                    "remaining_ms": self._manual_remaining(claim, now),
                    "client_id": client_id,
                }
                if group in state["uncertain"]:
                    current["uncertain"] = True
                break
            if current is None:
                current = {"mode": "auto", "remaining_ms": 0,
                           "client_id": None}
            signals[name] = current

        heat = {"mode": "auto", "percent": None, "remaining_ms": 0,
                "client_id": None}
        for client_id, state in self._manual_clients.items():
            claim = state["claims"].get("heat")
            if claim is None or state["heat_percent"] is None or claim._released:
                continue
            heat = {"mode": "manual", "percent": state["heat_percent"],
                    "remaining_ms": self._manual_remaining(claim, now),
                    "client_id": client_id}
            if "heat" in state["uncertain"]:
                heat["uncertain"] = True
            break

        snapshot = {
            "available": available,
            "runtime_id": self.transport.runtime_id,
            "profile_revision": self.transport.profile_revision,
            "lease_ms": MANUAL_CONTROL_LEASE_MS,
            "heat_lease_ms": MANUAL_CONTROL_LEASE_MS,
            "signals": signals,
            "heat": heat,
            "requests": [],
        }
        if reason is not None:
            snapshot["reason"] = reason
        for record in reversed(self._manual_requests):
            item = {"request_id": record["request_id"],
                    "client_id": record["client_id"],
                    "state": record["state"]}
            if "error" in record:
                item["error"] = dict(record["error"])
            snapshot["requests"].append(item)
        return snapshot

    def _manual_action(self, action):
        if not isinstance(action, dict) or \
                set(action.keys()) - {"action", "signal", "value"}:
            raise ControlError("invalid_manual_action",
                               "manual action must contain only action, signal and value")
        kind = action.get("action")
        if kind not in ("set", "renew", "release"):
            raise ControlError("invalid_manual_action",
                               "action must be set, renew or release")
        if kind != "set":
            if action.get("signal") is not None or action.get("value") is not None:
                raise ControlError("invalid_manual_action",
                                   "renew and release do not take a signal value")
            return {"action": kind}
        signal = action.get("signal")
        if signal not in MANUAL_CONTROL_SIGNALS:
            raise ControlError("invalid_manual_signal",
                               "signal is not available for direct control")
        value = action.get("value")
        if signal == "heater_request":
            if value != "auto":
                value = _integer(value, "heat_percent", 0, 100)
                if value % 5:
                    raise ControlError("invalid_heat_percent",
                                       "heater request percent must use 5 percent steps")
        elif value not in ("auto", "on", "off"):
            raise ControlError("invalid_manual_value",
                               "signal value must be auto, on or off")
        return {"action": kind, "signal": signal, "value": value}

    def _manual_response(self, record, duplicate=False):
        snapshot = self.manual_snapshot()
        snapshot["request_id"] = record["request_id"]
        result = {"state": record["state"]}
        if "error" in record:
            result["error"] = dict(record["error"])
        snapshot["result"] = result
        if duplicate:
            snapshot["duplicate"] = True
        return snapshot

    def manual_command(self, runtime_id, client_id, request_id, action):
        return self._manual_command_direct(
            runtime_id, client_id, request_id, action)

    @_serialize_control_api
    def _manual_command_direct(self, runtime_id, client_id, request_id,
                               action):
        """Apply one idempotency-keyed manual operation through native claims."""
        if runtime_id != self.transport.runtime_id:
            raise ControlError("stale_runtime",
                               "manual control request targets another runtime")
        client_id = self._manual_text(client_id, "client_id")
        request_id = self._manual_text(request_id, "request_id")
        normalized = self._manual_action(action)
        fingerprint = (runtime_id, normalized.get("action"),
                       normalized.get("signal"), normalized.get("value"))
        for old in self._manual_requests:
            if old["client_id"] == client_id and \
                    old["request_id"] == request_id:
                if old["fingerprint"] != fingerprint:
                    raise ControlError("request_id_conflict",
                                       "request id was already used for another action")
                return self._manual_response(old, duplicate=True)

        record = {"client_id": client_id, "request_id": request_id,
                  "fingerprint": fingerprint, "state": "unknown"}
        self._manual_requests.append(record)
        while len(self._manual_requests) > MANUAL_CONTROL_REQUESTS:
            self._manual_requests.pop(0)
        try:
            available, reason = self._manual_available()
            if not available:
                raise ControlError("native_control_unavailable", reason)
            kind = normalized["action"]
            if kind == "set":
                if normalized["signal"] == "heater_request":
                    self._manual_set_heat(client_id, normalized["value"])
                else:
                    self._manual_set_signal(client_id, normalized["signal"],
                                             normalized["value"])
            elif kind == "renew":
                self._manual_renew_client(client_id)
            else:
                self._manual_release_client(client_id)
            record["state"] = "accepted"
            record.pop("error", None)
            return self._manual_response(record)
        except ControlError as exc:
            record["state"] = "unknown" if exc.code in (
                "service_request_failed", "open_failed", "renew_failed",
                "close_failed") else "failed"
            record["error"] = {"code": exc.code, "message": str(exc)[:160]}
            raise
        except Exception as exc:
            record["state"] = "unknown"
            record["error"] = {"code": "manual_control_unknown",
                                "message": str(exc)[:160]}
            raise ControlError("manual_control_unknown", str(exc))

    def _manual_owner_conflict(self, signal, client_id):
        for other_id, state in self._manual_clients.items():
            if other_id != client_id and signal in state["signals"]:
                raise ControlError("manual_signal_conflict",
                                   "signal is already owned by another client")
            if signal == "heater_request" and other_id != client_id and \
                    state["heat_percent"] is not None:
                raise ControlError("manual_signal_conflict",
                                   "heater request is already owned by another client")

    @staticmethod
    def _manual_hold(claim, signal_values):
        return claim.program([{"values": signal_values,
                               "duration_frames": 1}], hold=True)

    def _manual_release_group(self, state, group):
        claim = state["claims"].get(group)
        if claim is None:
            self._manual_drop_group(state, group)
            return {"state": "already_released"}
        result = claim.release()
        self._manual_drop_group(state, group)
        return result

    def _manual_set_signal(self, client_id, signal, value):
        self._manual_expire()
        self._manual_owner_conflict(signal, client_id)
        state = self._manual_state(client_id, create=value != "auto")
        if state is None:
            return
        enabled = value != "auto"
        encoded = value == "on"
        if signal in MANUAL_LIGHT_SIGNALS:
            old_values = dict((name, state["signals"][name])
                              for name in MANUAL_LIGHT_SIGNALS
                              if name in state["signals"])
            new_values = dict(old_values)
            if enabled:
                new_values[signal] = encoded
            else:
                new_values.pop(signal, None)
            claim = state["claims"].get("lights")
            if claim is not None and set(old_values) == set(new_values):
                if new_values:
                    try:
                        self._manual_hold(claim, new_values)
                    except ControlError as exc:
                        if exc.code == "service_request_failed":
                            state["uncertain"].add("lights")
                        raise
                    state["signals"].update(new_values)
                    state["uncertain"].discard("lights")
                return
            if claim is not None:
                self._manual_release_group(state, "lights")
            if not new_values:
                return
            claim = self.claim("manual-lights", tuple(new_values),
                               MANUAL_CONTROL_LEASE_MS)
            try:
                self._manual_hold(claim, new_values)
            except ControlError as exc:
                if exc.code == "service_request_failed":
                    state["claims"]["lights"] = claim
                    state["signals"].update(new_values)
                    state["uncertain"].add("lights")
                else:
                    try:
                        claim.release()
                    except ControlError:
                        pass
                raise
            state["claims"]["lights"] = claim
            state["signals"].update(new_values)
            state["uncertain"].discard("lights")
            return

        claim = state["claims"].get(signal)
        if not enabled:
            if claim is not None:
                self._manual_release_group(state, signal)
            else:
                state["signals"].pop(signal, None)
            return
        if claim is None:
            claim = self.claim("manual-signal", (signal,),
                               MANUAL_CONTROL_LEASE_MS)
            try:
                self._manual_hold(claim, {signal: encoded})
            except ControlError as exc:
                if exc.code == "service_request_failed":
                    state["claims"][signal] = claim
                    state["signals"][signal] = encoded
                    state["uncertain"].add(signal)
                else:
                    try:
                        claim.release()
                    except ControlError:
                        pass
                raise
            state["claims"][signal] = claim
            state["signals"][signal] = encoded
            state["uncertain"].discard(signal)
            return
        try:
            self._manual_hold(claim, {signal: encoded})
        except ControlError as exc:
            if exc.code == "service_request_failed":
                state["uncertain"].add(signal)
            raise
        state["signals"][signal] = encoded
        state["uncertain"].discard(signal)

    def _manual_set_heat(self, client_id, value):
        self._manual_expire()
        self._manual_owner_conflict("heater_request", client_id)
        state = self._manual_state(client_id, create=value != "auto")
        if state is None:
            return
        claim = state["claims"].get("heat")
        if value == "auto":
            if claim is not None:
                self._manual_release_group(state, "heat")
            else:
                state["heat_percent"] = None
            return
        if claim is None:
            claim = self.claim("manual-heater", ("heater_request",),
                               MANUAL_CONTROL_LEASE_MS)
        if value in (0, 100):
            steps = [{"values": {"heater_request": value == 100},
                      "duration_frames": 1}]
            hold, repeat = True, False
        else:
            on_frames = value // 5
            off_frames = MANUAL_HEAT_CYCLE_FRAMES - on_frames
            steps = [
                {"values": {"heater_request": True},
                 "duration_frames": on_frames},
                {"values": {"heater_request": False},
                 "duration_frames": off_frames},
            ]
            hold, repeat = False, True
        try:
            claim.program(steps, repeat=repeat, hold=hold)
        except ControlError as exc:
            if exc.code == "service_request_failed":
                state["claims"]["heat"] = claim
                state["heat_percent"] = value
                state["uncertain"].add("heat")
            elif state["claims"].get("heat") is not claim:
                try:
                    claim.release()
                except ControlError:
                    pass
            raise
        state["claims"]["heat"] = claim
        state["heat_percent"] = value
        state["uncertain"].discard("heat")
        try:
            # A new explicit Apply gets a fresh heater lease after its program
            # is accepted. The independent action=renew path still skips heat.
            claim.renew(MANUAL_CONTROL_LEASE_MS)
        except ControlError as exc:
            if claim._released:
                self._manual_drop_group(state, "heat")
            elif exc.code in ("service_request_failed", "renew_failed",
                              "open_failed", "close_failed"):
                state["uncertain"].add("heat")
            raise

    def _manual_renew_client(self, client_id):
        self._manual_expire()
        state = self._manual_state(client_id)
        if state is None:
            return
        failures = []
        for group, claim in tuple(state["claims"].items()):
            if group == "heat":
                continue
            try:
                claim.renew(MANUAL_CONTROL_LEASE_MS)
            except ControlError as exc:
                if claim._released:
                    self._manual_drop_group(state, group)
                else:
                    failures.append(exc)
                    if exc.code == "service_request_failed":
                        state["uncertain"].add(group)
        if failures:
            error = failures[0]
            if any(item.code == "service_request_failed" for item in failures):
                raise ControlError("service_request_failed",
                                   "one or more manual leases could not be reconciled")
            raise ControlError(error.code,
                               "one or more manual leases could not be renewed")

    def _manual_release_client(self, client_id):
        self._manual_expire()
        state = self._manual_state(client_id)
        if state is None:
            return
        failures = []
        for group in tuple(state["claims"]):
            try:
                self._manual_release_group(state, group)
            except ControlError as exc:
                state["uncertain"].add(group)
                failures.append(exc)
        if failures:
            if any(exc.code == "service_request_failed" for exc in failures):
                raise ControlError("service_request_failed",
                                   "one or more manual claims could not be reconciled")
            raise ControlError(failures[0].code,
                               "one or more manual claims could not be released")


class _ControlManualMixin:
    """Public ControlService operations over the manual owner."""

    def open(self, session_id, expected_runtime, expected_profile_revision,
             lease_ms=1000):
        return self.manual_control.open(
            session_id, expected_runtime, expected_profile_revision, lease_ms)

    def claim(self, name, signals, lease_ms=1000):
        return self.manual_control.claim(name, signals, lease_ms)

    def manual_snapshot(self):
        if self._owner_state in ("starting", "ready") and \
                not self._owner_is_current():
            request = self.submit_manual_snapshot()
            return self._wait_owner_request(request)
        if self._owner_state in ("starting", "failed") and \
                not self._owner_is_current():
            raise ControlError("control_worker_unavailable",
                               "control worker is not available")
        return self.manual_control.manual_snapshot()

    def manual_command(self, runtime_id, client_id, request_id, action):
        if self._owner_state in ("starting", "ready") and \
                not self._owner_is_current():
            request = self.submit_manual_command(
                runtime_id, client_id, request_id, action)
            return self._wait_owner_request(request)
        if self._owner_state in ("starting", "failed") and \
                not self._owner_is_current():
            raise ControlError("control_worker_unavailable",
                               "control worker is not available")
        return self.manual_control.manual_command(
            runtime_id, client_id, request_id, action)

    def _native_brew_session_for_arm(self, owner_id):
        return self.manual_control._native_brew_session_for_arm(owner_id)

    def native_brew_weight_stop(self, shot_id, run_generation,
                                lifecycle_epoch):
        return self.manual_control.native_brew_weight_stop(
            shot_id, run_generation, lifecycle_epoch)

    def _native_brew_hold_settle(self, session_id, owner_id):
        return self.manual_control._native_brew_hold_settle(
            session_id, owner_id)

    def _native_brew_hold_snapshot(self):
        return self.manual_control._native_brew_hold_snapshot()

    def _revoke_native_brew_hold(self, session_id, reason="explicit_revoke",
                                 source="coffee_control._revoke_native_brew_hold"):
        return self.manual_control._revoke_native_brew_hold(
            session_id, reason, source)
