"""Shared, claim-free readers for prepared machine state and frame events."""

try:
    import _thread
except ImportError:
    _thread = None

try:
    import time as _time
except ImportError:
    _time = None

try:
    from .lcc_builtin_protocol import BUILTIN_SIGNAL_ROWS
except ImportError:
    from lcc_builtin_protocol import BUILTIN_SIGNAL_ROWS


MAX_EVENT_POLL = 16
MAX_EVENT_BACKLOG = 32
MAX_SUBSCRIBERS = 8
DIRECTIONS = ("lcc_to_gicar", "gicar_to_lcc")
_SIGNAL_ID_BY_NAME = {row[0]: index
                      for index, row in enumerate(BUILTIN_SIGNAL_ROWS)}
_SIGNAL_MASK_ALL = (1 << len(BUILTIN_SIGNAL_ROWS)) - 1
_KIND_MASKS = {"frame": 1 << 0, "signal": 1 << 1, "change": 1 << 2,
               "rising": 1 << 3, "falling": 1 << 4}
_DIRECTION_MASKS = {"lcc_to_gicar": 1 << 0, "gicar_to_lcc": 1 << 1}
_VIEWS = {"original": 0, "output": 1, "both": 2}
_EXTRACTION_LOCK = _thread.allocate_lock() if _thread is not None else None
FLOW_HISTORY_WINDOW_US = 60000000
FLOW_HISTORY_BUCKET_US = 1000000
FLOW_HISTORY_CAPACITY = 60


def _ticks_us():
    if _time is not None and hasattr(_time, "ticks_us"):
        return _time.ticks_us()
    if _time is not None and hasattr(_time, "monotonic_ns"):
        return _time.monotonic_ns() // 1000
    if _time is not None and hasattr(_time, "monotonic"):
        return int(_time.monotonic() * 1000000)
    return 0


def _elapsed_us(started_us):
    finished_us = _ticks_us()
    if _time is not None and hasattr(_time, "ticks_diff"):
        return max(0, _time.ticks_diff(finished_us, started_us))
    return max(0, finished_us - started_us)


class MachineDataError(Exception):
    def __init__(self, code, message):
        self.code = code
        self.message = message

    def __str__(self):
        return self.message


