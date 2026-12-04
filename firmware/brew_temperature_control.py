"""Control action arbitration, cadence, PID, and status projection."""

try:
    from .brew_temperature_config import (
        DERIVATIVE_FILTER_TAU_S,
        MAX_CONTROL_GAP_US,
        MAX_LEASE_MS,
        PID_WINDOW_US,
        boiler_target_c,
        custom_raw_target_allowed,
        intervention_band_c
    )
except ImportError:
    from brew_temperature_config import (
        DERIVATIVE_FILTER_TAU_S,
        MAX_CONTROL_GAP_US,
        MAX_LEASE_MS,
        PID_WINDOW_US,
        boiler_target_c,
        custom_raw_target_allowed,
        intervention_band_c
    )
try:
    from .brew_temperature_runtime import (
        _ticks_diff
    )
except ImportError:
    from brew_temperature_runtime import (
        _ticks_diff
    )

class _BrewTemperatureControlMixin:
    def _queue_control_action_locked(self, action):
        """Coalesce pending idempotent output/renew actions for one claim."""
        operation = action.get("op")
        if operation in ("program", "renew"):
            claim = action.get("claim")
            generation = action.get("generation")
            segment_start = len(self._pending_control_actions)
            for index in range(segment_start - 1, -1, -1):
                previous = self._pending_control_actions[index]
                if previous.get("op") not in ("program", "renew") or \
                        previous.get("claim") is not claim or \
                        previous.get("generation") != generation:
                    break
                segment_start = index

            first_match = None
            index = segment_start
            while index < len(self._pending_control_actions):
                previous = self._pending_control_actions[index]
                if previous.get("op") == operation:
                    if first_match is None:
                        first_match = index
                        index += 1
                    else:
                        self._pending_control_actions.pop(index)
                    continue
                index += 1

            if operation == "program" and \
                    action.get("value") == self._last_program_value:
                # The latest output returned to the committed value, so any
                # pending transition in this segment is obsolete.
                if first_match is not None:
                    self._pending_control_actions.pop(first_match)
                self._control_actions_pending = bool(
                    self._pending_control_actions)
                return
            if first_match is not None:
                # Keep the operation's first position relative to renewals but
                # publish its latest value/tick.
                self._pending_control_actions[first_match] = action
                self._control_actions_pending = True
                return
        self._pending_control_actions.append(action)
        self._control_actions_pending = True

    def _take_control_actions_locked(self):
        """Detach the queued actions while the caller holds `_lock`."""
        actions = self._pending_control_actions
        self._pending_control_actions = []
        self._control_actions_pending = False
        return actions

    def _control_action_current_unlocked(self, claim, generation):
        """Avoid a forced lock yield before native I/O; validate again after."""
        generation_before = self._enable_generation
        enabled_before = self._enabled
        claim_before = self._claim
        generation_after = self._enable_generation
        enabled_after = self._enabled
        claim_after = self._claim
        return generation_before == generation_after == generation and \
            enabled_before and enabled_after and \
            claim_before is claim and claim_after is claim

    def _commit_control_action_results(self, results):
        """Publish native results together, validating each owner generation."""
        stale_successes = []
        self._acquire()
        try:
            for action, error, success_tick in results:
                claim = action["claim"]
                generation = action["generation"]
                current = self._enabled and \
                    generation == self._enable_generation and \
                    self._claim is claim
                if not current:
                    if error is None:
                        stale_successes.append((claim, generation))
                    continue
                if error is not None:
                    self._block("heater_claim_%s_failed" % action["op"])
                elif action["op"] == "program":
                    self._last_program_value = action["value"]
                    self._last_program_tick = action["tick"]
                elif action["op"] == "renew":
                    self._last_renew_tick = action["tick"]
                    previous_renew_tick = self._last_successful_renew_tick
                    if previous_renew_tick is not None:
                        gap_ms = _ticks_diff(success_tick, previous_renew_tick)
                        self._last_successful_renew_gap_ms = gap_ms
                        if self._max_successful_renew_gap_ms is None or \
                                gap_ms > self._max_successful_renew_gap_ms:
                            self._max_successful_renew_gap_ms = gap_ms
                    self._last_successful_renew_tick = success_tick
            followups = self._take_control_actions_locked()
        finally:
            self._release()
        for claim, generation in stale_successes:
            self._release_detached_claim(claim, generation)
        return followups

    def _run_claim_action(self, action):
        """Keep claim acquisition's native call and generation commit ordered."""
        generation = action["generation"]
        self._acquire()
        try:
            current = self._enabled and \
                generation == self._enable_generation and \
                self._claim_pending_generation == generation
        finally:
            self._release()
        if not current:
            return []
        try:
            claim = self.control.claim("brew-temperature",
                                       ("heater_request",),
                                       lease_ms=MAX_LEASE_MS)
        except Exception as exc:
            code = getattr(exc, "code", "heater_claim_failed")
            self._acquire()
            try:
                current = self._enabled and \
                    generation == self._enable_generation and \
                    self._claim_pending_generation == generation
                if self._claim_pending_generation == generation:
                    self._claim_pending_generation = None
                if current:
                    self._block(
                        "manual_heater_conflict"
                        if code == "override_conflict" else "heater_claim_failed")
                followups = self._take_control_actions_locked()
            finally:
                self._release()
            return followups

        self._acquire()
        try:
            current = self._enabled and \
                generation == self._enable_generation and \
                self._claim_pending_generation == generation and \
                self._claim is None and self._logical_shot_active
            if self._claim_pending_generation == generation:
                self._claim_pending_generation = None
            if current:
                self._claim = claim
                self._phase = "controlling"
                self._reason = None
                self._awaiting_start = False
                self._last_successful_renew_tick = None
                self._last_successful_renew_gap_ms = None
                self._max_successful_renew_gap_ms = None
                self._reset_pid()
                if self._update_pid(self._sensor_temperature_c,
                                    self._last_sensor_rx_us):
                    self._apply_output()
            stale = not current or self._claim is not claim
            followups = self._take_control_actions_locked()
        finally:
            self._release()
        if stale:
            self._release_detached_claim(claim, generation)
        return followups

    def _apply_output(self):
        if self._claim is None:
            return
        self._demand = max(0.0, min(1.0,
            self._pid_duty + self._feedforward_duty))
        now_ms = self._clock_ms()
        now_us = self._latest_native_rx_us
        if now_us is None:
            now_us = self._last_control_rx_us
        if now_us is None:
            return
        if self._window_origin_us is None:
            self._window_origin_us = now_us
        phase_us = (now_us - self._window_origin_us) % PID_WINDOW_US
        heater_on = phase_us < int(self._demand * PID_WINDOW_US)
        program_pending = False
        for action in reversed(self._pending_control_actions):
            if action.get("op") not in ("program", "renew") or \
                    action.get("claim") is not self._claim or \
                    action.get("generation") != self._enable_generation:
                break
            if action.get("op") == "program":
                program_pending = True
                break
        if self._last_program_value is None or \
                self._last_program_value != heater_on or program_pending:
            self._queue_control_action_locked({
                "op": "program", "claim": self._claim,
                "generation": self._enable_generation,
                "value": heater_on, "tick": now_ms})
        if self._last_renew_tick is None or \
                _ticks_diff(now_ms, self._last_renew_tick) >= 200:
            self._queue_control_action_locked({
                "op": "renew", "claim": self._claim,
                "generation": self._enable_generation, "tick": now_ms})

    def _flush_control_actions(self, actions=None):
        """Run detached native actions off-lock and commit results in batches."""
        if actions is None:
            if not self._control_actions_pending:
                return
            self._acquire()
            try:
                actions = self._take_control_actions_locked()
            finally:
                self._release()
        if not actions:
            return

        for _ in range(16):
            if not actions:
                return
            followups = []
            results = []
            failed = []
            for action in actions:
                operation = action.get("op")
                claim = action.get("claim")
                generation = action.get("generation")
                if operation == "release":
                    self._release_detached_claim(claim, generation)
                    continue
                if operation == "claim":
                    followups.extend(self._run_claim_action(action))
                    continue
                if operation not in ("program", "renew"):
                    continue
                if any(failed_claim is claim and failed_generation == generation
                       for failed_claim, failed_generation in failed):
                    continue
                if not self._control_action_current_unlocked(claim, generation):
                    continue
                try:
                    if operation == "program":
                        claim.program([{"duration_frames": 1,
                                        "values": {"heater_request": action["value"]}}],
                                      hold=True)
                    else:
                        claim.renew(MAX_LEASE_MS)
                except Exception as exc:
                    results.append((action, exc, None))
                    failed.append((claim, generation))
                    continue
                success_tick = self._clock_ms() if operation == "renew" else None
                results.append((action, None, success_tick))
            if results:
                followups.extend(self._commit_control_action_results(results))
            actions = followups

        # Preserve a bounded flush loop without losing claim/release actions if
        # a claim operation keeps generating followup work.
        if actions:
            self._acquire()
            try:
                self._pending_control_actions = \
                    actions + self._pending_control_actions
                self._control_actions_pending = bool(
                    self._pending_control_actions)
            finally:
                self._release()

    def _release_detached_claim(self, claim, generation):
        if claim is None or getattr(claim, "_released", False):
            return
        try:
            defer = getattr(self.control, "defer_claim_release", None)
            if callable(defer):
                if defer(claim):
                    return
            else:
                claim.release()
                return
        except Exception:
            pass
        self._acquire()
        try:
            if self._enable_generation == generation and not self._enabled:
                self._reason = "claim_release_pending"
        finally:
            self._release()

    def _is_path_active(self):
        return bool(self._lcc.get("brew_path_pump", False) and
                    self._lcc.get("brew_path_valve", False))

    def _recompute_feedforward(self):
        active = self._phase == "controlling" and self._logical_shot_active and \
            self._is_path_active()
        self._feedforward_duty = 0.0
        self._estimated_flow_ml_s = self._settings["flow_ml_s"] if active else 0.0

    def step(self, snapshot=None):
        """One synchronous step; private owner batches remain owner-only."""
        if self._native_required:
            return self.status()
        return self._step(snapshot, return_status=True)

    def owner_step(self):
        """Drain private reader batches in the worker step's state transaction."""
        if self._native_required:
            return None
        self._step(None, return_status=False, drain_owner_inputs=True)

    def _step(self, snapshot, return_status, drain_owner_inputs=False):
        snapshot_error = False
        if snapshot is None:
            try:
                snapshot = self.transport.snapshot()
            except Exception:
                snapshot_error = True
        self._acquire()
        input_overflow = False
        deactivated_resources = None
        control_actions = []
        try:
            # Validate and detach in one state transaction. Settings revision
            # and enable generation cannot change between the guard and disable.
            if self._enabled and not custom_raw_target_allowed(self._settings):
                claim, subscriptions = self._deactivate_locked(
                    "raw_target_out_of_range")
                deactivated_resources = (
                    claim, subscriptions, self._enable_generation)
            if drain_owner_inputs:
                input_overflow = self._drain_owner_input_batches_locked()
            now_ms = self._clock_ms()
            if snapshot_error:
                self._sensor_temperature_c = None
                self._sensor_age_ms = None
                self._block("snapshot_unavailable")
            elif not self._enabled:
                sensor, age = self._fresh_sensor(snapshot, now_ms)
                self._sensor_temperature_c = sensor
                self._sensor_age_ms = age
            else:
                self._step_locked(snapshot, now_ms)
        except Exception as exc:
            self._block("controller_exception:%s" % type(exc).__name__)
        finally:
            if input_overflow and self._enabled:
                self._block("observation_gap")
            control_actions = self._take_control_actions_locked()
            self._release()
        if deactivated_resources is not None:
            self._cleanup_deactivated_resources(*deactivated_resources)
        self._flush_control_actions(control_actions)
        if return_status:
            return self.status()

    def _step_locked(self, snapshot, now_ms):
        native_now_us = snapshot.get("monotonic_us")
        if not self._native_time(native_now_us):
            self._block("missing_native_clock")
            return
        if self._native_now_us is not None and native_now_us < self._native_now_us:
            self._block("native_clock_regressed")
            return
        self._observe_timer_state(snapshot, native_now_us, now_ms)
        sensor, age = self._fresh_sensor(snapshot, now_ms)
        self._sensor_temperature_c = sensor
        self._sensor_age_ms = age
        reason = self._check_fresh_inputs(snapshot, native_now_us)
        if reason is not None:
            self._block(reason)
            return
        sequence = snapshot.get("sequence")
        new_sensor = sequence != self._last_sensor_event_sequence
        if new_sensor:
            if self._last_sensor_rx_us is None:
                self._block("missing_monotonic_timestamp")
                return
            if self._claim is not None and not self._update_pid(
                    sensor, self._last_sensor_rx_us):
                return
            self._last_sensor_event_sequence = sequence
            self._sensor_temperature_c = sensor
            self._sensor_age_ms = age
            if self._claim is not None:
                self._recompute_feedforward()
                self._apply_output()
        elif self._claim is not None:
            if self._input_dirty:
                self._recompute_feedforward()
                self._apply_output()
                self._input_dirty = False
            if self._last_renew_tick is None or \
                    _ticks_diff(now_ms, self._last_renew_tick) >= 200:
                self._queue_control_action_locked({
                    "op": "renew", "claim": self._claim,
                    "generation": self._enable_generation, "tick": now_ms})
        if self._claim is None and self._claim_pending_generation is None and \
                self._logical_shot_active:
            self._try_admit(snapshot, now_ms)
        self._input_dirty = False

    def _update_pid(self, temperature_c, sample_rx_us):
        if self._last_control_rx_us is None:
            self._last_control_rx_us = sample_rx_us
            self._last_control_temperature_c = temperature_c
            self._integral = 0.0
            self._filtered_derivative = 0.0
            error = boiler_target_c(self._settings) - temperature_c
            self._pid_duty = self._settings["kp"] * error
            self._recompute_feedforward()
            return True
        elapsed_us = sample_rx_us - self._last_control_rx_us
        if elapsed_us <= 0 or elapsed_us > MAX_CONTROL_GAP_US:
            self._block("control_timing_gap")
            return False
        dt = elapsed_us / 1000000.0
        error = boiler_target_c(self._settings) - temperature_c
        raw_derivative = -(temperature_c - self._last_control_temperature_c) / dt
        alpha = dt / (DERIVATIVE_FILTER_TAU_S + dt)
        derivative = self._filtered_derivative + \
            alpha * (raw_derivative - self._filtered_derivative)
        proportional = self._settings["kp"] * error
        feedforward = 0.0
        flow = self._settings["flow_ml_s"] if \
            self._phase == "controlling" and self._logical_shot_active and \
            self._is_path_active() else 0.0
        ki = self._settings["ki"]
        if ki > 0.0:
            integral_candidate = self._integral + error * dt
            if ki * integral_candidate > 1.0:
                integral_candidate = 1.0 / ki
            if ki * integral_candidate < -1.0:
                integral_candidate = -1.0 / ki
            # Match native admission: feedforward consumes headroom; transient
            # derivative action must not admit extra stored correction.
            base_candidate = proportional + ki * integral_candidate + feedforward
            if (0.0 <= base_candidate <= 1.0) or \
                    (base_candidate > 1.0 and error < 0.0) or \
                    (base_candidate < 0.0 and error > 0.0):
                self._integral = integral_candidate
            elif self._integral * error < 0.0:
                self._integral = integral_candidate if \
                    self._integral * integral_candidate > 0.0 else 0.0
        else:
            self._integral = 0.0
        self._filtered_derivative = derivative
        self._last_control_rx_us = sample_rx_us
        self._last_control_temperature_c = temperature_c
        self._feedforward_duty = feedforward
        self._estimated_flow_ml_s = flow
        self._pid_duty = proportional + self._settings["ki"] * self._integral + \
            self._settings["kd"] * derivative
        return True

    def _reset_pid(self):
        self._integral = 0.0
        self._filtered_derivative = 0.0
        self._last_control_rx_us = None
        self._last_control_temperature_c = None
        self._pid_duty = 0.0
        self._feedforward_duty = 0.0
        self._demand = 0.0
        self._estimated_flow_ml_s = 0.0
        self._window_origin_us = None
        self._last_program_tick = None
        self._last_renew_tick = None
        self._last_program_value = None

    def _end_extraction(self, reason):
        claim = self._claim
        self._claim = None
        self._claim_pending_generation = None
        self._retain_pending_releases_locked()
        self._logical_shot_active = False
        self._awaiting_start = True
        self._start_rx_us = None
        self._pending_brew_rise_rx_us = None
        self._phase = "armed" if self._enabled else "disabled"
        self._reason = reason
        self._reset_pid()
        if claim is not None:
            self._pending_control_actions.append({
                "op": "release", "claim": claim,
                "generation": self._enable_generation})
            self._control_actions_pending = True

    def _block(self, reason):
        self._touch_or_mode_blocked = True
        self._end_extraction(reason)
        self._awaiting_start = True
        self._idle_ready = False
        self._blocked_until_idle = True

    def _status_locked(self):
        return {
            "available": bool(self._available and not self._storage_uncertain),
            "activation_inhibited": False,
            "enabled": self._enabled,
            "enabled_preference": self._enabled_preference,
            "enabled_preference_state": self._enabled_preference_state,
            "enabled_preference_error": self._enabled_preference_error,
            "steam_enabled": self._steam_enabled,
            "steam_enabled_preference": self._steam_enabled_preference,
            "steam_enabled_preference_state":
                self._steam_enabled_preference_state,
            "steam_enabled_preference_error":
                self._steam_enabled_preference_error,
            "preheat_enabled": self._preheat_enabled,
            "preheat_enabled_preference": self._preheat_enabled_preference,
            "preheat_enabled_preference_state":
                self._preheat_enabled_preference_state,
            "preheat_enabled_preference_error":
                self._preheat_enabled_preference_error,
            "armed": self._armed,
            "active": self._claim is not None,
            "phase": self._phase,
            "reason": self._reason or self._error,
            "revision": self._revision,
            "settings": dict(self._settings),
            "target_temperature_c": self._settings["target_temperature_c"],
            "brew_reference_temperature_c": self._settings["target_temperature_c"],
            "boiler_target_temperature_c": boiler_target_c(self._settings),
            "steam_target_temperature_c": self._settings["steam_target_c"],
            "b_intervention_reference_c": intervention_band_c(self._settings),
            "sensor_temperature_c": self._sensor_temperature_c,
            "sample_age_ms": self._sensor_age_ms,
            "pid_demand": self._pid_duty,
            "feedforward_demand": self._feedforward_duty,
            "heater_demand": self._demand,
            "estimated_flow_ml_s": self._estimated_flow_ml_s,
            "flow_is_estimate": True,
            "last_successful_renew_gap_ms": self._last_successful_renew_gap_ms,
            "max_successful_renew_gap_ms": self._max_successful_renew_gap_ms,
            "target_mirror_error": self._mirror_error,
            "target_mirror_state": self._mirror_state,
            "target_mirror_job_id": self._mirror_job_id,
            "steam_target_mirror_error": self._steam_target_mirror_error,
            "storage_error": self._error,
            "worker_error": self.storage_worker_state.error,
            "graph_settings": self.preferences._graph_settings_snapshot_locked(),
        }

    def status(self):
        native_status = self._native_status_snapshot() if self._native_required else None
        self._acquire()
        try:
            result = self._status_locked()
        finally:
            self._release()
        if self._native_required:
            if native_status is None:
                result["armed"] = False
                result["active"] = False
                result["phase"] = "stock"
                result["reason"] = self._native_error or \
                    "native_brew_status_unavailable"
                result["algorithm_error"] = self._native_error or \
                    "native_brew_status_unavailable"
                result["algorithm_error_detail"] = self._native_error_detail
            else:
                result["armed"] = bool(native_status.get("armed"))
                result["active"] = bool(native_status.get("active"))
                result["last_revocation"] = native_status.get("last_revocation")
                result["last_stop"] = native_status.get("last_stop")
                phase = native_status.get("phase", "stock")
                result["phase"] = "disabled" if phase == "disarmed" else phase
                result["reason"] = (
                    self._native_error if not native_status.get("loaded") else None
                ) or native_status.get("reason") or self._native_error
                result["algorithm_loaded"] = bool(native_status.get("loaded"))
                result["algorithm_identity"] = native_status.get("identity")
                result["algorithm_source"] = native_status.get("algorithm_source")
                result["algorithm_abi_version"] = native_status.get(
                    "algorithm_abi_version", 0)
                result["algorithm_error"] = None if native_status.get("loaded") else \
                    self._native_error or native_status.get("reason")
                result["algorithm_error_detail"] = None if native_status.get("loaded") else \
                    self._native_error_detail
                result["sensor_temperature_c"] = native_status.get(
                    "sensor_temperature_c")
                result["sample_age_ms"] = native_status.get("sensor_age_ms")
                result["pid_demand"] = native_status.get("pid_demand", 0.0)
                result["feedforward_demand"] = native_status.get(
                    "feedforward_demand", 0.0)
                result["heater_demand"] = native_status.get("heater_demand", 0.0)
                result["active_thermal_model"] = native_status.get(
                    "active_thermal_model")
                result["estimated_flow_ml_s"] = native_status.get(
                    "estimated_flow_ml_s", 0.0)
                result["steam_override_configured"] = bool(
                    native_status.get("steam_override_enabled"))
                result["steam_override_active"] = bool(
                    native_status.get("active") and
                    native_status.get("control_mode") == 2)
                result["steam_target_temperature_c"] = native_status.get(
                    "steam_target_temperature_c",
                    self._settings["steam_target_c"])
                result["steam_pid_demand"] = native_status.get(
                    "steam_pid_demand", 0.0)
                result["preheat_override_configured"] = bool(
                    native_status.get("preheat_override_enabled"))
                result["preheat_override_active"] = bool(
                    native_status.get("active") and
                    native_status.get("control_mode") == 3)
                result["preheat_target_temperature_c"] = native_status.get(
                    "preheat_target_temperature_c")
                result["preheat_pid_demand"] = native_status.get(
                    "preheat_pid_demand", 0.0)
                result["brew_override_active"] = bool(
                    native_status.get("active") and
                    native_status.get("control_mode") == 1)
                result["control_mode"] = native_status.get("control_mode", 0)
                result["native_step_count"] = native_status.get("steps", 0)
                result["native_last_step_us"] = native_status.get("last_step_us", 0)
                result["native_max_step_us"] = native_status.get("max_step_us", 0)
                result["native_last_cycle_us"] = native_status.get(
                    "last_cycle_us", 0)
                result["native_max_cycle_us"] = native_status.get(
                    "max_cycle_us", 0)
                result["native_last_bridge_us"] = native_status.get(
                    "last_bridge_us", 0)
                result["native_max_bridge_us"] = native_status.get(
                    "max_bridge_us", 0)
                result["native_average_interval_us"] = native_status.get(
                    "average_interval_us", 0)
                result["native_step_overruns"] = native_status.get(
                    "step_overruns", 0)
                result["native_telemetry_gap_generation"] = native_status.get(
                    "telemetry_gap_generation", 0)
                result["native_machine_event_sequence"] = native_status.get(
                    "machine_event_sequence", 0)
                result["native_machine_event_lost"] = native_status.get(
                    "machine_event_lost", 0)
                result["temperature_learning"] = native_status.get(
                    "temperature_learning")
        return result

    def current(self):
        result = self.status()
        result.update(result["settings"])
        return result

    def settings_snapshot(self):
        self._acquire()
        try:
            return {"settings": dict(self._settings),
                    "revision": self._revision,
                    "pending_job_id": self._pending.get("config_job_id")
                        if self._pending is not None else None}
        finally:
            self._release()
