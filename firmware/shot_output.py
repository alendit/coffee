"""Output-stop settings, native decision observation and completed-shot learning."""
import math
import time


AUTO_STOP_TICK_MS = 100
AUTO_STOP_SAMPLE_AGE_MS = 500
AUTO_STOP_DEFAULT_RUNOUT_CG = 0
AUTO_STOP_MAX_RUNOUT_CG = 1000
AUTO_STOP_DEFAULT_DELAY_MS = 500
AUTO_STOP_MAX_DELAY_MS = 5000
AUTO_STOP_MAX_FLOW_CG_S = 1000
AUTO_STOP_MAX_CORRECTION_CG = 1000
# native_transport/data_plane.h sets the command text buffer to 24 bytes;
# native_transport/coffee_uart.c requires room for its terminating NUL.
DISPLAY_TEXT_MAX_BYTES = 23


def _bounded_display_text(value):
    if not isinstance(value, str) or len(value) > DISPLAY_TEXT_MAX_BYTES:
        return "Stop status unavailable"
    for character in value:
        if ord(character) >= 128:
            return "Stop status unavailable"
    return value


def _finite_display_number(value, minimum, maximum):
    try:
        value = float(value)
    except (TypeError, ValueError, OverflowError):
        return False
    return math.isfinite(value) and minimum <= value <= maximum