class MachineDataSubscription:
    """Independent native-filtered reader; callbacks run in ControlService.step."""

    def __init__(self, service, after_sequence, callback=None, signals=None,
                 kinds=None, view="original", directions=None,
                 batch_callback=None):
        self.service = service
        self.cursor = after_sequence
        self.callback = callback
        self.batch_callback = batch_callback
        self.signals = None if signals is None else frozenset(signals)
        self.kinds = None if kinds is None else frozenset(kinds)
        self.view = view
        self.directions = None if directions is None else frozenset(directions)
        self.closed = False
        self.last_error = None
        self._dispatch_owner_only = batch_callback is not None
        self._state_lock = _thread.allocate_lock() if _thread is not None else None
        self._poll_lock = _thread.allocate_lock() if _thread is not None else None
        registry = self.service.registry
        self.direction_mask = 0xff if self.directions is None else 0
        if self.directions is not None:
            for direction in self.directions:
                self.direction_mask |= _DIRECTION_MASKS.get(direction, 0)
        self.signal_mask = 0
        if registry is not None:
            if self.signals is None:
                self.signal_mask = _SIGNAL_MASK_ALL
            else:
                for name in self.signals:
                    signal_id = _SIGNAL_ID_BY_NAME.get(name)
                    if signal_id is not None:
                        self.signal_mask |= 1 << signal_id
        self.kind_mask = 0
        if self.kinds is None:
            for mask in _KIND_MASKS.values():
                self.kind_mask |= mask
        else:
            for kind in self.kinds:
                self.kind_mask |= _KIND_MASKS.get(kind, 0)
        self.view_code = _VIEWS[view]
        self._baseline_state = None

    def _state_acquire(self):
        if self._state_lock is not None:
            self._state_lock.acquire()

    def _state_release(self):
        if self._state_lock is not None:
            self._state_lock.release()

    def _begin_dispatch(self):
        # close publishes this atomic scalar under _state_lock. This check is
        # the callback admission point; the lock is released before user code.
        return not self.closed

    def _set_last_error(self, value):
        self.last_error = value

    def poll(self, limit=MAX_EVENT_POLL):
        if self._dispatch_owner_only:
            raise MachineDataError(
                "owner_dispatch_only",
                "internal batch readers are polled by MachineDataService.dispatch")
        return self._poll(limit)

    def _poll_for_dispatch(self, limit, native_time_us):
        return self._poll(limit, native_time_us,
                          owner_dispatch=self._dispatch_owner_only)

    def _poll(self, limit, native_time_us=None, owner_dispatch=False):
        if isinstance(limit, bool) or not isinstance(limit, int) or \
                not 1 <= limit <= MAX_EVENT_POLL:
            raise MachineDataError("invalid_limit",
                                   "event limit must be between 1 and 16")
        internal_dispatch = self._dispatch_owner_only and owner_dispatch
        if self._dispatch_owner_only and not internal_dispatch:
            raise MachineDataError(
                "owner_dispatch_only",
                "internal batch readers are polled by MachineDataService.dispatch")
        poll_locked = False
        if not internal_dispatch and self._poll_lock is not None:
            if not self._poll_lock.acquire(0):
                raise MachineDataError(
                    "subscription_busy",
                    "machine data subscription is already being polled")
            poll_locked = True
        try:
            try:
                if self.closed:
                    raise MachineDataError("subscription_closed",
                                           "machine data subscription is closed")
                # Public readers use poll exclusion for cursor/baseline and
                # the state lock to linearize close against native-read commit.
                # Internal batch readers have exactly one dispatch owner, so
                # those fields need no per-poll lock handoffs.
                cursor = self.cursor
                baseline_state = self._baseline_state
                if native_time_us is None:
                    batch = self.service.native.machine_events_filtered(
                        cursor, limit, self.direction_mask, self.signal_mask,
                        self.kind_mask, self.view_code, baseline_state)
                else:
                    native_started_us = _ticks_us()
                    try:
                        batch = self.service.native.machine_events_filtered(
                            cursor, limit, self.direction_mask,
                            self.signal_mask, self.kind_mask, self.view_code,
                            baseline_state)
                    finally:
                        native_time_us[0] = _elapsed_us(native_started_us)
            except MachineDataError:
                raise
            except Exception as exc:
                raise MachineDataError("event_read_failed", str(exc))
            if internal_dispatch:
                # `closed` is the callback admission generation boundary. A
                # close can race after this check and coincide with an internal
                # cursor commit; that cursor is private to this owner-only
                # reader, and _begin_dispatch suppresses callbacks after close.
                # On disable/re-enable, BrewTemperature also rechecks the
                # callback's captured enable generation under its state lock;
                # this native read has completed outside that lock.
                if self.closed:
                    raise MachineDataError("subscription_closed",
                                           "machine data subscription is closed")
                self.cursor = batch["cursor"]
                self._baseline_state = batch["baseline"]
                return {"records": batch["records"], "cursor": self.cursor,
                        "lost": batch["lost"]}
            self._state_acquire()
            try:
                if self.closed:
                    raise MachineDataError("subscription_closed",
                                           "machine data subscription is closed")
                self.cursor = batch["cursor"]
                self._baseline_state = batch["baseline"]
                return {"records": batch["records"], "cursor": self.cursor,
                        "lost": batch["lost"]}
            finally:
                self._state_release()
        finally:
            if poll_locked:
                self._poll_lock.release()

    def close(self):
        self._state_acquire()
        try:
            if self.closed:
                return
            self.closed = True
        finally:
            self._state_release()
        self.service._remove_subscription(self)


