"""Bounded owner requests, wakeups, waiters, and release processing."""

try:
    from .coffee_control_core import (
        CONTROL_OWNER_QUEUE_CAPACITY,
        CONTROL_OWNER_RELEASE_CAPACITY,
        CONTROL_OWNER_SYNC_WAIT_MS,
        ControlError
    )
except ImportError:
    from coffee_control_core import (
        CONTROL_OWNER_QUEUE_CAPACITY,
        CONTROL_OWNER_RELEASE_CAPACITY,
        CONTROL_OWNER_SYNC_WAIT_MS,
        ControlError
    )

try:
    from .native_transport import (
        CONTROL_OWNER_WAKE_FLOW_LEARNING,
        CONTROL_OWNER_WAKE_UI
    )
except ImportError:
    from native_transport import (
        CONTROL_OWNER_WAKE_FLOW_LEARNING,
        CONTROL_OWNER_WAKE_UI
    )

try:
    from .coffee_control_flow_settings import (
        normalize_target_flow_settings
    )
except ImportError:
    from coffee_control_flow_settings import (
        normalize_target_flow_settings
    )

try:
    from .coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_add,
        _ticks_diff,
        _thread,
        time
    )
except ImportError:
    from coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_add,
        _ticks_diff,
        _thread,
        time
    )