def target_centigrams(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError("target must be a number of grams")
    try:
        grams = float(value)
    except (TypeError, ValueError, OverflowError):
        raise ValueError("target must be a number of grams")
    if not math.isfinite(grams) or grams <= 0:
        raise ValueError("target must be positive and finite")
    return max(1, int(grams * 100.0 + 0.5))


def runout_centigrams(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError("runout must be a number of grams")
    try:
        grams = float(value)
    except (TypeError, ValueError, OverflowError):
        raise ValueError("runout must be a number of grams")
    if not math.isfinite(grams) or grams < 0.0 or grams > 10.0:
        raise ValueError("runout must be 0..10 g in 0.1 g steps")
    centigrams = int(grams * 100.0 + 0.5)
    if not 0 <= centigrams <= AUTO_STOP_MAX_RUNOUT_CG or \
            centigrams % 10 != 0 or abs(grams * 100.0 - centigrams) > 0.001:
        raise ValueError("runout must be 0..10 g in 0.1 g steps")
    return centigrams


def delay_milliseconds(value):
    if not _integer(value) or not 0 <= value <= AUTO_STOP_MAX_DELAY_MS:
        raise ValueError("delay must be an integer from 0..5000 ms")
    return value


def _ticks_ms():
    if hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    return int(time.monotonic() * 1000)


def _ticks_diff(later, earlier):
    if hasattr(time, "ticks_diff"):
        return time.ticks_diff(later, earlier)
    return later - earlier


def _ticks_add(ticks, delta):
    if hasattr(time, "ticks_add"):
        return time.ticks_add(ticks, delta)
    return ticks + delta


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _flag(value):
    if type(value) is bool:
        return value
    if _integer(value) and value in (0, 1):
        return value == 1
    return None


class OutputStopPolicy:
    """Run threshold decisions on ControlService's existing owner thread."""

    def __init__(self, transport, scale_status_provider, initial_settings=None,
                 publish_snapshot=None):
        self.transport = transport
        self.scale_status_provider = scale_status_provider
        self._publish_snapshot = publish_snapshot
        self.enabled = True
        self.runout_cg = AUTO_STOP_DEFAULT_RUNOUT_CG
        self.delay_ms = AUTO_STOP_DEFAULT_DELAY_MS
        self._current_target_cg = None
        self.revision = 0
        self.wait_for_idle = True
        self._scalar_wait_for_idle = False
        self._last_tick_ms = None
        self._step_deferred = False
        self._freshness_deadline_ms = None
        self._button_value = None
        self._button_rx_us = None
        self._button_rise_rx_us = None
        self._observed_run_generation = None
        self._observed_lifecycle_epoch = None
        self._candidate = None
        self._blocked_shot_id = None
        self._current_shot_id = None
        self._current_output_cg = None
        self._current_predicted_mcg = None
        self._current_correction_mcg = None
        self._stop_decision = None
        self._stop_decision_key = None
        self._learning_pending_candidate = None
        self._learning_last_completed_sequence = 0
        self._learning_last_submitted_shot_id = None
        self._learning_last_accepted_shot_id = None
        self._learning_last_rejected_shot_id = None
        self._learning_last_rejected_reason = None
        self._learning_last_error = None
        self._learning_last_profile_key = None
        self._learning_reset_profile_key = None
        self._learning_reset_error = None
        self._learning_reset_epoch = 0
        self._current_learning_correction_cg = 0
        self._current_learning_shot_id = None
        self._state = "waiting_for_idle"
        self._reason = None
        self._last_stop_state = "none"
        self._last_stop_shot_id = None
        self._last_stop_reason = None
        self._published_key = None
        if initial_settings is not None:
            self.restore_settings(initial_settings, publish=False)
        self._publish()

    @staticmethod
    def normalize_target(value):
        return target_centigrams(value)

    @staticmethod
    def normalize_runout(value):
        return runout_centigrams(value)

    @staticmethod
    def normalize_delay(value):
        return delay_milliseconds(value)

    def configure(self, enabled, runout_g=None, delay_ms=None):
        if type(enabled) is not bool:
            raise ValueError("invalid output-stop configuration")
        runout_cg = self.runout_cg if runout_g is None else \
            runout_centigrams(runout_g)
        delay_ms = self.delay_ms if delay_ms is None else \
            delay_milliseconds(delay_ms)
        baseline_changed = runout_cg != self.runout_cg or \
            delay_ms != self.delay_ms
        if self.revision >= 0x7ffffffe:
            raise ValueError("output-stop revision is exhausted")
        was_enabled = self.enabled
        staged = self._candidate is not None and self._candidate.get("profile_yield")
        if not enabled and not staged:
            result = self.transport.brew_output_stop(
                False, "", 0, 0, 0, 0, 0, 0, 0, 0, 5000)
            if result.get("command_result") != 0:
                raise ValueError("Native stop disable was not accepted.")
        self.enabled = enabled
        if enabled != was_enabled:
            self._scalar_wait_for_idle = enabled
        self.runout_cg = runout_cg
        self.delay_ms = delay_ms
        self.revision += 1
        self._last_tick_ms = None
        self._step_deferred = False
        self._freshness_deadline_ms = None
        if baseline_changed:
            if self._learning_pending_candidate is not None:
                self._reject_learning(
                    self._learning_pending_candidate.get("shot_id"),
                    "stop_baseline_changed")
            self._learning_last_profile_key = None
            self._learning_reset_epoch += 1
            if self._candidate is None:
                self._current_learning_correction_cg = 0
            self._queue_learning_reset(None)
        if staged:
            self._reason = "Updated settings apply to the next shot."
        elif not enabled:
            self.wait_for_idle = False
            self._candidate = None
            self._blocked_shot_id = None
            self._current_shot_id = None
            self._current_output_cg = None
            self._current_predicted_mcg = None
            self._current_correction_mcg = None
            self._current_target_cg = None
            self._state = "disabled"
            self._reason = None
        elif not was_enabled:
            self._candidate = None
            self._current_shot_id = None
            self._current_output_cg = None
            self._current_predicted_mcg = None
            self._current_correction_mcg = None
            self._current_target_cg = None
            self._state = "waiting_for_idle"
            self._reason = "Applies after the current shot has ended."
        elif self._candidate is None:
            self._reason = "Updated estimate applies to the next shot."
        self._publish()

    def restore_settings(self, settings, publish=True):
        """Install startup-loaded durable values before any shot is observed."""
        if self.revision != 0 or self._candidate is not None:
            raise ValueError("output-stop settings can only be restored at startup")
        if not isinstance(settings, dict) or type(settings.get("enabled")) is not bool:
            raise ValueError("invalid output-stop settings record")
        runout_cg = settings.get("runout_cg")
        if not _integer(runout_cg) or not 0 <= runout_cg <= AUTO_STOP_MAX_RUNOUT_CG or \
                runout_cg % 10 != 0:
            raise ValueError("invalid output-stop runout record")
        delay_ms = delay_milliseconds(settings.get("delay_ms"))
        self.enabled = settings["enabled"]
        self.runout_cg = runout_cg
        self.delay_ms = delay_ms
        self.wait_for_idle = self.enabled
        self._last_tick_ms = None
        self._step_deferred = False
        self._freshness_deadline_ms = None
        self._candidate = None
        self._blocked_shot_id = None
        self._current_shot_id = None
        self._current_output_cg = None
        self._current_predicted_mcg = None
        self._current_correction_mcg = None
        self._current_target_cg = None
        self._state = "waiting_for_idle" if self.enabled else "disabled"
        self._reason = None
        if publish:
            self._publish()

    def bind_scale_provider(self, provider):
        if not callable(provider):
            return False
        if self.scale_status_provider is None:
            self.scale_status_provider = provider
            self._publish()
        return self.scale_status_provider is not None

    def snapshot(self):
        return {
            "available": callable(self.scale_status_provider),
            "runtime_id": self.transport.runtime_id,
            "enabled": self.enabled,
            "runout_g": self.runout_cg / 100.0,
            "delay_ms": self.delay_ms,
            "target_g": None if self._current_target_cg is None else
                self._current_target_cg / 100.0,
            "revision": self.revision,
            "state": self._state,
            "reason": self._reason,
            "shot_id": self._current_shot_id,
            "output_g": None if self._current_output_cg is None else
                self._current_output_cg / 100.0,
            "predicted_yield_g": None if self._current_predicted_mcg is None else
                self._current_predicted_mcg / 100000.0,
            "correction_g": None if self._current_correction_mcg is None else
                self._current_correction_mcg / 100000.0,
            "stop_decision": self._stop_decision,
            "last_stop": {"state": self._last_stop_state,
                          "shot_id": self._last_stop_shot_id,
                          "reason": self._last_stop_reason},
            "learning": self._learning_snapshot(),
        }

    def _read_learning_storage(self):
        getter = getattr(self.transport, "stop_learning_status", None)
        if not callable(getter):
            self._learning_last_error = "storage_api_unavailable"
            return None
        try:
            status = getter()
        except Exception as exc:
            self._learning_last_error = type(exc).__name__
            return None
        if not isinstance(status, dict):
            self._learning_last_error = "invalid_storage_status"
            return None
        self._learning_last_error = status.get("error")
        return status

    def _learning_snapshot(self):
        status = self._read_learning_storage()
        profile_key = self._learning_last_profile_key
        if self._candidate is not None:
            profile_key = self._candidate.get("learning_profile_key")
        self._reconcile_learning_reset(profile_key, status)
        profile_match = status is not None and \
            status.get("loaded") is True and \
            status.get("available") is True and \
            self._learning_last_profile_key is not None and \
            status.get("profile_key") == self._learning_last_profile_key
        correction_cg = status.get("correction_cg", 0) if profile_match else 0
        if profile_match:
            self._learning_last_accepted_shot_id = \
                status.get("last_trained_shot_id")
        return {
            "available": bool(status is not None and status.get("loaded")),
            "pending": bool(status and status.get("pending")),
            "reset_pending": self._learning_reset_profile_key is not None,
            "reset_error": self._learning_reset_error,
            "profile_match": bool(profile_match),
            "correction_g": correction_cg / 100.0,
            "applied_to_shot_id": self._current_learning_shot_id,
            "applied_correction_g":
                self._current_learning_correction_cg / 100.0,
            "last_trained_shot_id": status.get("last_trained_shot_id")
                if status else None,
            "last_accepted_shot_id": self._learning_last_accepted_shot_id,
            "last_rejected_shot_id": self._learning_last_rejected_shot_id,
            "last_rejected_reason": self._learning_last_rejected_reason,
            "error": self._learning_reset_error or self._learning_last_error,
        }

    def _queue_learning_reset(self, profile_key):
        reset = getattr(self.transport, "stop_learning_reset", None)
        self._learning_reset_profile_key = profile_key or ""
        if not callable(reset):
            self._learning_reset_error = "storage_api_unavailable"
            self._learning_last_error = self._learning_reset_error
            return False
        try:
            reset(profile_key)
        except Exception as exc:
            self._learning_reset_error = type(exc).__name__
            self._learning_last_error = self._learning_reset_error
            return False
        self._learning_reset_error = None
        self._learning_last_error = None
        return True

    def _reconcile_learning_reset(self, profile_key, status):
        reset_profile_key = self._learning_reset_profile_key
        if reset_profile_key is None or (reset_profile_key != "" and
                                         reset_profile_key != profile_key):
            return False
        if not isinstance(status, dict) or status.get("loaded") is not True:
            if isinstance(status, dict) and status.get("error"):
                self._learning_reset_error = status.get("error")
            elif self._learning_reset_error is None:
                self._learning_reset_error = "reset_state_unavailable"
            return True
        reset_complete = status.get("pending") is not True and (
            (reset_profile_key == "" and (
                status.get("available") is not True or
                (status.get("profile_key") == "" and
                 status.get("correction_cg") == 0))) or
            (reset_profile_key == profile_key and
             status.get("available") is True and
             status.get("profile_key") == profile_key and
             status.get("correction_cg") == 0))
        if reset_complete:
            self._learning_reset_profile_key = None
            self._learning_reset_error = None
            return False
        if status.get("error"):
            self._learning_reset_error = status.get("error")
        elif status.get("pending") is not True and \
                self._learning_reset_error is None:
            self._learning_reset_error = "reset_unconfirmed"
        return True

    def reset_learning(self):
        if self._learning_pending_candidate is not None:
            self._reject_learning(
                self._learning_pending_candidate.get("shot_id"),
                "learning_reset")
        self._learning_reset_epoch += 1
        reset = self._queue_learning_reset(None)
        self._publish()
        return reset

    def _publish(self):
        value = self.snapshot()
        last_stop = value["last_stop"]
        key = (value["available"], value["enabled"], value["runout_g"],
               value["delay_ms"], value["target_g"],
               value["revision"], value["state"], value["reason"],
               value["shot_id"], value["output_g"],
               value["predicted_yield_g"], value["correction_g"],
               self._stop_decision_key,
               last_stop["state"],
               last_stop["shot_id"], last_stop["reason"])
        if key != self._published_key:
            self._published_key = key
            if callable(self._publish_snapshot):
                self._publish_snapshot()

    def _set_state(self, state, reason=None, shot_id=None, output_cg=None):
        self._state = state
        self._reason = reason
        self._current_shot_id = shot_id
        self._current_output_cg = output_cg
        self._publish()

    def _inhibit(self, shot_id, reason):
        missing_shot_id = shot_id is None
        if missing_shot_id:
            shot_id = self._candidate["shot_id"] if self._candidate else \
                self._current_shot_id
        # Preserve the first failure after the live recorder drops its identity.
        # An idle snapshot must not erase why a completed shot did not stop.
        if isinstance(shot_id, str) and shot_id and \
                self._last_stop_shot_id != shot_id:
            self._last_stop_state = "inhibited"
            self._last_stop_shot_id = shot_id
            self._last_stop_reason = reason
        self._candidate = None
        self._blocked_shot_id = shot_id
        if missing_shot_id:
            self.wait_for_idle = True
        self._set_state("inhibited", reason, shot_id)

    def _button_fresh(self, now_us):
        received_us = self._button_rx_us
        return self._button_value is not None and \
            _integer(received_us) and 0 <= now_us - received_us <= \
            AUTO_STOP_SAMPLE_AGE_MS * 1000

    @staticmethod
    def _machine_fresh(machine):
        if not isinstance(machine, dict):
            return False
        age = machine.get("sample_age_ms")
        now_us = machine.get("monotonic_us")
        return _integer(age) and 0 <= age <= AUTO_STOP_SAMPLE_AGE_MS and \
            _integer(now_us) and now_us > 0

    @staticmethod
    def _normalized_address(value):
        if not isinstance(value, str):
            return None
        address = "".join(char for char in value if char not in ":-")
        return address.lower() if len(address) == 12 else None

    @staticmethod
    def _native_address(value):
        if not isinstance(value, (bytes, bytearray)) or len(value) != 6:
            return None
        # coffee_ble.format_address displays the native GATT address in
        # reverse byte order; compare against that established identity.
        return "".join("%02x" % byte for byte in reversed(value))

    def _observe_uart_run(self, projection):
        run_generation = projection.get("run_generation")
        lifecycle_epoch = projection.get("lifecycle_epoch")
        if not _integer(run_generation) or run_generation <= 0 or \
                not _integer(lifecycle_epoch) or lifecycle_epoch <= 0:
            return False
        previous = (self._observed_run_generation,
                    self._observed_lifecycle_epoch)
        current = (run_generation, lifecycle_epoch)
        self._observed_run_generation, self._observed_lifecycle_epoch = current
        if previous[0] is None or previous == current:
            return False

        candidate = self._candidate
        if candidate is not None:
            shot_id = candidate["shot_id"]
            if candidate.get("status_missing") and not candidate.get("attempted"):
                self._last_stop_state = "unknown"
                self._last_stop_shot_id = shot_id
                self._last_stop_reason = "UART run ended before the native stop receipt could be read."
                candidate["attempted"] = True
            if candidate.get("attempted"):
                # Keep the existing attempted/requested/unknown outcome while
                # requiring a fresh idle before this policy can admit again.
                self._candidate = None
                self._blocked_shot_id = shot_id
                self.wait_for_idle = True
                self._set_state(self._last_stop_state,
                    self._last_stop_reason, shot_id, self._current_output_cg)
            else:
                self._inhibit(shot_id,
                              "UART run changed before this shot could stop.")
                self.wait_for_idle = True
                self._set_state("waiting_for_idle",
                    "UART run changed; waiting for a fresh idle observation.",
                    shot_id, self._current_output_cg)
        else:
            self._blocked_shot_id = None
            self.wait_for_idle = True
            self._set_state("waiting_for_idle",
                "UART run changed; waiting for a fresh idle observation.")
        return True

    def _read_stop_inputs(self):
        """Read ScaleService first, then one coherent native observation."""
        self._freshness_deadline_ms = None
        scale_status = None
        provider = self.scale_status_provider
        if callable(provider):
            try:
                scale_status = provider()
            except Exception:
                pass
        try:
            projection = self.transport.stop_input_snapshot()
        except Exception:
            projection = None
        if not isinstance(projection, dict):
            self._button_value = None
            self._button_rx_us = None
            self._button_rise_rx_us = None
            return None, None, None, None
        read_us = projection.get("read_us")
        if _integer(read_us) and read_us > 0:
            now_ms = _ticks_ms()
            for name in ("last_gicar_rx_us", "last_lcc_rx_us",
                         "brew_button_rx_us"):
                self._schedule_sample_expiry(
                    now_ms, read_us, projection.get(name))
        self._observe_uart_run(projection)
        if projection.get("ready") is not True:
            self._button_value = None
            self._button_rx_us = None
            self._button_rise_rx_us = None
            return None, None, projection, None

        admission_us = projection.get("admission_us")
        run_generation = projection.get("run_generation")
        lifecycle_epoch = projection.get("lifecycle_epoch")
        publication_generation = projection.get("publication_generation")
        gap_generation = projection.get("telemetry_gap_generation")
        last_gicar_us = projection.get("last_gicar_rx_us")
        last_lcc_us = projection.get("last_lcc_rx_us")
        button_us = projection.get("brew_button_rx_us")
        timer_state = projection.get("timer_state")
        button = _flag(projection.get("brew_button"))
        if not all(_integer(value) and value > 0 for value in (
                read_us, admission_us, run_generation, lifecycle_epoch,
                publication_generation, last_gicar_us, last_lcc_us,
                button_us)) or not _integer(gap_generation) or \
                gap_generation < 0 or read_us < admission_us or \
                any(value > read_us for value in (
                    last_gicar_us, last_lcc_us, button_us)) or \
                any(read_us - value > AUTO_STOP_SAMPLE_AGE_MS * 1000
                    for value in (last_gicar_us, last_lcc_us, button_us)) or \
                timer_state not in (1, 2, 3, 4, 5, 6) or button is None or \
                projection.get("gicar_known") is not True or \
                projection.get("lcc_known") is not True or \
                projection.get("timer_known") is not True:
            return None, None, projection, None

        self._button_value = button
        self._button_rx_us = button_us
        rise_us = projection.get("brew_rise_rx_us")
        self._button_rise_rx_us = rise_us if _integer(rise_us) and rise_us > 0 \
            else None
        timer_names = {1: "warming", 2: "ready", 3: "shot", 4: "last-shot",
                       5: "cleaning", 6: "cooling"}
        machine = {"monotonic_us": read_us, "sample_age_ms": max(
            (read_us - last_gicar_us) // 1000,
            (read_us - last_lcc_us) // 1000,
            (read_us - button_us) // 1000),
            "timer_state": timer_names[timer_state]}
        phase_names = {0: "idle", 1: "machine", 2: "tail"}
        phase = projection.get("shot_phase")
        shot_id = projection.get("shot_id")
        start_us = projection.get("shot_start_us")
        quality = projection.get("shot_scale_quality_flags")
        eligible = _flag(projection.get("shot_scale_eligible"))
        has_delta = _flag(projection.get("shot_has_delta"))
        delta = projection.get("shot_delta_cg")
        if phase not in phase_names or not isinstance(shot_id, str) or \
                (phase != 0 and (not shot_id or not _integer(start_us) or
                                 start_us <= 0 or start_us > read_us)) or \
                not _integer(quality) or eligible is None or has_delta is None or \
                (has_delta and not _integer(delta)):
            return None, None, projection, None
        data = {"shot_live_phase": phase_names[phase],
                "shot_live_id": shot_id,
                "shot_live_start_monotonic_us": start_us,
                "shot_live_scale_quality_flags": quality,
                "shot_live_scale_eligible": eligible,
                "shot_live_has_last_weight_delta": has_delta,
                "shot_live_last_weight_delta_cg": delta if has_delta else None,
                "shot_live_reported_flow_cg_s":
                    projection.get("shot_reported_flow_cg_s")}
        if phase in (1, 2) or self._candidate is not None or \
                self._learning_pending_candidate is not None:
            self._schedule_sample_expiry(
                _ticks_ms(), read_us,
                scale_status.get("sample_received_us")
                if isinstance(scale_status, dict) else None)
            self._schedule_sample_expiry(
                _ticks_ms(), read_us,
                projection.get("scale_received_us"))
        scale = self._scale_state(read_us, scale_status, projection)
        return machine, data, projection, scale

    def _schedule_sample_expiry(self, now_ms, now_us, received_us):
        if not _integer(received_us) or received_us <= 0 or received_us > now_us:
            return
        age_us = now_us - received_us
        remaining_us = AUTO_STOP_SAMPLE_AGE_MS * 1000 - age_us + 1
        if remaining_us <= 0:
            return
        delay_ms = max(1, (remaining_us + 999) // 1000)
        deadline_ms = _ticks_add(now_ms, delay_ms)
        current = self._freshness_deadline_ms
        if current is None or _ticks_diff(deadline_ms, current) < 0:
            self._freshness_deadline_ms = deadline_ms

    def _scale_state(self, now_us, scale, projection):
        if not isinstance(scale, dict) or scale.get("connected") is not True or \
                scale.get("sample_valid") is not True or \
                scale.get("sample_fresh") is not True:
            return None
        selected = scale.get("selected_device")
        age_ms = scale.get("sample_age_ms")
        received_us = scale.get("sample_received_us")
        sequence = scale.get("sample_sequence")
        generation = scale.get("sample_generation")
        connection_generation = scale.get("connection_generation")
        identity = self._normalized_address(
            selected.get("address") if isinstance(selected, dict) else None)
        if not isinstance(selected, dict) or identity is None or \
                not _integer(selected.get("address_type")) or \
                not _integer(age_ms) or not 0 <= age_ms <= AUTO_STOP_SAMPLE_AGE_MS or \
                not _integer(received_us) or received_us <= 0 or \
                not _integer(sequence) or sequence <= 0 or \
                not _integer(generation) or generation <= 0 or \
                not _integer(connection_generation) or connection_generation <= 0:
            return None
        if received_us > now_us:
            return None
        if now_us - received_us > AUTO_STOP_SAMPLE_AGE_MS * 1000:
            return None
        native_received_us = projection.get("scale_received_us")
        native_generation = projection.get("scale_generation")
        native_sequence = projection.get("scale_sequence")
        native_identity = self._native_address(
            projection.get("scale_address"))
        native_sample_valid = _flag(projection.get("scale_sample_valid")) is True and \
            native_identity is not None and \
            projection.get("scale_address_type") == selected["address_type"] and \
            native_generation == generation and _integer(native_generation) and \
            native_generation > 0 and _integer(native_sequence) and \
            native_sequence > 0 and _integer(native_received_us) and \
            native_received_us > 0 and native_received_us <= now_us and \
            now_us - native_received_us <= AUTO_STOP_SAMPLE_AGE_MS * 1000 and \
            native_identity == identity
        return {"identity": (identity, selected["address_type"]),
                "sample_sequence": sequence, "sample_generation": generation,
                "connection_generation": connection_generation,
                "sample_received_us": received_us,
                "sample_age_ms": age_ms,
                "native_sample_valid": native_sample_valid,
                "native_sample_sequence": native_sequence if native_sample_valid else None,
                "native_sample_received_us": native_received_us if native_sample_valid else None}

    @staticmethod
    def _shot_values(data):
        phase = data.get("shot_live_phase")
        shot_id = data.get("shot_live_id")
        start_us = data.get("shot_live_start_monotonic_us")
        quality = data.get("shot_live_scale_quality_flags")
        eligible = _flag(data.get("shot_live_scale_eligible"))
        has_delta = _flag(data.get("shot_live_has_last_weight_delta"))
        delta = data.get("shot_live_last_weight_delta_cg")
        if not isinstance(shot_id, str) or not shot_id or \
                not _integer(start_us) or start_us <= 0 or \
                not _integer(quality) or eligible is None or has_delta is None:
            return None
        if has_delta and (not _integer(delta)):
            return None
        return {"phase": phase, "shot_id": shot_id, "start_us": start_us,
                "quality_flags": quality, "eligible": eligible,
                "has_delta": has_delta,
                "delta_cg": delta if has_delta else None,
                "reported_flow_cg_s":
                    data.get("shot_live_reported_flow_cg_s")}

    def _same_scale(self, candidate, scale):
        return scale is not None and \
            candidate["scale_identity"] == scale["identity"] and \
            candidate["sample_generation"] == scale["sample_generation"] and \
            candidate["connection_generation"] == scale["connection_generation"]


    def _unavailable_input_reason(self, projection):
        candidate = self._candidate
        if not isinstance(projection, dict) or candidate is None:
            return "Coherent native stop input is unavailable."
        if projection.get("run_generation") != candidate["run_generation"] or \
                projection.get("lifecycle_epoch") != candidate["lifecycle_epoch"]:
            return "UART run changed before fresh machine inputs were available."
        if projection.get("telemetry_gap_generation") != \
                candidate["telemetry_gap_generation"]:
            return "Machine input gap; native telemetry gap generation changed."
        return "Coherent native stop input is not ready or is stale."



    @staticmethod
    def _learning_profile_key(recipe_identity_hash, recipe_revision,
                              target_cg, runout_cg, delay_ms, scale):
        identity = scale.get("identity") if isinstance(scale, dict) else None
        if not _integer(recipe_identity_hash) or recipe_identity_hash <= 0 or \
                isinstance(recipe_revision, bool) or \
                not _integer(recipe_revision) or recipe_revision <= 0 or \
                not isinstance(identity, tuple) or \
                len(identity) != 2 or not isinstance(identity[0], str) or \
                len(identity[0]) != 12 or not _integer(identity[1]):
            return None
        key = "v1|%016x|%d|%d|%d|%d|%s|%d" % (
            recipe_identity_hash, recipe_revision, target_cg, runout_cg,
            delay_ms, identity[0], identity[1])
        return key if len(key) < 192 else None

    def _load_learning_correction(self, candidate, scale):
        profile_key = self._learning_profile_key(
            candidate.get("recipe_identity_hash"),
            candidate.get("recipe_revision"), candidate["target_cg"],
            candidate["runout_cg"], candidate["delay_ms"], scale)
        candidate["learning_profile_key"] = profile_key
        if profile_key is None:
            self._learning_last_error = "profile_identity_unavailable"
            return
        self._learning_last_profile_key = profile_key
        getter = getattr(self.transport, "stop_learning_status", None)
        if not callable(getter):
            self._learning_last_error = "storage_api_unavailable"
            return
        try:
            status = getter()
        except Exception as exc:
            self._learning_last_error = type(exc).__name__
            return
        if not isinstance(status, dict) or status.get("loaded") is not True:
            self._learning_last_error = (status.get("error")
                if isinstance(status, dict) else "storage_status_unavailable")
            return
        self._learning_last_error = status.get("error")
        if self._reconcile_learning_reset(profile_key, status):
            candidate["learned_correction_cg"] = 0
            self._current_learning_correction_cg = 0
            return
        if status.get("available") is True and \
                status.get("profile_key") == profile_key:
            correction = status.get("correction_cg")
            if _integer(correction) and -300 <= correction <= 300:
                candidate["learned_correction_cg"] = correction
                self._current_learning_correction_cg = correction
            return
        candidate["learned_correction_cg"] = 0
        self._current_learning_correction_cg = 0
        if status.get("available") is True and not status.get("pending") and \
                self._learning_reset_profile_key != profile_key:
            self._queue_learning_reset(profile_key)

    def _candidate_for(self, shot, scale, projection):
        try:
            target_cg = target_centigrams(
                projection.get("target_output_g")
                if projection.get("target_valid") is True else None)
        except Exception:
            target_cg = None
        if target_cg is None:
            self._inhibit(shot["shot_id"],
                          "Immutable shot output target is unavailable.")
            return
        self._current_target_cg = target_cg
        self._candidate = {
            "shot_id": shot["shot_id"],
            "shot_start_us": shot["start_us"],
            "runtime_id": self.transport.runtime_id,
            "run_generation": projection["run_generation"],
            "lifecycle_epoch": projection["lifecycle_epoch"],
            "telemetry_gap_generation":
                projection["telemetry_gap_generation"],
            "target_cg": target_cg,
            "profile_yield": projection.get("profile_yield_requested") is True,
            "scale_identity": scale["identity"],
            "sample_generation": scale["sample_generation"],
            "connection_generation": scale["connection_generation"],
            "scale_generation": projection.get("scale_generation"),
            "scale_address_type": projection.get("scale_address_type"),
            "scale_address": projection.get("scale_address"),
            "recipe_identity_hash":
                projection.get("shot_recipe_identity_hash"),
            "recipe_revision": projection.get("shot_recipe_revision"),
            "runout_cg": self.runout_cg,
            "delay_ms": self.delay_ms,
            "policy_revision": self.revision,
            "learning_reset_epoch": self._learning_reset_epoch,
            "learned_correction_cg": 0,
            "learning_profile_key": None,
            "attempted": False,
        }
        self._load_learning_correction(self._candidate, scale)
        # Admit this shot's frozen settings once. Subsequent weight samples,
        # prediction and stop execution belong to the native brew cycle.
        result = self.transport.brew_output_stop(
            True, shot["shot_id"], projection["run_generation"],
            projection["lifecycle_epoch"], self.runout_cg, self.delay_ms,
            self._candidate["learned_correction_cg"],
            scale["sample_generation"], scale["connection_generation"],
            target_cg, 5000)
        if result.get("command_result") != 0:
            self._candidate = None
            self._set_state("armed", "Waiting to apply stop settings.", shot["shot_id"])
            return
        self._current_learning_correction_cg = \
            self._candidate["learned_correction_cg"]
        self._current_learning_shot_id = shot["shot_id"]
        self._blocked_shot_id = None
        self._current_predicted_mcg = None
        self._current_correction_mcg = None
        self._stop_decision = None
        self._stop_decision_key = None
        self._set_state("monitoring", "Watching baseline-relative output.",
                        shot["shot_id"], shot["delta_cg"])

    def _record_stop_decision(self, now_us, candidate, shot, projection,
                              predicted_mcg, correction_mcg):
        flow_cg_s = shot.get("reported_flow_cg_s")
        self._stop_decision = {
            "monotonic_us": now_us,
            "shot_id": shot["shot_id"],
            "target_g": candidate["target_cg"] / 100.0,
            "runout_g": candidate["runout_cg"] / 100.0,
            "delay_ms": candidate["delay_ms"],
            "learned_correction_g":
                candidate.get("learned_correction_cg", 0) / 100.0,
            "output_g": shot["delta_cg"] / 100.0,
            "predicted_yield_g": None if predicted_mcg is None else
                predicted_mcg / 100000.0,
            "correction_g": None if correction_mcg is None else
                correction_mcg / 100000.0,
            "flow_g_s": flow_cg_s / 100.0 if _integer(flow_cg_s) else None,
            "scale_generation": projection.get("scale_generation"),
            "scale_sequence": projection.get("scale_sequence"),
            "scale_received_us": projection.get("scale_received_us"),
        }
        self._stop_decision_key = (
            now_us, shot["shot_id"], candidate["target_cg"],
            candidate["runout_cg"], candidate["delay_ms"], shot["delta_cg"],
            predicted_mcg, correction_mcg,
            flow_cg_s if _integer(flow_cg_s) else None,
            projection.get("scale_generation"),
            projection.get("scale_sequence"),
            projection.get("scale_received_us"))





    def step(self):
        now_ms = _ticks_ms()
        if not callable(self.scale_status_provider):
            self._step_deferred = False
            self._freshness_deadline_ms = None
            return
        if self._last_tick_ms is not None and \
                _ticks_diff(now_ms, self._last_tick_ms) < AUTO_STOP_TICK_MS:
            self._step_deferred = True
            return
        self._last_tick_ms = now_ms
        self._step_deferred = False
        try:
            self._evaluate()
        except Exception:
            candidate = self._candidate
            if candidate is not None and candidate.get("attempted"):
                self._set_state(self._last_stop_state,
                    "Stop outcome cannot be confirmed from current telemetry.",
                    candidate["shot_id"], self._current_output_cg)
            elif candidate is not None:
                self._inhibit(candidate["shot_id"],
                              "Policy state or telemetry became unavailable.")
            else:
                self.wait_for_idle = True
                self._set_state("waiting_for_fresh_machine",
                                "Policy state or telemetry is unavailable.")

    def next_deadline_ms(self):
        if not callable(self.scale_status_provider):
            return None
        now_ms = _ticks_ms()
        deadlines = []
        if self._step_deferred and self._last_tick_ms is not None:
            deadline = _ticks_add(self._last_tick_ms, AUTO_STOP_TICK_MS)
            if _ticks_diff(deadline, now_ms) < 0:
                return now_ms
            deadlines.append(deadline)
        if self._freshness_deadline_ms is not None:
            if _ticks_diff(self._freshness_deadline_ms, now_ms) < 0:
                if not self._step_deferred:
                    return now_ms
            else:
                deadlines.append(self._freshness_deadline_ms)
        if not deadlines:
            return None
        next_deadline = None
        for deadline in deadlines:
            if _ticks_diff(deadline, now_ms) < 0:
                continue
            if next_deadline is None or \
                    _ticks_diff(deadline, next_deadline) < 0:
                next_deadline = deadline
        return next_deadline

    def _reject_learning(self, shot_id, reason):
        self._learning_last_rejected_shot_id = shot_id
        self._learning_last_rejected_reason = reason
        pending = self._learning_pending_candidate
        if pending is None or pending.get("shot_id") == shot_id:
            self._learning_pending_candidate = None

    def _capture_learning_candidate(self, candidate):
        if candidate is None or candidate.get("learning_profile_key") is None:
            return
        if self._stop_decision is None or \
                self._stop_decision.get("shot_id") != candidate["shot_id"]:
            self._reject_learning(candidate.get("shot_id"),
                                  "auto_stop_provenance_missing")
            return
        shot_id = candidate.get("shot_id")
        pending = dict(candidate)
        pending["stop_decision"] = dict(self._stop_decision)
        pending["stop_state"] = self._last_stop_state
        previous = self._learning_pending_candidate
        if previous is not None and previous.get("shot_id") != pending["shot_id"]:
            self._reject_learning(previous.get("shot_id"),
                                  "previous_tail_not_settled_before_new_stop")
        self._learning_pending_candidate = pending

    def _process_learning_completion(self, projection, scale, inputs_fresh,
                                     force=False):
        if not isinstance(projection, dict):
            return
        sequence = projection.get("shot_completed_sequence")
        if not _integer(sequence) or sequence <= 0 or \
                (sequence == self._learning_last_completed_sequence and
                 not force):
            return
        getter = getattr(self.transport,
                         "stop_learning_completion", None)
        if not callable(getter):
            if force:
                return
            self._learning_last_completed_sequence = sequence
            if self._learning_pending_candidate is not None:
                self._reject_learning(
                    self._learning_pending_candidate["shot_id"],
                    "completion_summary_unavailable")
            return
        try:
            completed = getter(sequence)
        except Exception as exc:
            if force:
                return
            self._learning_last_completed_sequence = sequence
            self._learning_last_error = type(exc).__name__
            if self._learning_pending_candidate is not None:
                self._reject_learning(
                    self._learning_pending_candidate["shot_id"],
                    "completion_summary_unavailable")
            return
        if not isinstance(completed, dict) or \
                completed.get("sequence") != sequence:
            if force:
                return
            self._learning_last_completed_sequence = sequence
            if self._learning_pending_candidate is not None:
                self._reject_learning(
                    self._learning_pending_candidate["shot_id"],
                    "completion_summary_unavailable")
            return
        pending = self._learning_pending_candidate
        if pending is None:
            self._learning_last_completed_sequence = sequence
            return
        shot_id = pending.get("shot_id")
        if completed.get("shot_id") != shot_id:
            if force:
                return
            self._learning_last_completed_sequence = sequence
            self._reject_learning(shot_id, "completed_shot_identity_mismatch")
            return
        self._learning_last_completed_sequence = sequence
        self._learning_pending_candidate = None
        if pending.get("learning_reset_epoch") != \
                self._learning_reset_epoch:
            self._reject_learning(shot_id, "learning_reset_during_shot")
            return
        if not inputs_fresh:
            self._reject_learning(shot_id, "stop_input_stale_or_unavailable")
            return
        if pending.get("stop_state") != "observed_stopped" or \
                pending.get("attempted") is not True:
            self._reject_learning(shot_id, "automatic_stop_not_observed")
            return
        decision = pending.get("stop_decision")
        if not isinstance(decision, dict) or decision.get("shot_id") != shot_id:
            self._reject_learning(shot_id, "auto_stop_provenance_mismatch")
            return
        if pending.get("policy_revision") != self.revision or \
                pending.get("runout_cg") != self.runout_cg or \
                pending.get("delay_ms") != self.delay_ms:
            self._reject_learning(shot_id, "stop_baseline_changed")
            return
        if pending.get("run_generation") != projection.get("run_generation") or \
                pending.get("lifecycle_epoch") != projection.get("lifecycle_epoch") or \
                pending.get("telemetry_gap_generation") != \
                projection.get("telemetry_gap_generation"):
            self._reject_learning(shot_id, "runtime_or_telemetry_epoch_changed")
            return
        if completed.get("terminal_status") != 2 or \
                completed.get("scale_tail_reason") != 3 or \
                completed.get("has_final_yield") is not True:
            self._reject_learning(shot_id, "native_tail_not_stable_complete")
            return
        if completed.get("quality_flags") != 0 or \
                completed.get("scale_quality_flags") != 0:
            self._reject_learning(shot_id, "shot_or_scale_quality_flags")
            return
        if completed.get("recipe_identity_hash") != \
                pending.get("recipe_identity_hash") or \
                completed.get("recipe_revision") != \
                pending.get("recipe_revision"):
            self._reject_learning(shot_id, "recipe_identity_changed")
            return
        if completed.get("scale_generation") != \
                pending.get("scale_generation") or \
                completed.get("scale_address_type") != \
                pending.get("scale_address_type") or \
                completed.get("scale_address") != pending.get("scale_address"):
            self._reject_learning(shot_id, "scale_identity_or_epoch_changed")
            return
        if not self._same_scale(pending, scale):
            self._reject_learning(shot_id, "scale_connection_changed")
            return
        final_yield_cg = completed.get("final_yield_cg")
        target_cg = decision.get("target_g")
        try:
            target_cg = target_centigrams(target_cg)
        except Exception:
            target_cg = None
        if not _integer(final_yield_cg) or final_yield_cg < 0 or \
                target_cg is None:
            self._reject_learning(shot_id, "stable_yield_or_target_unavailable")
            return
        profile_key = pending.get("learning_profile_key")
        if not isinstance(profile_key, str) or not profile_key:
            self._reject_learning(shot_id, "learning_profile_unavailable")
            return
        if shot_id == self._learning_last_submitted_shot_id:
            self._reject_learning(shot_id, "shot_already_submitted")
            return
        status = self._read_learning_storage()
        if status is None or status.get("loaded") is not True:
            self._reject_learning(shot_id, "learning_storage_unavailable")
            return
        if self._reconcile_learning_reset(profile_key, status):
            self._reject_learning(shot_id, "learning_reset_unresolved")
            return
        if status.get("pending") is True:
            self._reject_learning(shot_id, "previous_learning_write_pending")
            return
        submit = getattr(self.transport,
                         "stop_learning_update", None)
        if not callable(submit):
            self._learning_last_error = "storage_api_unavailable"
            self._reject_learning(shot_id, "learning_storage_unavailable")
            return
        try:
            submit(profile_key, shot_id, target_cg, final_yield_cg)
        except Exception as exc:
            self._learning_last_error = type(exc).__name__
            self._reject_learning(shot_id, "learning_write_enqueue_failed")
            return
        self._learning_last_submitted_shot_id = shot_id
        self._learning_last_error = None
        self._learning_last_rejected_shot_id = None
        self._learning_last_rejected_reason = None

    def _observe_native(self):
        """Project native decision evidence into the existing view and learner."""
        candidate = self._candidate
        if candidate is None:
            return
        try:
            status = self.transport.brew_status()
        except Exception:
            # The native owner can stop independently of this observer. A
            # missing receipt must not admit a second stop for the same shot.
            candidate["status_missing"] = True
            self._set_state("monitoring", "Waiting for native stop status.",
                            candidate["shot_id"], self._current_output_cg)
            return
        if status.get("output_stop_shot_id") != candidate["shot_id"]:
            return
        candidate["status_missing"] = False
        state = status.get("output_stop_state")
        if state == 4:
            self._inhibit(candidate["shot_id"],
                          "Native stop input or shot authority changed.")
            return
        output_cg = status.get("output_stop_output_cg")
        predicted_mcg = status.get("output_stop_predicted_mcg")
        self._current_output_cg = output_cg
        self._current_predicted_mcg = predicted_mcg
        self._current_correction_mcg = None if predicted_mcg is None else \
            predicted_mcg - output_cg * 1000
        if state in (2, 3) and not candidate.get("attempted"):
            candidate["attempted"] = True
            self._blocked_shot_id = candidate["shot_id"]
            self._last_stop_shot_id = candidate["shot_id"]
            self._last_stop_state = "requested" if state == 2 else "failed"
            self._last_stop_reason = None if state == 2 else \
                "Native stop was not accepted."
            shot = {"shot_id": candidate["shot_id"], "delta_cg": output_cg,
                    "reported_flow_cg_s": status.get("output_stop_flow_cg_s")}
            projection = {
                "scale_generation": status.get("output_stop_scale_generation"),
                "scale_sequence": status.get("output_stop_scale_sequence"),
                "scale_received_us": status.get("output_stop_scale_received_us")}
            self._record_stop_decision(status["output_stop_decision_us"],
                candidate, shot, projection, predicted_mcg,
                self._current_correction_mcg)
        self._set_state("unknown" if self._last_stop_state == "unknown" and
                        self._last_stop_shot_id == candidate["shot_id"] else
                        "native_stop_requested" if state == 2 else
                        "failed" if state == 3 else "monitoring",
                        self._last_stop_reason if state in (2, 3) else
                        "Monitoring measured output.",
                        candidate["shot_id"], output_cg)

    def _evaluate(self):
        self._observe_native()
        machine, data, projection, scale = self._read_stop_inputs()
        profile_yield = isinstance(projection, dict) and \
            projection.get("profile_yield_requested") is True
        if not self.enabled and not profile_yield and self._candidate is None:
            self._freshness_deadline_ms = None
            return
        now_us = machine.get("monotonic_us") if isinstance(machine, dict) else None
        machine_fresh = self._machine_fresh(machine)
        if isinstance(projection, dict) and projection.get("timer_state") == 5:
            cleaning_shot_id = projection.get("cleaning_shot_id")
            candidate = self._candidate
            if candidate is not None:
                self._blocked_shot_id = candidate["shot_id"]
                if candidate.get("attempted") and \
                        self._last_stop_state in ("attempted", "requested"):
                    self._last_stop_state = "unknown"
                    self._last_stop_shot_id = candidate["shot_id"]
                    self._last_stop_reason = \
                        "Cleaning began while a stop pulse may have been in flight."
                self._candidate = None
            if self._stop_decision is not None:
                self._stop_decision = None
                self._stop_decision_key = None
            pending = self._learning_pending_candidate
            if isinstance(cleaning_shot_id, str) and cleaning_shot_id and \
                    pending is not None and \
                    pending.get("shot_id") == cleaning_shot_id:
                self._learning_pending_candidate = None
                self._reject_learning(cleaning_shot_id, "cleaning_cycle")
            self._process_learning_completion(projection, scale,
                                              machine_fresh and data is not None)
            self.wait_for_idle = False
            self._scalar_wait_for_idle = False
            self._set_state("cleaning", "LCC is running its cleaning cycle.",
                            cleaning_shot_id if isinstance(cleaning_shot_id,
                                                           str) else None)
            return
        self._process_learning_completion(projection, scale,
                                          machine_fresh and data is not None)
        if not machine_fresh or data is None or \
                projection is None:
            active_id = self._candidate["shot_id"] if self._candidate else None
            if active_id is None and isinstance(projection, dict) and \
                    projection.get("shot_phase") in (1, 2):
                candidate_id = projection.get("shot_id")
                active_id = candidate_id if isinstance(candidate_id, str) and \
                    candidate_id else None
            self._set_state("waiting_for_fresh_machine",
                            self._unavailable_input_reason(projection), active_id)
            return

        phase = data.get("shot_live_phase")
        shot_id = data.get("shot_live_id")
        machine_shot = machine.get("timer_state") == "shot"
        live_shot = phase == "machine"
        idle = not machine_shot and phase == "idle"
        if idle:
            self._scalar_wait_for_idle = False
        # Enabling scalar auto-stop applies from the next shot. A declared
        # profile yield still uses the same native observation fences.
        if self.wait_for_idle or (self._scalar_wait_for_idle and not profile_yield):
            if idle:
                self.wait_for_idle = False
                self._blocked_shot_id = None
                self._set_state("armed", "Armed for the next observed shot.")
            else:
                self._set_state("waiting_for_idle",
                                "Applies after the current shot and drip tail end.")
            return

        if machine_shot != live_shot:
            self._set_state("waiting_for_fresh_machine",
                            "Waiting for the shot identity.", shot_id)
            return

        if not machine_shot or not live_shot:
            candidate = self._candidate
            if phase not in ("idle", "tail"):
                self.wait_for_idle = True
                self._set_state("waiting_for_idle",
                                "Waiting for a fresh idle machine state.", shot_id)
                return
            if candidate is not None and candidate.get("attempted") and \
                    phase in ("tail", "idle") and not machine_shot:
                if self._last_stop_state == "requested":
                    self._last_stop_state = "observed_stopped"
                    self._last_stop_reason = "Machine reports the shot has ended."
                self._set_state(self._last_stop_state,
                    self._last_stop_reason or "Machine reports the shot has ended.",
                    candidate["shot_id"], self._current_output_cg)
                if self._last_stop_state == "observed_stopped":
                    self._capture_learning_candidate(candidate)
                    self._process_learning_completion(
                        projection, scale, machine_fresh and data is not None,
                        force=True)
                self._candidate = None
            elif candidate is not None:
                self._candidate = None
                self._blocked_shot_id = candidate["shot_id"]
                self._set_state("armed", "Waiting for the next shot.")
            elif phase == "tail":
                self._set_state("waiting_for_idle",
                                "Waiting for the drip tail to end.", shot_id)
            else:
                self._set_state("armed", "Armed for the next observed shot.")
            if phase == "idle":
                self._blocked_shot_id = None
            return

        shot = self._shot_values(data)
        if shot is None or shot["shot_id"] != shot_id or \
                shot["start_us"] > now_us:
            self._set_state("waiting_for_fresh_machine",
                            "Waiting for the shot identity.", shot_id)
            return
        if self._blocked_shot_id == shot["shot_id"]:
            return
        if self._candidate is None:
            if not self._button_fresh(now_us):
                self._set_state("armed", "Waiting for a fresh brew button.", shot_id)
                return
            if scale is None:
                self._set_state("armed", "Waiting for the selected scale.", shot_id)
                return
            if shot["has_delta"] and not scale.get("native_sample_valid"):
                self._set_state("armed", "Waiting for the current scale sample.", shot_id)
                return
            self._candidate_for(shot, scale, projection)
            if self._candidate is not None:
                self._observe_native()


def draw_display_status(commands, snapshot, x, y, background,
                        muted_color, active_color, warning_color):
    """Append one compact CoreS3 line without importing the composition."""
    if not isinstance(snapshot, dict):
        text = "Stop unavailable"
        color = muted_color
    elif snapshot.get("available") is not True:
        text, color = "Stop unavailable", muted_color
    else:
        target = snapshot.get("target_g")
        target_text = "--" if isinstance(target, bool) or not isinstance(
            target, (int, float)) or not _finite_display_number(
                target, 0.0, float("inf")) else "%gg" % target
        state = snapshot.get("state")
        last_stop = snapshot.get("last_stop", {})
        last_state = last_stop.get("state") if isinstance(last_stop, dict) else None
        if state == "pulse_requested" or last_state == "requested":
            text, color = "Stop pulse requested", warning_color
        elif state == "observed_stopped" or last_state == "observed_stopped":
            text, color = "Shot end observed", warning_color
        elif state in ("failed", "unknown") or last_state in ("failed", "unknown"):
            text, color = "Stop outcome " + (state if state in
                ("failed", "unknown") else last_state), warning_color
        elif snapshot.get("enabled") is not True:
            text, color = "Stop " + target_text + " off", muted_color
        elif state == "waiting_for_idle":
            text, color = "Stop " + target_text + " next shot", active_color
        elif state in ("waiting_for_coherent_scale_time",
                       "waiting_for_fresh_machine",
                       "waiting_for_eligible_scale",
                       "waiting_for_weight_delta"):
            text, color = "Stop " + target_text + " waiting", active_color
        elif state == "monitoring":
            output = snapshot.get("output_g")
            if isinstance(output, (int, float)) and \
                    not isinstance(output, bool) and \
                    _finite_display_number(output, 0.0, 999.9):
                text = "Stop " + target_text + " %.1fg" % float(output)
            else:
                text = "Stop " + target_text + " live"
            color = active_color
        elif state == "inhibited":
            text, color = "Stop " + target_text + " inhibited", warning_color
        else:
            text, color = "Stop " + target_text + " armed", active_color
    text = _bounded_display_text(text)
    commands.extend([["setTextColor", color, background],
                     ["drawString", text, x, y],
                     ["setTextColor", muted_color, background]])