class _ScaleFlowHistory:
    """Bounded sampled view of the selected scale's reported flow."""

    def __init__(self, lock):
        self._lock = lock
        self._points = ()
        self._revision = 0
        self._epoch = 1
        self._next_point_id = 0
        self._read_sequence = 0
        self._applied_sequence = 0
        self._last_observed_us = 0
        self._last_sample_us = 0
        self._last_sample_sequence = None
        self._last_generation = None
        self._last_connection_generation = None
        self._last_identity = None
        self._last_tare_request_id = None
        self._last_status_valid = False

    def begin_read(self):
        acquired = self._lock is None or self._lock.acquire(0)
        if not acquired:
            return None
        try:
            self._read_sequence += 1
            return self._read_sequence
        finally:
            if self._lock is not None:
                self._lock.release()

    @staticmethod
    def _integer(value):
        return isinstance(value, int) and not isinstance(value, bool)

    def _new_point_id(self):
        self._next_point_id += 1
        return self._next_point_id

    def _flow_gap(self, points, at_us, revision, next_us=None):
        if not points or points[-1][1] is None:
            return False
        previous_us = points[-1][0]
        if next_us is not None and next_us > previous_us + 1:
            at_us = previous_us + (next_us - previous_us) // 2
        if at_us <= previous_us:
            at_us = previous_us + 1
        if next_us is not None and at_us >= next_us:
            at_us = next_us - 1
        if at_us <= previous_us:
            return False
        if previous_us // FLOW_HISTORY_BUCKET_US == \
                at_us // FLOW_HISTORY_BUCKET_US:
            point = points[-1]
            points[-1] = (at_us, None, None, point[3], revision)
        else:
            points.append((at_us, None, None, self._new_point_id(), revision))
        return True

    def update(self, read_sequence, scale, now_us):
        if not self._integer(read_sequence) or not self._integer(now_us):
            return
        acquired = self._lock is None or self._lock.acquire(0)
        if not acquired:
            return
        changed = False
        next_revision = 1 if self._revision >= 0x3ffffffe else \
            self._revision + 1
        try:
            if read_sequence != self._read_sequence or \
                    read_sequence <= self._applied_sequence or \
                    now_us < self._last_observed_us:
                return
            self._applied_sequence = read_sequence
            self._last_observed_us = now_us

            selected = scale.get("selected_device") if isinstance(scale, dict) else None
            identity = None
            if isinstance(selected, dict):
                address = selected.get("address")
                address_type = selected.get("address_type")
                if isinstance(address, str) and self._integer(address_type):
                    identity = (address, address_type)
            generation = scale.get("sample_generation") \
                if isinstance(scale, dict) else None
            connection_generation = scale.get("connection_generation") \
                if isinstance(scale, dict) else None
            sequence = scale.get("sample_sequence") \
                if isinstance(scale, dict) else None
            received_us = scale.get("sample_received_us") \
                if isinstance(scale, dict) else None
            flow_cg_s = scale.get("reported_flow_cg_s") \
                if isinstance(scale, dict) else None
            tare = scale.get("tare", {}) if isinstance(scale, dict) else {}
            tare_request_id = tare.get("request_id") \
                if isinstance(tare, dict) else None
            valid = isinstance(scale, dict) and \
                scale.get("connected") is True and \
                scale.get("sample_valid") is True and \
                scale.get("sample_fresh") is True and identity is not None and \
                self._integer(generation) and generation > 0 and \
                self._integer(sequence) and sequence > 0 and \
                self._integer(received_us) and received_us > 0 and \
                received_us <= now_us and self._integer(flow_cg_s)

            identity_changed = self._last_identity is not None and \
                identity != self._last_identity
            generation_changed = self._last_generation is not None and \
                self._integer(generation) and generation != self._last_generation
            connection_generation_changed = \
                self._last_connection_generation is not None and \
                self._integer(connection_generation) and \
                connection_generation != self._last_connection_generation
            tare_changed = self._last_tare_request_id is not None and \
                self._integer(tare_request_id) and \
                tare_request_id != self._last_tare_request_id
            boundary = identity_changed or generation_changed or \
                connection_generation_changed or tare_changed

            points = list(self._points)
            if not valid:
                if self._last_status_valid:
                    changed = self._flow_gap(
                        points, now_us, next_revision) or changed
                self._last_status_valid = False
            else:
                is_new_sample = sequence != self._last_sample_sequence or \
                    generation_changed
                if is_new_sample and received_us <= self._last_sample_us:
                    # Concurrent snapshot readers can complete out of order.
                    # Do not let an older native sample replace the last one.
                    if not boundary:
                        return
                    is_new_sample = False
                if boundary and self._last_status_valid:
                    changed = self._flow_gap(
                        points, now_us, next_revision,
                        received_us if is_new_sample else None) or changed
                if is_new_sample:
                    bucket = received_us // FLOW_HISTORY_BUCKET_US
                    if points and points[-1][0] // FLOW_HISTORY_BUCKET_US == bucket:
                        if points[-1][1] is None:
                            points.append((received_us, flow_cg_s / 100.0,
                                           sequence, self._new_point_id(),
                                           next_revision))
                            changed = True
                        elif received_us > points[-1][0]:
                            point_id = points[-1][3]
                            points[-1] = (received_us, flow_cg_s / 100.0,
                                          sequence, point_id, next_revision)
                            changed = True
                    else:
                        points.append((received_us, flow_cg_s / 100.0,
                                       sequence, self._new_point_id(),
                                       next_revision))
                        changed = True
                    self._last_sample_us = received_us
                    self._last_sample_sequence = sequence
                self._last_status_valid = not boundary or is_new_sample

            if self._integer(generation):
                self._last_generation = generation
            if self._integer(connection_generation):
                self._last_connection_generation = connection_generation
            self._last_identity = identity
            if self._integer(tare_request_id):
                self._last_tare_request_id = tare_request_id

            cutoff = now_us - FLOW_HISTORY_WINDOW_US
            first_recent = 0
            while first_recent < len(points) and points[first_recent][0] < cutoff:
                first_recent += 1
            if first_recent:
                points = points[first_recent:]
                changed = True
            if len(points) > FLOW_HISTORY_CAPACITY:
                points = points[-FLOW_HISTORY_CAPACITY:]
                changed = True
            if changed:
                self._points = tuple(points)
                if self._revision >= 0x3ffffffe:
                    self._epoch += 1
                    self._points = tuple(point[:4] + (0,)
                                         for point in self._points)
                self._revision = next_revision
        finally:
            if self._lock is not None:
                self._lock.release()

    def snapshot(self):
        if self._lock is None:
            return self._points, self._revision, self._epoch
        self._lock.acquire()
        try:
            return self._points, self._revision, self._epoch
        finally:
            self._lock.release()