class _ControlOwnerQueueMixin:
    def _acquire_control_api(self):
        self._api_guard.acquire()

    def _release_control_api(self):
        self._api_guard.release()

    def owner_started(self):
        if self._owner_lock is None:
            self._owner_thread_id = None
            self._owner_state = "ready"
            return
        self._owner_lock.acquire()
        try:
            self._owner_thread_id = _thread.get_ident() if _thread is not None else None
            self._owner_state = "ready"
            self._owner_error = None
            self._owner_waiting = False
        finally:
            self._owner_lock.release()

    def owner_starting(self):
        if self._owner_lock is None:
            return False
        if not self._owner_lock.acquire(0):
            return False
        try:
            if self._owner_state != "stopped":
                return self._owner_state in ("starting", "ready")
            self._owner_state = "starting"
            self._owner_waiting = False
            return True
        finally:
            self._owner_lock.release()

    def owner_failed(self, error):
        if self._owner_lock is None:
            self._owner_state = "failed"
            self._owner_error = type(error).__name__
            self._owner_waiting = False
            return
        waiters = []
        self._owner_lock.acquire()
        try:
            self._owner_state = "failed"
            self._owner_error = type(error).__name__
            self._owner_waiting = False
            for request in self._owner_requests:
                request["error"] = ControlError(
                    "control_worker_failed", self._owner_error)
                request["state"] = "complete"
                waiters.extend(request.get("_waiters", ()))
                request["_waiters"] = []
            self._owner_requests = []
            self._owner_requests_pending = False
        finally:
            self._owner_lock.release()
        self._notify_owner_request_waiters(waiters)

    def bind_ui_wakeup(self, waiter):
        self._owner_ui_wake = waiter if callable(
            getattr(waiter, "set", None)) else None

    def bind_asyncio_wake_main_task(self, callback):
        self._asyncio_wake_main_task = callback if callable(callback) else None

    def register_owner_request_waiter(self, request, waiter):
        """Attach one event-loop waiter and return whether it is already done."""
        if self._owner_lock is None:
            if request.get("state") == "complete":
                return True
            request.setdefault("_waiters", []).append(waiter)
            return False
        self._owner_lock.acquire()
        try:
            if request.get("state") == "complete":
                return True
            request.setdefault("_waiters", []).append(waiter)
            return False
        finally:
            self._owner_lock.release()

    def owner_request_wait_status(self, request):
        if self._owner_lock is None:
            return request["state"], request["result"], request["error"]
        self._owner_lock.acquire()
        try:
            return request["state"], request["result"], request["error"]
        finally:
            self._owner_lock.release()

    def unregister_owner_request_waiter(self, request, waiter):
        if self._owner_lock is not None:
            self._owner_lock.acquire()
        try:
            waiters = request.get("_waiters", ())
            try:
                waiters.remove(waiter)
            except ValueError:
                pass
        finally:
            if self._owner_lock is not None:
                self._owner_lock.release()

    def _notify_owner_request_waiters(self, waiters):
        notified = False
        for waiter in waiters:
            try:
                waiter.set()
                notified = True
            except Exception:
                pass
        if notified and callable(self._asyncio_wake_main_task):
            try:
                self._asyncio_wake_main_task()
            except Exception:
                pass

    def owner_status(self):
        if self._owner_lock is None:
            owner_state = self._owner_state
            owner_error = self._owner_error
            queue_depth = 0
            pending_releases = len(self._owner_releases)
            release_error = self._owner_release_error
            metrics = self._owner_metrics
            idle_waiting = self._owner_waiting
        else:
            self._owner_lock.acquire()
            try:
                owner_state = self._owner_state
                owner_error = self._owner_error
                queue_depth = len(self._owner_requests)
                pending_releases = len(self._owner_releases)
                release_error = self._owner_release_error
                metrics = self._owner_metrics
                idle_waiting = self._owner_waiting
            finally:
                self._owner_lock.release()
        dispatch_metrics = getattr(self.machine_data, "dispatch_metrics", None)
        machine_dispatch = dispatch_metrics() if callable(dispatch_metrics) else {}
        return {"state": owner_state, "error": owner_error,
                "idle_waiting": idle_waiting,
                "heartbeat_ms": metrics[0],
                "last_step_us": metrics[1],
                "max_step_us": metrics[2],
                "overruns": metrics[3], "queue_depth": queue_depth,
                "pending_releases": pending_releases,
                "release_error": release_error,
                "cycle_gap_last_us": metrics[4],
                "cycle_gap_max_us": metrics[5],
                "subphase_last_us": {"release": metrics[6],
                    "request": metrics[8], "control_step": metrics[10],
                    "brew_temperature": metrics[12]},
                "subphase_max_us": {"release": metrics[7],
                    "request": metrics[9], "control_step": metrics[11],
                    "brew_temperature": metrics[13]},
                "machine_dispatch": machine_dispatch}

    def record_owner_step(self, heartbeat_ms, duration_us, overrun=False,
                          subphases_us=None, cycle_gap_us=None):
        """Publish owner-only timing in one coherent, lock-free assignment."""
        previous = self._owner_metrics
        phases = (previous[6], previous[8], previous[10], previous[12]) \
            if subphases_us is None else subphases_us
        last_gap = previous[4] if cycle_gap_us is None else cycle_gap_us
        max_gap = previous[5]
        if cycle_gap_us is not None and cycle_gap_us > max_gap:
            max_gap = cycle_gap_us
        self._owner_metrics = (
            heartbeat_ms, duration_us, max(previous[2], duration_us),
            previous[3] + (1 if overrun else 0), last_gap, max_gap,
            phases[0], max(previous[7], phases[0]),
            phases[1], max(previous[9], phases[1]),
            phases[2], max(previous[11], phases[2]),
            phases[3], max(previous[13], phases[3]))

    def _owner_is_current(self):
        return _thread is not None and self._owner_thread_id is not None and \
            _thread.get_ident() == self._owner_thread_id

    def _notify_owner_work(self):
        if self._owner_state in ("starting", "ready"):
            self.transport._control_owner_wake()

    def _next_owner_wait_timeout_ms(self):
        deadlines = []
        for pending in self._owner_releases:
            if pending["claim"]._released:
                deadlines.append(_ticks_ms())
            else:
                deadlines.append(pending["retry_at_ms"])

        deadlines.extend(self.pump_flow.owner_deadlines())

        output_stop = getattr(self, "_output_stop", None)
        next_deadline = getattr(output_stop, "next_deadline_ms", None)
        if callable(next_deadline):
            deadline = next_deadline()
            if deadline is not None:
                deadlines.append(deadline)

        if not deadlines:
            return None
        now = _ticks_ms()
        remaining = None
        for deadline in deadlines:
            delay = _ticks_diff(deadline, now)
            if delay < 0:
                delay = 0
            if remaining is None or delay < remaining:
                remaining = delay
        return remaining

    def _wait_for_owner_work(self):
        """Wait for native/Python work or the next owner deadline."""
        if self._owner_lock is None or self._owner_state != "ready":
            return False
        if not self._owner_lock.acquire(0):
            return False
        try:
            if self._owner_state != "ready" or self._owner_requests_pending or \
                    self._owner_requests or \
                    self._owner_step_pending or \
                    getattr(self, "_output_stop_persist_completion_pending", False):
                return False
            timeout_ms = self._next_owner_wait_timeout_ms()
            self._owner_waiting = True
        finally:
            self._owner_lock.release()
        wake_reasons = 0
        try:
            wake_reasons = self.transport._control_owner_wait(timeout_ms)
            if wake_reasons & CONTROL_OWNER_WAKE_FLOW_LEARNING:
                self.pump_flow.mark_learning_pending()
        finally:
            self._owner_lock.acquire()
            self._owner_waiting = False
            self._owner_lock.release()
        self._owner_last_wake_reasons = wake_reasons
        if wake_reasons & CONTROL_OWNER_WAKE_UI and \
                callable(getattr(self._owner_ui_wake, "set", None)):
            try:
                self._owner_ui_wake.set()
                if callable(self._asyncio_wake_main_task):
                    self._asyncio_wake_main_task()
            except Exception:
                pass
        return True

    def _enqueue_owner_request(self, kind, args):
        if self._owner_lock is None:
            raise ControlError("control_worker_unavailable",
                               "control worker thread support is unavailable")
        if not self._owner_lock.acquire(0):
            raise ControlError("service_busy", "control worker request queue is busy")
        try:
            if self._owner_state not in ("starting", "ready"):
                raise ControlError("control_worker_unavailable",
                                   "control worker is not available")
            if len(self._owner_requests) >= CONTROL_OWNER_QUEUE_CAPACITY:
                raise ControlError("service_busy",
                                   "control worker request queue is full")
            request = {"kind": kind, "args": args, "state": "queued",
                       "result": None, "error": None, "_waiters": []}
            self._owner_requests.append(request)
            self._owner_requests_pending = True
        finally:
            self._owner_lock.release()
        self._notify_owner_work()
        return request

    def submit_manual_command(self, runtime_id, client_id, request_id, action):
        return self._enqueue_owner_request(
            "manual_command", (runtime_id, client_id, request_id,
                               dict(action) if isinstance(action, dict) else action))

    def submit_manual_snapshot(self):
        return self._enqueue_owner_request("manual_snapshot", ())

    def submit_output_stop_update(self, runtime_id, client_id, request_id,
                                  expected_revision, enabled, runout_g=None,
                                  delay_ms=None, reset_learning=False):
        return self._enqueue_owner_request(
            "output_stop_update", (runtime_id, client_id, request_id,
                                   expected_revision, enabled, runout_g,
                                   delay_ms, reset_learning))

    def submit_pump_flow_update(self, runtime_id, client_id, request_id,
                                expected_revision, settings):
        try:
            settings = normalize_target_flow_settings(settings)
        except (TypeError, ValueError) as exc:
            raise ControlError("invalid_target_flow_settings", str(exc))
        return self._enqueue_owner_request(
            "pump_flow_update", (runtime_id, client_id, request_id,
                                 expected_revision, settings))

    def submit_pump_flow_calibration(self, runtime_id, client_id, request_id,
                                     kind):
        if kind not in ("flow", "pressure"):
            raise ControlError("invalid_calibration_kind",
                               "calibration kind must be flow or pressure")
        return self._enqueue_owner_request(
            "pump_flow_calibration", (runtime_id, client_id, request_id, kind))

    def bind_flow_calibration_scale_provider(self, provider):
        if not callable(provider):
            return False
        self.pump_flow.bind_scale_provider(provider)
        return True

    def owner_request_status(self, request):
        if self._owner_lock is None:
            return request["state"], request["result"], request["error"]
        if not self._owner_lock.acquire(0):
            return "busy", None, None
        try:
            return request["state"], request["result"], request["error"]
        finally:
            self._owner_lock.release()

    def _take_owner_request(self):
        if self._owner_lock is None:
            return None
        if self._owner_is_current() and not self._owner_requests_pending:
            return None
        self._owner_lock.acquire()
        try:
            if not self._owner_requests:
                self._owner_requests_pending = False
                return None
            request = self._owner_requests.pop(0)
            self._owner_requests_pending = bool(self._owner_requests)
            request["state"] = "running"
            return request
        finally:
            self._owner_lock.release()

    def defer_claim_release(self, claim):
        """Release on the control owner without blocking HTTP or UI callers."""
        if claim is None or claim._released:
            return True
        if self._owner_is_current():
            try:
                claim.release()
                return True
            except Exception as exc:
                if self._owner_lock is None or \
                        not self._acquire_owner_lock_retry():
                    return False
                try:
                    self._owner_release_error = type(exc).__name__
                    return self._queue_claim_release_locked(claim)
                finally:
                    self._owner_lock.release()
        if self._owner_lock is None:
            claim.release()
            return True
        if not self._acquire_owner_lock_retry():
            return False
        direct = False
        queued = False
        wake_owner = False
        try:
            if self._owner_state == "stopped":
                direct = True
            elif self._owner_state not in ("starting", "ready"):
                return False
            else:
                try:
                    queued = self._queue_claim_release_locked(claim)
                finally:
                    wake_owner = any(
                        pending["claim"].owner_id == claim.owner_id
                        for pending in self._owner_releases)
        finally:
            self._owner_lock.release()
            if wake_owner:
                self._notify_owner_work()
        if direct:
            claim.release()
        return queued or direct

    def _acquire_owner_lock_retry(self):
        for _ in range(3):
            if self._owner_lock.acquire(0):
                return True
            if hasattr(time, "sleep_ms"):
                time.sleep_ms(1)
            else:
                time.sleep(0.001)
        return self._owner_lock.acquire(0)

    def _queue_claim_release_locked(self, claim):
        for pending in self._owner_releases:
            if pending["claim"].owner_id == claim.owner_id:
                return True
        if len(self._owner_releases) >= CONTROL_OWNER_RELEASE_CAPACITY:
            return False
        self._owner_releases.append({"claim": claim, "attempts": 0,
                                     "retry_at_ms": _ticks_ms()})
        self._owner_releases_pending = True
        return True

    def _take_owner_release(self):
        if self._owner_lock is None:
            return None
        if self._owner_is_current() and not self._owner_releases_pending:
            return None
        now = _ticks_ms()
        self._owner_lock.acquire()
        try:
            for index, pending in enumerate(self._owner_releases):
                if pending["claim"]._released:
                    self._owner_releases.pop(index)
                    self._owner_releases_pending = bool(self._owner_releases)
                    break
                if _ticks_diff(now, pending["retry_at_ms"]) >= 0:
                    result = self._owner_releases.pop(index)
                    self._owner_releases_pending = bool(self._owner_releases)
                    return result
            self._owner_releases_pending = bool(self._owner_releases)
            return None
        finally:
            self._owner_lock.release()

    def process_owner_release(self):
        pending = self._take_owner_release()
        if pending is None:
            return False
        claim = pending["claim"]
        if claim._released:
            return True
        try:
            claim.release()
        except Exception as exc:
            pending["attempts"] += 1
            pending["retry_at_ms"] = _ticks_add(
                _ticks_ms(), min(1000, 100 * pending["attempts"]))
            if self._owner_lock is not None:
                self._owner_lock.acquire()
                try:
                    self._owner_release_error = type(exc).__name__
                    if len(self._owner_releases) < \
                            CONTROL_OWNER_RELEASE_CAPACITY and \
                            not claim._released:
                        self._owner_releases.append(pending)
                    self._owner_releases_pending = bool(self._owner_releases)
                finally:
                    self._owner_lock.release()
        else:
            if self._owner_lock is not None:
                self._owner_lock.acquire()
                try:
                    if not self._owner_releases:
                        self._owner_release_error = None
                finally:
                    self._owner_lock.release()
        return True

    def process_owner_request(self):
        if getattr(self, "_output_stop_persist_completion_pending", False):
            completion = self._take_output_stop_persist_completion()
            if completion is not None:
                self._output_stop_persist_complete_direct(*completion)
                return "output_stop_persist_completion"
        request = self._take_owner_request()
        if request is None:
            return False
        try:
            if request["kind"] == "step":
                result = self._step_once(*request["args"])
            elif request["kind"] == "manual_command":
                result = self.manual_control._manual_command_direct(
                    *request["args"])
            elif request["kind"] == "manual_snapshot":
                result = self.manual_control._manual_snapshot_direct()
            elif request["kind"] == "output_stop_update":
                result = self._output_stop_update_direct(*request["args"])
            elif request["kind"] == "pump_flow_update":
                result = self.pump_flow._apply_admitted_flow_update(
                    *request["args"])
            elif request["kind"] == "pump_flow_calibration":
                result = self.pump_flow._pump_flow_calibration_start_direct(
                    *request["args"])
            else:
                raise ControlError("invalid_control_request",
                                   "unknown control worker request")
        except BaseException as exc:
            self._owner_lock.acquire()
            try:
                request["error"] = exc
                request["state"] = "complete"
                waiters = request.get("_waiters", [])
                request["_waiters"] = []
            finally:
                self._owner_lock.release()
            self._notify_owner_request_waiters(waiters)
            if not isinstance(exc, Exception):
                raise
        else:
            self._owner_lock.acquire()
            try:
                request["result"] = result
                request["state"] = "complete"
                waiters = request.get("_waiters", [])
                request["_waiters"] = []
            finally:
                self._owner_lock.release()
            self._notify_owner_request_waiters(waiters)
        return request["kind"]

    def _take_output_stop_persist_completion(self):
        if self._owner_lock is None:
            completion = self._output_stop_persist_completion
            self._output_stop_persist_completion = None
            self._output_stop_persist_completion_pending = False
            return completion
        self._owner_lock.acquire()
        try:
            completion = self._output_stop_persist_completion
            self._output_stop_persist_completion = None
            self._output_stop_persist_completion_pending = False
            return completion
        finally:
            self._owner_lock.release()

    def output_stop_persisted(self, token, result):
        """Wake the control owner with the storage worker's bounded receipt."""
        if not isinstance(token, tuple) or not isinstance(result, dict):
            return False
        completion = (token, dict(result))
        if self._owner_lock is None:
            if self._output_stop_persist_completion is not None:
                return self._output_stop_persist_completion[0] == token
            self._output_stop_persist_completion = completion
            self._output_stop_persist_completion_pending = True
            self._notify_owner_work()
            return True
        self._owner_lock.acquire()
        accepted = False
        wake_owner = False
        try:
            previous = self._output_stop_persist_completion
            if previous is not None:
                accepted = previous[0] == token
            else:
                pending = self._output_stop_pending
                if pending is not None and pending.get("token") == token:
                    self._output_stop_persist_completion = completion
                    self._output_stop_persist_completion_pending = True
                    accepted = True
                    wake_owner = True
        finally:
            self._owner_lock.release()
        if wake_owner:
            self._notify_owner_work()
        return accepted

    def _cancel_owner_request(self, request):
        if not self._owner_lock.acquire(0):
            return False
        waiters = []
        cancelled = False
        try:
            if request["state"] != "queued":
                return False
            try:
                self._owner_requests.remove(request)
            except ValueError:
                return False
            self._owner_requests_pending = bool(self._owner_requests)
            request["state"] = "complete"
            request["error"] = ControlError(
                "service_busy", "control worker request did not start in time")
            waiters = request.get("_waiters", [])
            request["_waiters"] = []
            cancelled = True
        finally:
            self._owner_lock.release()
        if cancelled:
            self._notify_owner_request_waiters(waiters)
        return cancelled

    def owner_request_timeout(self, request):
        if self._cancel_owner_request(request):
            return ControlError("service_busy",
                                "control worker request did not start in time")
        code = "manual_control_unknown" if request["kind"] == \
            "manual_command" else "control_request_pending"
        return ControlError(code, "control worker request is still running")

    def _wait_owner_request(self, request, timeout_ms=None):
        timeout_ms = CONTROL_OWNER_SYNC_WAIT_MS if timeout_ms is None else timeout_ms
        start = _ticks_ms()
        while _ticks_diff(_ticks_ms(), start) <= timeout_ms:
            state, result, error = self.owner_request_status(request)
            if state == "complete":
                if error is not None:
                    raise error
                return result
            if hasattr(time, "sleep_ms"):
                time.sleep_ms(1)
            else:
                time.sleep(0.001)
        raise self.owner_request_timeout(request)
