"""Owner input ingestion, freshness, and admission decisions."""

try:
    from .brew_temperature_config import (
        GICAR_SIGNALS,
        MAX_INPUT_AGE_MS,
        MAX_INPUT_AGE_US,
        OWNER_INPUT_BATCH_CAPACITY,
        PUMP_SIGNALS,
        custom_raw_target_allowed
    )
except ImportError:
    from brew_temperature_config import (
        GICAR_SIGNALS,
        MAX_INPUT_AGE_MS,
        MAX_INPUT_AGE_US,
        OWNER_INPUT_BATCH_CAPACITY,
        PUMP_SIGNALS,
        custom_raw_target_allowed
    )
import math

class _BrewTemperatureEventsMixin:
    def _reset_subscriptions(self, expected_generation=None):
        self._acquire()
        try:
            if expected_generation is None:
                if not self._enabled:
                    return
                generation = self._enable_generation
            elif not self._enabled or expected_generation != self._enable_generation:
                return
            else:
                generation = expected_generation
            previous = self._detach_subscriptions_locked()
        finally:
            self._release()
        self._close_subscription_handles(previous)
        if self.machine_data is None:
            return
        gicar_subscription = None
        lcc_subscription = None
        batch_subscribe = getattr(self.machine_data, "_subscribe_batch", None)

        def subscribe_reader(callback, batch_callback, **options):
            if callable(batch_subscribe):
                return batch_subscribe(batch_callback, **options)
            return self.machine_data.subscribe(callback=callback, **options)

        try:
            gicar_subscription = subscribe_reader(
                lambda event, generation=generation:
                    self.ingest_event("gicar", event, generation),
                lambda events, generation=generation:
                    self._queue_owner_input_batch("gicar", events, generation),
                signals=GICAR_SIGNALS,
                kinds=["frame", "signal", "rising", "falling"],
                view="original", directions=["gicar_to_lcc"])
            lcc_subscription = subscribe_reader(
                lambda event, generation=generation:
                    self.ingest_event("lcc", event, generation),
                lambda events, generation=generation:
                    self._queue_owner_input_batch("lcc", events, generation),
                signals=PUMP_SIGNALS, kinds=["signal"], view="output",
                directions=["lcc_to_gicar"])
        except Exception as exc:
            self._close_subscription_handles((gicar_subscription,
                                              lcc_subscription))
            self._acquire()
            try:
                current = self._enabled and \
                    generation == self._enable_generation
                if current:
                    self._error = "machine input subscription failed: %s" % \
                        type(exc).__name__
                    self._block("input_unavailable")
            finally:
                self._release()
            return
        self._acquire()
        try:
            current = self._enabled and generation == self._enable_generation and \
                self._gicar_subscription is None and \
                self._lcc_subscription is None
            if current:
                self._gicar_subscription = gicar_subscription
                self._lcc_subscription = lcc_subscription
        finally:
            self._release()
        if not current:
            self._close_subscription_handles((gicar_subscription,
                                              lcc_subscription))

    def _detach_subscriptions_locked(self):
        subscriptions = (self._gicar_subscription, self._lcc_subscription)
        self._gicar_subscription = None
        self._lcc_subscription = None
        return subscriptions

    @staticmethod
    def _close_subscription_handles(subscriptions):
        for subscription in subscriptions:
            if subscription is not None:
                try:
                    subscription.close()
                except Exception:
                    pass

    def _close_subscriptions(self):
        self._acquire()
        try:
            subscriptions = self._detach_subscriptions_locked()
        finally:
            self._release()
        self._close_subscription_handles(subscriptions)

    def ingest_event(self, direction, event, expected_generation=None):
        """Consume one expanded `MachineDataService` signal or gap event."""
        if self._native_required:
            return
        if not isinstance(event, dict):
            return
        self._ingest_events(direction, (event,), expected_generation)

    def _ingest_events(self, direction, events, expected_generation=None):
        """Apply one ordered native reader batch in a single state transaction."""
        if not events:
            return
        self._acquire()
        try:
            if self._enabled and (expected_generation is None or
                    expected_generation == self._enable_generation):
                for event in events:
                    if isinstance(event, dict):
                        self._ingest_event_locked(direction, event)
        finally:
            self._release()
            self._flush_control_actions()

    def _queue_owner_input_batch(self, direction, events, expected_generation):
        """Queue one private owner callback batch without a state handoff."""
        if not events:
            return
        if len(self._owner_input_batches) < OWNER_INPUT_BATCH_CAPACITY:
            self._owner_input_batches.append(
                (direction, events, expected_generation))
            return
        overflow_generation = self._owner_input_overflow_generation
        if overflow_generation is None or \
                expected_generation > overflow_generation:
            self._owner_input_overflow_generation = expected_generation

    def _drain_owner_input_batches_locked(self):
        """Apply queued owner batches under the caller's state transaction."""
        batches = self._owner_input_batches
        overflow_generation = self._owner_input_overflow_generation
        # Only the control owner writes or drains these fields. HTTP/settings
        # paths never clear this queue; generation checks invalidate stale work.
        self._owner_input_batches = []
        self._owner_input_overflow_generation = None
        for direction, events, expected_generation in batches:
            if not self._enabled or \
                    expected_generation != self._enable_generation:
                continue
            for event in events:
                if isinstance(event, dict):
                    self._ingest_event_locked(direction, event)
        return self._enabled and \
            overflow_generation == self._enable_generation

    def _ingest_event_locked(self, direction, event):
        if event.get("kind") == "gap":
            self._block("observation_gap")
            return
        signal = event.get("signal")
        value = event.get("value")
        rx_us = event.get("rx_us")
        if isinstance(rx_us, bool) or not isinstance(rx_us, int) or rx_us < 0:
            self._block("missing_monotonic_timestamp")
            return
        previous_rx = self._last_rx_by_direction.get(direction)
        if previous_rx is not None and rx_us < previous_rx:
            self._block("out_of_order_native_timestamp")
            return
        self._last_rx_by_direction[direction] = rx_us
        if direction == "gicar":
            if event.get("kind") == "frame":
                # MachineDataSubscription carries this from the native batch decoder.
                sensor_adc = event.get("sensor_adc")
                if event.get("view") != "original" or \
                        isinstance(sensor_adc, bool) or \
                        not isinstance(sensor_adc, int):
                    return
                self._last_gicar_rx_us = rx_us
                self._last_sensor_rx_us = rx_us
                self._latest_native_rx_us = rx_us
                self._input_dirty = True
                return
            if signal not in GICAR_SIGNALS or type(value) is not bool:
                return
            self._gicar[signal] = value
            self._last_gicar_rx_us = rx_us
            self._latest_native_rx_us = rx_us
            self._input_dirty = True
            if signal == "brew_button":
                self._brew_button_down = value
                if event.get("kind") == "rising" and self._armed:
                    if self._idle_ready and not self._blocked_until_idle and \
                            self._arm_native_us is not None and \
                            rx_us > self._arm_native_us:
                        self._pending_brew_rise_rx_us = rx_us
                # The physical Gicar button is momentary. Its release only
                # rearms the next native rising edge; timer_state owns shot end.
            elif signal == "steam_button" and value:
                self._block("steam_button_event")
            elif signal == "hot_water_button" and value:
                self._block("hot_water_button_event")
        elif direction == "lcc":
            if signal not in PUMP_SIGNALS or type(value) is not bool:
                return
            self._lcc[signal] = value
            self._last_lcc_rx_us = rx_us
            self._lcc_rx_by_signal[signal] = rx_us
            self._latest_native_rx_us = rx_us
            self._input_dirty = True

    def _fresh_sensor(self, snapshot, now_ms):
        age = snapshot.get("sample_age_ms") if isinstance(snapshot, dict) else None
        sensor = snapshot.get("sensor_temperature_c") if isinstance(snapshot, dict) else None
        if isinstance(age, bool) or not isinstance(age, int) or age < 0:
            return None, None
        if age > MAX_INPUT_AGE_MS:
            return None, age
        if isinstance(sensor, bool) or not isinstance(sensor, (int, float)) or \
                not math.isfinite(float(sensor)):
            return None, age
        return float(sensor), age

    def _update_sensor(self, snapshot, now_ms):
        sensor, age = self._fresh_sensor(snapshot, now_ms)
        if sensor is None:
            self._sensor_temperature_c = None
            self._sensor_age_ms = age
            return False
        self._sensor_temperature_c = sensor
        self._sensor_age_ms = age
        return True

    def _check_fresh_inputs(self, snapshot, native_now_us):
        if not self._native_time(native_now_us):
            return "missing_native_clock"
        if not self._rx_is_fresh(self._last_gicar_rx_us, native_now_us):
            return "stale_gicar"
        if not self._rx_is_fresh(self._last_lcc_rx_us, native_now_us):
            return "stale_lcc"
        if not self._rx_is_fresh(self._last_sensor_rx_us, native_now_us):
            return "stale_temperature"
        for signal in PUMP_SIGNALS:
            if not self._rx_is_fresh(self._lcc_rx_by_signal.get(signal),
                                     native_now_us):
                return "stale_lcc"
        if snapshot.get("steam_mode") is True:
            return "steam_active"
        if snapshot.get("steam_mode_known") is not True:
            return "mode_uncertain"
        if self._gicar.get("steam_button", False):
            return "steam_button_event"
        if self._gicar.get("hot_water_button", False):
            return "hot_water_button_event"
        sensor, _age = self._fresh_sensor(snapshot, self._clock_ms())
        if sensor is None:
            return "stale_temperature"
        return None

    def _observe_timer_state(self, snapshot, native_now_us, now_ms):
        timer_state = snapshot.get("timer_state")
        if timer_state != "shot" and not self._known_idle_timer_state(timer_state):
            if self._claim is not None or self._logical_shot_active or \
                    not self._awaiting_start:
                self._block("timer_state_uncertain")
            else:
                self._blocked_until_idle = True
                self._idle_ready = False
                self._pending_brew_rise_rx_us = None
                self._reason = "timer_state_uncertain"
            return

        self._native_now_us = native_now_us
        if timer_state == "cleaning":
            if not self._cleaning_mode_seen:
                self._cleaning_mode_seen = True
                self._cleaning_release_seen = False
                self._pending_brew_rise_rx_us = None
            buttons_released = not self._gicar.get("brew_button", False) and \
                not self._gicar.get("hot_water_button", False)
            if buttons_released:
                self._cleaning_release_seen = True
                self._pending_brew_rise_rx_us = None
            elif not self._cleaning_release_seen or \
                    self._gicar.get("hot_water_button", False):
                self._pending_brew_rise_rx_us = None
            if self._logical_shot_active or self._claim is not None:
                self._end_extraction("cleaning_cycle")
            self._logical_shot_active = False
            self._blocked_until_idle = False
            self._idle_ready = True
            self._touch_or_mode_blocked = False
            self._awaiting_start = True
            self._phase = "armed" if self._enabled else "disabled"
            self._reason = "cleaning_cycle"
            return
        self._cleaning_mode_seen = False
        self._cleaning_release_seen = False
        if self._known_idle_timer_state(timer_state):
            if self._logical_shot_active or self._claim is not None:
                self._end_extraction("extraction_stopped")
            self._logical_shot_active = False
            self._blocked_until_idle = False
            self._idle_ready = True
            self._pending_brew_rise_rx_us = None
            self._touch_or_mode_blocked = False
            return

        if self._logical_shot_active:
            return
        rise_rx_us = self._pending_brew_rise_rx_us
        if self._idle_ready and not self._blocked_until_idle and \
                self._arm_native_us is not None and \
                self._native_time(rise_rx_us) and \
                self._arm_native_us < rise_rx_us <= native_now_us and \
                native_now_us - rise_rx_us <= MAX_INPUT_AGE_US:
            self._logical_shot_active = True
            self._start_rx_us = rise_rx_us
            self._awaiting_start = False
            self._phase = "waiting_for_path"
            self._reason = "waiting_for_pump_and_valve"
            self._pending_brew_rise_rx_us = None
            self._reset_pid()
            self._idle_ready = False
            return
        self._blocked_until_idle = True
        self._idle_ready = False
        self._pending_brew_rise_rx_us = None
        self._awaiting_start = True
        self._reason = "wait_for_fresh_brew_start"

    def _try_admit(self, snapshot, now_ms):
        if not custom_raw_target_allowed(self._settings):
            self._block("raw_target_out_of_range")
            self._armed = False
            self._phase = "disabled"
            return False
        if not self._enabled or not self._armed or self._claim is not None or \
                self._claim_pending_generation is not None or \
                self._awaiting_start or self._start_rx_us is None or \
                self._touch_or_mode_blocked:
            return False
        if not self._logical_shot_active or not self._is_path_active() or \
                self._last_lcc_rx_us is None or \
                self._last_lcc_rx_us < self._start_rx_us or \
                any(self._lcc_rx_by_signal.get(signal) is None or
                    self._lcc_rx_by_signal[signal] < self._start_rx_us
                    for signal in PUMP_SIGNALS) or \
                self._last_sensor_event_sequence is None or \
                self._sensor_temperature_c is None:
            return False
        generation = self._enable_generation
        self._claim_pending_generation = generation
        self._phase = "claim_pending"
        self._reason = "claim_pending"
        self._reset_pid()
        self._pending_control_actions.append(
            {"op": "claim", "generation": generation})
        self._control_actions_pending = True
        return True

    def _event_path_state(self, snapshot, now_ms):
        if not self._enabled:
            return
        native_now_us = snapshot.get("monotonic_us")
        reason = self._check_fresh_inputs(snapshot, native_now_us)
        if reason is not None:
            if self._claim is not None or not self._awaiting_start:
                self._block(reason)
            else:
                self._reason = reason
            return
        if self._claim is None:
            self._try_admit(snapshot, now_ms)
            return
        self._recompute_feedforward()
        self._apply_output()