class MachineDataService:
    """One native telemetry authority with latest snapshots and cursor readers."""

    def __init__(self, native, registry=None, _owner_wakeup=None):
        self.native = native
        self.registry = registry
        self._owner_wakeup = _owner_wakeup
        self._lock = _thread.allocate_lock() if _thread is not None else None
        self._cursor = 0
        # dispatch is control-owner-only; this read cursor gates filtered
        # readers without advancing any subscriber's independent cursor.
        self._dispatch_sequence = 0
        self._latest = {direction: None for direction in DIRECTIONS}
        self._latest_sequence = 0
        self._gaps = 0
        self._latest_snapshot = (None, None, 0, 0)
        self._extraction_state = (0, None, ())
        self._scale_status_provider = None
        self._flow_history = None
        self._subscriptions = []
        self._subscriptions_snapshot = ()
        self._dispatch_callback_count = 0
        self._has_dispatch_callbacks = False
        self._subscriptions_lock = _thread.allocate_lock() \
            if _thread is not None else None
        # dispatch runs on the control owner; publish one immutable sample so
        # health readers need no additional lock on the hot path.
        self._dispatch_metrics = (0, 0, 0, 0, 0, 0)

    def bind_scale_provider(self, provider):
        """Bind the selected-scale status provider once for shared snapshots."""
        if not callable(provider):
            return False
        lock = self._lock
        if lock is not None:
            lock.acquire()
        try:
            if getattr(self, "_flow_history", None) is None:
                self._flow_history = _ScaleFlowHistory(lock)
            if getattr(self, "_scale_status_provider", None) is None:
                self._scale_status_provider = provider
            return self._scale_status_provider is not None
        finally:
            if lock is not None:
                lock.release()

    def _subscription_lock(self, acquire):
        if self._subscriptions_lock is None:
            return
        if acquire:
            self._subscriptions_lock.acquire()
        else:
            self._subscriptions_lock.release()

    def _remove_subscription(self, subscription):
        wake_owner = False
        self._subscription_lock(True)
        try:
            if subscription in self._subscriptions:
                was_dispatching = self._has_dispatch_callbacks
                self._subscriptions.remove(subscription)
                self._subscriptions_snapshot = tuple(self._subscriptions)
                callback_count = 0
                for item in self._subscriptions:
                    if item.callback is not None or item.batch_callback is not None:
                        callback_count += 1
                self._dispatch_callback_count = callback_count
                self._has_dispatch_callbacks = callback_count > 0
                wake_owner = was_dispatching and callback_count == 0
        finally:
            self._subscription_lock(False)
        if wake_owner and self._owner_wakeup is not None:
            self._owner_wakeup()

    def _drain_latest(self):
        for _ in range((MAX_EVENT_BACKLOG + MAX_EVENT_POLL - 1) //
                       MAX_EVENT_POLL):
            batch = self.native.machine_events(self._cursor, MAX_EVENT_POLL)
            records = batch.get("records", ())
            newest = batch.get("newest_sequence", self._cursor)
            lost = batch.get("lost", 0)
            if lost:
                self._gaps += lost
            for event in records:
                self._cursor = max(self._cursor,
                                   event.get("sequence", self._cursor))
                if event.get("kind") == "gap":
                    self._gaps += event.get("lost", 0)
                    continue
                direction = event.get("direction")
                if direction in self._latest:
                    latest = dict(event)
                    if isinstance(latest.get("owner_ids"), (list, tuple)):
                        latest["owner_ids"] = list(latest["owner_ids"])
                    self._latest[direction] = latest
            self._latest_sequence = max(self._latest_sequence, newest)
            if not records:
                self._cursor = max(self._cursor, newest)
                break
            if self._cursor >= newest:
                break
        self._latest_snapshot = (
            self._latest["lcc_to_gicar"], self._latest["gicar_to_lcc"],
            self._latest_sequence, self._gaps)

    def _extraction_windows(self, snapshot):
        """Bounded visual history of the native timer, never a control input.

        Start time has the timer's one-second resolution when joining mid-shot;
        transitions otherwise have the prepared snapshot reader's cadence.
        Missing/stale telemetry does not invent a normal finish boundary.
        """
        now = snapshot.get("monotonic_us", 0)
        lock = _EXTRACTION_LOCK
        acquired = lock is None or lock.acquire(0)
        try:
            previous_at, previous_phase, windows = getattr(self, "_extraction_state", (0, None, ()))
            # Concurrent readers may finish native snapshot acquisition out of
            # order. An older observation must not erase a newer interval.
            if acquired and isinstance(now, int) and now > previous_at:
                phase = snapshot.get("timer_state")
                fresh = snapshot.get("sample_age_ms", 0xffffffff) <= 5000
                if not fresh:
                    phase = None
                windows = tuple(window for window in windows
                                if window[1] is None or window[1] >= now - 60000000)
                if phase == "cleaning":
                    # A paired-button cleaning trigger aborts the provisional
                    # timer run; it is not a completed extraction window.
                    if previous_phase == "shot" and windows and \
                            windows[-1][1] is None:
                        windows = windows[:-1]
                elif phase == "shot" and previous_phase != "shot":
                    elapsed = 0
                    try:
                        minutes, seconds = snapshot.get("timer_text", "").split(":")
                        elapsed = max(0, int(minutes) * 60 + int(seconds))
                    except (ValueError, TypeError):
                        pass
                    windows = (windows + ((max(0, now - elapsed * 1000000), None, False),))[-4:]
                elif previous_phase == "shot" and phase != "shot" and windows:
                    start, _, _ = windows[-1]
                    complete = fresh and phase in ("ready", "last-shot")
                    finish = now if complete else previous_at
                    windows = windows[:-1] + ((start, max(start, finish), complete),)
                self._extraction_state = (now, phase, windows)
            windows = getattr(self, "_extraction_state", (0, None, ()))[2]
        finally:
            if lock is not None and acquired:
                lock.release()
        return [{"start_monotonic_us": start, "end_monotonic_us": end,
                 "complete": complete} for start, end, complete in windows
                if end is None or end >= now - 60000000]

    def live_snapshot(self):
        """Return live presentation state with revisioned graph entries."""
        return self.snapshot(include_graph_metadata=True)

    def snapshot(self, include_graph_metadata=False):
        acquired = self._lock is None or self._lock.acquire(0)
        try:
            try:
                if acquired:
                    try:
                        self._drain_latest()
                    except Exception:
                        # The prepared native snapshot remains useful during a
                        # bounded event-reader outage; the next call retries.
                        pass
                # _drain_latest replaces cached event dicts and the published
                # tuple, so this captured tuple stays stable after unlock.
                latest = self._latest_snapshot
            finally:
                if self._lock is not None and acquired:
                    self._lock.release()

            provider = getattr(self, "_scale_status_provider", None)
            flow_history = getattr(self, "_flow_history", None)
            flow_read_sequence = flow_history.begin_read() \
                if callable(provider) and flow_history is not None else None
            scale_status = None
            if flow_read_sequence is not None:
                try:
                    scale_status = provider()
                except Exception:
                    pass

            # Event draining is serialized, but native snapshot acquisition
            # and detached public-view construction need not hold that lock.
            value = dict(self.native.snapshot())
            to_gicar = latest[0]
            to_lcc = latest[1]
            value["to_gicar"] = None if to_gicar is None else dict(to_gicar)
            value["to_lcc"] = None if to_lcc is None else dict(to_lcc)
            if value["to_gicar"] is not None and isinstance(
                    value["to_gicar"].get("owner_ids"), list):
                value["to_gicar"]["owner_ids"] = list(
                    value["to_gicar"]["owner_ids"])
            if value["to_lcc"] is not None and isinstance(
                    value["to_lcc"].get("owner_ids"), list):
                value["to_lcc"]["owner_ids"] = list(
                    value["to_lcc"]["owner_ids"])
            value["machine_event_sequence"] = latest[2]
            value["machine_event_gaps"] = latest[3]
            value["extraction_windows"] = self._extraction_windows(value)
            if flow_read_sequence is not None:
                flow_history.update(flow_read_sequence, scale_status,
                                    value.get("monotonic_us"))
            if flow_history is None:
                value["scale_flow_history_60s"] = []
                value["scale_flow_revision"] = 0
                value["scale_flow_epoch"] = 1
                if include_graph_metadata:
                    value["scale_flow_graph_60s"] = []
            else:
                points, revision, epoch = flow_history.snapshot()
                value["scale_flow_history_60s"] = [list(point[:3])
                                                    for point in points]
                value["scale_flow_epoch"] = epoch
                value["scale_flow_revision"] = revision
                if include_graph_metadata:
                    value["scale_flow_graph_60s"] = [list(point)
                                                      for point in points]
            return value
        except Exception as exc:
            raise MachineDataError("snapshot_failed", str(exc))

    def events(self, after_sequence=0, limit=MAX_EVENT_POLL):
        """Read an independent cursor; each caller can read the same records."""
        return self.native.machine_events(after_sequence, limit)

    def _tail_sequence(self):
        batch = self.native.machine_events(0, 1)
        return batch.get("newest_sequence", 0)

    def subscribe(self, after_sequence=None, callback=None, signals=None,
                  kinds=None, view="original", directions=None):
        return self._subscribe(after_sequence, callback, signals, kinds, view,
                               directions)

    def _subscribe_batch(self, callback, after_sequence=None, signals=None,
                         kinds=None, view="original", directions=None):
        if not callable(callback):
            raise MachineDataError("invalid_callback",
                                   "batch callback must be callable")
        return self._subscribe(after_sequence, callback, signals, kinds, view,
                               directions, batch_callback=True)

    def _subscribe(self, after_sequence=None, callback=None, signals=None,
                   kinds=None, view="original", directions=None,
                   batch_callback=False):
        if callable(after_sequence) and callback is None:
            callback, after_sequence = after_sequence, None
        if after_sequence is None:
            after_sequence = self._tail_sequence()
        if isinstance(after_sequence, bool) or not isinstance(after_sequence, int) or \
                not 0 <= after_sequence <= 0x7fffffff:
            raise MachineDataError("invalid_cursor", "event cursor is invalid")
        if callback is not None and not callable(callback):
            raise MachineDataError("invalid_callback", "callback must be callable")
        if signals is not None and (not isinstance(signals, (list, tuple, set)) or
                any(not isinstance(name, str) for name in signals)):
            raise MachineDataError("invalid_signals", "signals must be signal names")
        if signals is not None and self.registry is not None and any(
                not self.registry.has_signal(name) for name in signals):
            raise MachineDataError("invalid_signals", "subscription names an unknown signal")
        allowed_kinds = ("frame", "signal", "change", "rising", "falling")
        if kinds is not None and (not isinstance(kinds, (list, tuple, set)) or
                any(kind not in allowed_kinds for kind in kinds)):
            raise MachineDataError("invalid_kinds", "subscription event kind is invalid")
        if directions is not None and (not isinstance(directions, (list, tuple, set)) or
                any(direction not in DIRECTIONS for direction in directions)):
            raise MachineDataError("invalid_directions", "subscription direction is invalid")
        if view not in ("original", "output", "both"):
            raise MachineDataError("invalid_view", "view must be original, output, or both")
        subscription = MachineDataSubscription(
            self, after_sequence, None if batch_callback else callback,
            signals, kinds, view, directions,
            callback if batch_callback else None)
        has_callback = subscription.callback is not None or \
            subscription.batch_callback is not None
        wake_owner = False
        try:
            self._subscription_lock(True)
            try:
                if len(self._subscriptions) >= MAX_SUBSCRIBERS:
                    raise MachineDataError("subscriber_capacity",
                                           "subscription limit reached")
                was_dispatching = self._has_dispatch_callbacks
                self._subscriptions.append(subscription)
                self._subscriptions_snapshot = tuple(self._subscriptions)
                if has_callback:
                    self._dispatch_callback_count += 1
                    self._has_dispatch_callbacks = True
                    wake_owner = not was_dispatching
            finally:
                self._subscription_lock(False)
        finally:
            if wake_owner and self._owner_wakeup is not None:
                self._owner_wakeup()
        return subscription

    def dispatch(self, max_events=MAX_EVENT_POLL):
        """Deliver callback subscriptions on the control-owner thread."""
        if isinstance(max_events, bool) or not isinstance(max_events, int) or \
                not 1 <= max_events <= MAX_EVENT_POLL:
            raise MachineDataError("invalid_limit", "dispatch limit must be 1..16")
        subscriptions = self._subscriptions_snapshot
        callback_count = self._dispatch_callback_count
        if callback_count == 0:
            self._dispatch_metrics = (0, 0, 0, 0, 0, 0)
            return {"delivered": 0, "subscriptions": 0}
        native_us = 0
        poll_us = 0
        callback_us = 0
        readers_polled = 0
        readers_delivered = 0
        newest_sequence = None
        native_started_us = _ticks_us()
        try:
            newest_sequence = self.native.machine_events(
                self._dispatch_sequence, 1).get(
                "newest_sequence")
            if isinstance(newest_sequence, bool) or \
                    not isinstance(newest_sequence, int) or \
                    newest_sequence < self._dispatch_sequence:
                newest_sequence = None
            else:
                self._dispatch_sequence = newest_sequence
        except Exception:
            # Preserve the filtered reader's existing error path if the cheap
            # global sequence query is unavailable.
            newest_sequence = None
        finally:
            native_us += _elapsed_us(native_started_us)
        delivered = 0
        for subscription in subscriptions:
            callback = subscription.callback
            batch_callback = subscription.batch_callback
            if callback is None and batch_callback is None:
                continue
            if newest_sequence is not None and \
                    newest_sequence <= subscription.cursor:
                continue
            readers_polled += 1
            poll_started_us = _ticks_us()
            native_time_us = [0]
            try:
                batch = subscription._poll_for_dispatch(max_events,
                                                         native_time_us)
            except MachineDataError as exc:
                subscription._set_last_error(exc.code)
                continue
            finally:
                poll_us += _elapsed_us(poll_started_us)
                native_us += native_time_us[0]
            if batch_callback is not None:
                records = batch["records"]
                if not records or not subscription._begin_dispatch():
                    continue
                callback_started_us = _ticks_us()
                try:
                    batch_callback(records)
                    delivered += len(records)
                    readers_delivered += 1
                    subscription._set_last_error(None)
                except Exception as exc:
                    subscription._set_last_error(type(exc).__name__)
                finally:
                    callback_us += _elapsed_us(callback_started_us)
                continue
            reader_delivered = False
            for event in batch["records"]:
                if not subscription._begin_dispatch():
                    break
                callback_started_us = _ticks_us()
                try:
                    callback(event)
                    delivered += 1
                    reader_delivered = True
                    subscription._set_last_error(None)
                except Exception as exc:
                    subscription._set_last_error(type(exc).__name__)
                finally:
                    callback_us += _elapsed_us(callback_started_us)
            if reader_delivered:
                readers_delivered += 1
        self._dispatch_metrics = (native_us, poll_us, callback_us, delivered,
                                  readers_polled, readers_delivered)
        return {"delivered": delivered,
                "subscriptions": callback_count}

    def dispatch_pending(self):
        """Report callback batches still behind the owner's newest cursor."""
        if self._dispatch_callback_count == 0:
            return False
        newest_sequence = self._dispatch_sequence
        for subscription in self._subscriptions_snapshot:
            if (subscription.callback is not None or
                    subscription.batch_callback is not None) and \
                    not subscription.closed and \
                    subscription.cursor < newest_sequence:
                return True
        return False

    def dispatch_metrics(self):
        """Return a fresh scalar view of the last immutable dispatch sample."""
        values = self._dispatch_metrics
        return {"native_us": values[0], "poll_us": values[1],
                "callback_us": values[2],
                "delivered_records": values[3],
                "readers_polled": values[4],
                "readers_delivered": values[5]}

    def describe(self):
        signals = []
        if self.registry is not None:
            for name in self.registry.signal_names():
                descriptor = self.registry.signal_descriptor(name)
                frame = descriptor["frame_descriptor"]
                signals.append({"name": name,
                    "direction": descriptor["direction"],
                    "frame": frame.get("name"),
                    "offset": descriptor["offset"],
                    "mask": descriptor["mask"],
                    "encoding": descriptor.get("encoding", "custom"),
                    "evidence": descriptor.get("evidence", "unverified"),
                    "source": descriptor.get("source", "user Python")})
        return {"snapshot": "native prepared telemetry, available without a claim",
                "directions": {"to_gicar": "lcc_to_gicar",
                               "to_lcc": "gicar_to_lcc"},
                "signals": signals,
                "ordered_events": "independent sequence cursors; bounded native ring with explicit gaps",
                "subscriptions": "native filters and expands built-in frames; callbacks run only when ControlService.step dispatches; supports frame/signal/change/rising/falling, signal names and directions, original/output/both views; gaps reset edge baselines",
                "limits": {"event_ring": MAX_EVENT_BACKLOG,
                           "poll_records": MAX_EVENT_POLL,
                           "subscribers": MAX_SUBSCRIBERS,
                           "subscription_default_cursor": "current tail; pass after_sequence=0 for explicit history"},
                "snapshot_coalescing": "latest value"}
