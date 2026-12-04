"""Nonblocking CoreS3 touch routing and settings-page edits."""

try:
    import time
except ImportError:
    time = None

try:
    from . import brew_temperature as config_module
except ImportError:
    import brew_temperature as config_module

try:
    from . import display_dimensions as _display_dimensions
except ImportError:
    try:
        from firmware import display_dimensions as _display_dimensions
    except ImportError:
        import display_dimensions as _display_dimensions


SETTING_PAGES = (
    ("target_temperature_c", "kp", "ki"),
    ("kd", "b_f", "e_c"),
    ("f01", "f02_s", "flow_ml_s"),
    ("steam_target_c", "steam_kp", "steam_ki"),
    ("steam_kd",),
    ("preheat_kp", "preheat_ki", "preheat_kd"),
)

SETTING_LABELS = {
    "target_temperature_c": "Brew ref C",
    "kp": "Kp",
    "ki": "Ki",
    "kd": "Kd",
    "b_f": "B ref F",
    "e_c": "E offset C",
    "f01": "F01 ref",
    "f02_s": "F02 ref s",
    "flow_ml_s": "Flow est ml/s",
    "steam_target_c": "Steam raw C",
    "steam_kp": "Steam Kp",
    "steam_ki": "Steam Ki",
    "steam_kd": "Steam Kd",
    "preheat_kp": "Preheat Kp",
    "preheat_ki": "Preheat Ki",
    "preheat_kd": "Preheat Kd",
}

SETTING_UNITS = {
    "target_temperature_c": "C",
    "kp": "",
    "ki": "/Cs",
    "kd": "s/C",
    "b_f": "F ref",
    "e_c": "C",
    "f01": "ref",
    "f02_s": "s ref",
    "flow_ml_s": "ml/s est",
    "steam_target_c": "C · no E",
    "steam_kp": "",
    "steam_ki": "/Cs",
    "steam_kd": "s/C",
    "preheat_kp": "",
    "preheat_ki": "/Cs",
    "preheat_kd": "s/C",
}

SETTING_STEPS = {
    "target_temperature_c": 0.1,
    "kp": 0.01,
    "ki": 0.01,
    "kd": 0.5,
    "b_f": 1,
    "e_c": 0.5,
    "f01": 1,
    "f02_s": 1,
    "flow_ml_s": 0.1,
    "steam_target_c": 0.1,
    "steam_kp": 0.01,
    "steam_ki": 0.01,
    "steam_kd": 0.5,
    "preheat_kp": 0.001,
    "preheat_ki": 0.000005,
    "preheat_kd": 0.5,
}

SWIPE_START_Y = _display_dimensions.HEIGHT - 54
SWIPE_MIN_X = 60
SWIPE_MAX_Y = 42
SWIPE_MIN_Y = 36
STRIP_SWIPE_MIN = 28
TAP_MAX_TRAVEL = 20
BOTTOM_BAR_Y = _display_dimensions.HEIGHT - 54
SAVE_DEBOUNCE_MS = 300
SETTING_ROW_BASELINE = 118
SETTING_ROW_STEP = 46
SETTING_ROW_CENTER_OFFSET = 22
SETTING_MINUS_X = 174
SETTING_PLUS_X = 214
SETTING_CONTROL_HIT_RADIUS = 15


def _ticks_diff(later, earlier):
    if time is not None and hasattr(time, "ticks_diff"):
        return time.ticks_diff(later, earlier)
    return later - earlier


def _ticks_ms():
    if time is not None and hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    if time is not None and hasattr(time, "monotonic"):
        return int(time.monotonic() * 1000)
    return 0


def _error_display(exc):
    code = getattr(exc, "code", None)
    if code == "raw_target_out_of_range":
        return "Target + E exceeds 150 C"
    return getattr(exc, "message", None) or code or type(exc).__name__


class BrewTemperatureUI:
    """Consume bounded raw touch samples without blocking the policy loop."""

    def __init__(self, service, transport, runtime_id, clock_ms=None,
                 wake=None, task_view=None):
        self.service = service
        self.transport = transport
        self.runtime_id = runtime_id
        self._clock_ms = clock_ms or _ticks_ms
        self._wake = wake
        self._task_view = task_view
        self._cursor = 0
        self._started = False
        self._touch_available = False
        self._touch_backlog_pending = False
        self._page = "monitor"
        self._page_index = 0
        self._gesture = None
        self._last_input_error = None
        self._draft = dict(config_module.DEFAULT_SETTINGS)
        self._draft_revision = 0
        self._dirty = {}
        self._save_due_ms = None
        self._save_retry_blocking_job_id = None
        self._config_job_id = None
        self._save_state = "idle"
        self._save_error = None
        self._toggle_after_save = None
        self._steam_toggle_after_save = None
        self._preheat_toggle_after_save = None
        self._request_sequence = 0
        self._last_action = None
        self._geometry_rotation = None
        self._geometry_generation = None

    def start(self):
        try:
            status = self.transport.data_status()
            self._touch_available = bool(status.get("touch_input_available"))
            batch = self.transport.touch_events(0, 1)
            self._install_touch_geometry(batch)
            self._cursor = batch.get("newest_sequence", 0)
            self._started = True
        except Exception as exc:
            self._touch_available = False
            self._last_input_error = type(exc).__name__
        self._refresh_draft(force=True)
        return self.status()

    def _refresh_draft(self, force=False):
        if self._dirty and not force:
            return
        try:
            current = self.service.settings_snapshot()
        except Exception:
            return
        settings = current.get("settings")
        if isinstance(settings, dict):
            self._draft = dict(settings)
            self._draft_revision = current.get("revision", 0)

    def _request_id(self):
        self._request_sequence += 1
        return "%s-touch-%d" % (self.runtime_id, self._request_sequence)

    def _open_settings(self):
        self._page = "settings"
        self._page_index = 0
        self._refresh_draft(force=not self._dirty and
                             self._config_job_id is None)
        self._wake_display()

    def _return_to_monitor(self):
        self._page = "monitor"
        self._wake_display()

    def _wake_display(self):
        if self._wake is not None:
            try:
                self._wake()
            except Exception:
                pass

    def _resume_save_after_explicit_action(self):
        if self._dirty and self._config_job_id is None and \
                self._save_due_ms is None:
            self._save_due_ms = self._clock_ms() + SAVE_DEBOUNCE_MS
            self._save_retry_blocking_job_id = None
            self._save_state = "edited"
            self._save_error = None

    def _install_touch_geometry(self, value):
        if not isinstance(value, dict):
            return False
        rotation = value.get("display_rotation")
        generation = value.get("display_geometry_generation")
        if isinstance(rotation, bool) or not isinstance(rotation, int) or \
                isinstance(generation, bool) or not isinstance(generation, int):
            return False
        changed = self._geometry_rotation != rotation or \
            self._geometry_generation != generation
        if changed:
            self._gesture = None
        _display_dimensions.configure_from_touch(value)
        self._geometry_rotation = rotation
        self._geometry_generation = generation
        return changed

    def _handle_touch(self, event):
        self._install_touch_geometry(event)
        count = event.get("touch_count", 1)
        center = event.get("center_button") is True
        if count > 1:
            self._gesture = None
            return
        pressed = event.get("pressed") is True
        was_released = event.get("was_released") is True
        x = event.get("x")
        y = event.get("y")
        if type(x) is not int or type(y) is not int:
            self._gesture = None
            return
        on_glass = 0 <= x < _display_dimensions.WIDTH and \
            0 <= y < _display_dimensions.HEIGHT
        if pressed and event.get("was_pressed") is True:
            self._gesture = {"x": x, "y": y, "on_glass": on_glass,
                             "moved": False, "center": False,
                             "at_us": event.get("at_us")}
        gesture = self._gesture
        if gesture is None:
            return
        if center and not gesture["on_glass"]:
            gesture["center"] = True
        dx = x - gesture["x"]
        dy = y - gesture["y"]
        if max(abs(dx), abs(dy)) >= TAP_MAX_TRAVEL:
            gesture["moved"] = True
        if not was_released:
            return

        self._gesture = None
        # A strip contact is only 40 pixels wide along the short axis.
        # Classify in display coordinates, even across the glass boundary.
        if self._task_view is not None and self._page != "settings":
            on_strip = not (gesture["on_glass"] and on_glass)
            min_x = STRIP_SWIPE_MIN if on_strip else SWIPE_MIN_X
            min_y = STRIP_SWIPE_MIN if on_strip else SWIPE_MIN_Y
            direction = None
            if abs(dx) >= min_x and abs(dx) > abs(dy):
                direction = "right" if dx > 0 else "left"
            elif abs(dy) >= min_y and abs(dy) > abs(dx):
                direction = "down" if dy > 0 else "up"
            if direction is not None:
                self._task_view.handle_touch({"gesture": direction})
                self._last_action = "swipe_" + direction
            elif not gesture["moved"] and gesture["center"] and not on_glass:
                start_us = gesture["at_us"]
                end_us = event.get("at_us")
                if type(start_us) is int and type(end_us) is int and end_us >= start_us:
                    if self._task_view.center_button(end_us - start_us):
                        self._last_action = "center_button"
            elif not gesture["moved"] and gesture["on_glass"] and on_glass:
                self._task_view.handle_touch({"x": x, "y": y})
            return

        if not (gesture["on_glass"] and on_glass):
            return
        if self._task_view is None and \
                gesture["y"] >= _display_dimensions.settings_layout()["bottom_bar_y"] and \
                abs(dx) >= SWIPE_MIN_X and abs(dy) <= SWIPE_MAX_Y:
            if self._page == "monitor" and dx > 0:
                self._open_settings()
                self._last_action = "swipe_settings"
            elif self._page == "settings" and dx < 0:
                self._return_to_monitor()
                self._last_action = "swipe_back"
        elif not gesture["moved"]:
            self._handle_tap(x, y)

    def _handle_tap(self, x, y):
        if self._page != "settings":
            return
        layout = _display_dimensions.settings_layout()
        if y >= layout["bottom_bar_y"]:
            if x < 80:
                if self._page_index == 0:
                    self._return_to_monitor()
                    self._last_action = "settings_back"
                else:
                    self._page_index -= 1
                    self._last_action = "settings_page_previous"
            elif x >= _display_dimensions.WIDTH * 2 // 3:
                self._page_index = min(len(SETTING_PAGES) - 1,
                                       self._page_index + 1)
                self._last_action = "settings_page_next"
            elif self._config_job_id is None:
                self._dirty = {}
                self._save_due_ms = None
                self._save_retry_blocking_job_id = None
                self._save_error = None
                self._refresh_draft(force=True)
                self._last_action = "settings_reloaded"
            self._wake_display()
            return
        if 32 <= y < 52 and 8 <= x < 240:
            if x < 84:
                self._toggle_enabled()
                self._last_action = "toggle"
            elif x < 160:
                self._toggle_steam_enabled()
                self._last_action = "steam_toggle"
            else:
                self._toggle_preheat_enabled()
                self._last_action = "preheat_toggle"
            return
        fields = SETTING_PAGES[self._page_index]
        for row, field in enumerate(fields):
            center_y = layout["row_baseline"] + \
                layout["row_center_offset"] + row * layout["row_step"]
            if abs(y - center_y) > layout["row_control_radius"]:
                continue
            if abs(x - layout["minus_x"]) <= layout["row_control_radius"]:
                self._adjust(field, -SETTING_STEPS[field])
                return
            if abs(x - layout["plus_x"]) <= layout["row_control_radius"]:
                self._adjust(field, SETTING_STEPS[field])
                return

    def _toggle_enabled(self):
        current = self.service.status()
        self._resume_save_after_explicit_action()
        enabled = current.get("enabled", False)
        desired = not enabled
        if enabled and not desired:
            # OFF is a runtime safety action. Preserve the numeric draft and
            # any pending save, but do not defer stopping heater ownership.
            self._toggle_after_save = None
            try:
                self._request_enabled(False, current)
                self._save_error = None
            except Exception as exc:
                self._save_error = _error_display(exc)
            self._wake_display()
            return
        if self._config_job_id is not None or self._dirty:
            self._toggle_after_save = desired
            if self._save_state == "idle":
                self._save_state = "saving"
            self._wake_display()
            return
        try:
            self._request_enabled(desired, current)
            self._save_error = None
        except Exception as exc:
            self._save_error = _error_display(exc)
        self._wake_display()

    def _request_enabled(self, enabled, current=None):
        if current is None:
            current = self.service.settings_snapshot()
        return self.service.request_update(
            current.get("settings", self._draft) if enabled else {},
            current.get("revision", self._draft_revision),
            self._request_id(), runtime_id=self.runtime_id,
            enable_after=enabled)

    def _toggle_steam_enabled(self):
        current = self.service.status()
        self._resume_save_after_explicit_action()
        enabled = current.get("steam_enabled", False)
        desired = not enabled
        if enabled and not desired:
            self._steam_toggle_after_save = None
            try:
                self._request_steam_enabled(False, current)
                self._save_error = None
            except Exception as exc:
                self._save_error = _error_display(exc)
            self._wake_display()
            return
        if self._config_job_id is not None or self._dirty:
            self._steam_toggle_after_save = desired
            if self._save_state == "idle":
                self._save_state = "saving"
            self._wake_display()
            return
        try:
            self._request_steam_enabled(desired, current)
            self._save_error = None
        except Exception as exc:
            self._save_error = _error_display(exc)
        self._wake_display()

    def _request_steam_enabled(self, enabled, current=None):
        if current is None:
            current = self.service.settings_snapshot()
        return self.service.request_update(
            current.get("settings", self._draft) if enabled else {},
            current.get("revision", self._draft_revision),
            self._request_id(), runtime_id=self.runtime_id,
            steam_enable_after=enabled)

    def _toggle_preheat_enabled(self):
        current = self.service.status()
        self._resume_save_after_explicit_action()
        enabled = current.get("preheat_enabled", False)
        desired = not enabled
        if enabled and not desired:
            self._preheat_toggle_after_save = None
            try:
                self._request_preheat_enabled(False, current)
                self._save_error = None
            except Exception as exc:
                self._save_error = _error_display(exc)
            self._wake_display()
            return
        if self._config_job_id is not None or self._dirty:
            self._preheat_toggle_after_save = desired
            if self._save_state == "idle":
                self._save_state = "saving"
            self._wake_display()
            return
        try:
            self._request_preheat_enabled(desired, current)
            self._save_error = None
        except Exception as exc:
            self._save_error = _error_display(exc)
        self._wake_display()

    def _request_preheat_enabled(self, enabled, current=None):
        if current is None:
            current = self.service.settings_snapshot()
        return self.service.request_update(
            current.get("settings", self._draft) if enabled else {},
            current.get("revision", self._draft_revision),
            self._request_id(), runtime_id=self.runtime_id,
            preheat_enable_after=enabled)

    def _adjust(self, field, delta):
        if self._config_job_id is not None:
            self._save_error = "settings_busy"
            return
        values = dict(self._draft)
        values[field] = values[field] + delta
        try:
            self._draft = config_module.validate_settings(values)
            self._dirty[field] = self._draft[field]
            self._save_due_ms = self._clock_ms() + SAVE_DEBOUNCE_MS
            self._save_retry_blocking_job_id = None
            self._save_state = "edited"
            self._save_error = None
            self._last_action = "setting_edited"
        except config_module.BrewTemperatureError as exc:
            self._save_error = exc.code

    def step(self, return_status=True):
        if not self._started:
            return self.status() if return_status else None
        more_touch = False
        try:
            if not self._touch_available:
                availability = self.transport.data_status()
                self._touch_available = bool(
                    availability.get("touch_input_available"))
            if self._touch_available:
                batch = self.transport.touch_events(self._cursor, 16)
                self._install_touch_geometry(batch)
                if batch.get("lost", 0):
                    self._gesture = None
                    self._last_input_error = "touch_events_lost"
                records = batch.get("records", ())
                for event in records:
                    sequence = event.get("sequence")
                    if isinstance(sequence, int) and not isinstance(sequence, bool):
                        if self._cursor and sequence > self._cursor + 1:
                            self._gesture = None
                            self._last_input_error = "touch_sequence_gap"
                        self._cursor = max(self._cursor, sequence)
                    self._handle_touch(event)
                if not batch.get("records") and not batch.get("lost"):
                    self._cursor = max(self._cursor,
                                       batch.get("newest_sequence", self._cursor))
                more_touch = len(records) == 16 and \
                    batch.get("newest_sequence", self._cursor) > self._cursor
        except Exception as exc:
            self._gesture = None
            self._touch_available = False
            self._last_input_error = type(exc).__name__

        if self._task_view is not None:
            try:
                self._task_view.step()
            except Exception:
                pass

        self._touch_backlog_pending = more_touch

        if self._config_job_id is not None:
            result = self.service.job(self._config_job_id)
            if result.get("state") not in ("queued", "running"):
                self._config_job_id = None
                self._save_retry_blocking_job_id = None
                if result.get("state") == "completed":
                    self._draft_revision = result.get("revision",
                                                      self._draft_revision)
                    self._dirty = {}
                    self._refresh_draft(force=True)
                    self._save_state = "saved"
                    self._save_error = result.get("target_mirror_error")
                    if self._toggle_after_save is not None:
                        try:
                            self._request_enabled(self._toggle_after_save)
                            self._toggle_after_save = None
                        except Exception as exc:
                            self._save_error = _error_display(exc)
                    if self._steam_toggle_after_save is not None:
                        try:
                            self._request_steam_enabled(
                                self._steam_toggle_after_save)
                            self._steam_toggle_after_save = None
                        except Exception as exc:
                            self._save_error = _error_display(exc)
                    if self._preheat_toggle_after_save is not None:
                        try:
                            self._request_preheat_enabled(
                                self._preheat_toggle_after_save)
                            self._preheat_toggle_after_save = None
                        except Exception as exc:
                            self._save_error = _error_display(exc)
                else:
                    self._save_state = "failed"
                    self._save_error = result.get("error", "settings_write_failed")
                    self._toggle_after_save = None
                    self._steam_toggle_after_save = None
                    self._preheat_toggle_after_save = None

        if self._dirty and self._config_job_id is None and \
                self._save_retry_blocking_job_id is not None:
            blocking_job = self.service.job(
                self._save_retry_blocking_job_id)
            if blocking_job.get("state") not in ("queued", "running"):
                self._save_retry_blocking_job_id = None
                current = self.service.settings_snapshot()
                if current.get("revision", 0) == self._draft_revision:
                    if self._save_due_ms is None:
                        self._save_due_ms = self._clock_ms()
                    self._save_error = None
                else:
                    self._save_error = "stale_revision"

        if self._dirty and self._config_job_id is None and \
                self._save_due_ms is not None and \
                _ticks_diff(self._clock_ms(), self._save_due_ms) >= 0:
            try:
                receipt = self.service.request_update(
                    dict(self._dirty), self._draft_revision, self._request_id(),
                    runtime_id=self.runtime_id)
                self._config_job_id = receipt.get("config_job_id")
                self._save_state = "saving" if self._config_job_id is not None else \
                    receipt.get("state", "saved")
                self._save_due_ms = None
                if self._config_job_id is None:
                    self._draft_revision = receipt.get("revision", self._draft_revision)
                    self._dirty = {}
                    self._refresh_draft(force=True)
                    if self._toggle_after_save is not None:
                        try:
                            self._request_enabled(self._toggle_after_save)
                            self._toggle_after_save = None
                        except Exception as exc:
                            self._save_error = _error_display(exc)
                    if self._steam_toggle_after_save is not None:
                        try:
                            self._request_steam_enabled(
                                self._steam_toggle_after_save)
                            self._steam_toggle_after_save = None
                        except Exception as exc:
                            self._save_error = _error_display(exc)
                    if self._preheat_toggle_after_save is not None:
                        try:
                            self._request_preheat_enabled(
                                self._preheat_toggle_after_save)
                            self._preheat_toggle_after_save = None
                        except Exception as exc:
                            self._save_error = _error_display(exc)
            except Exception as exc:
                self._save_state = "failed"
                error_code = getattr(exc, "code", type(exc).__name__)
                self._save_error = error_code
                self._save_due_ms = None
                if error_code == "settings_busy":
                    try:
                        current = self.service.settings_snapshot()
                    except Exception:
                        current = None
                    if current is not None:
                        self._save_retry_blocking_job_id = current.get(
                            "pending_job_id")
                        if self._save_retry_blocking_job_id is None:
                            if current.get("revision", 0) == \
                                    self._draft_revision:
                                # The blocking job finished during admission.
                                self._save_due_ms = self._clock_ms()
                            else:
                                self._save_error = "stale_revision"
        elif not self._dirty and self._config_job_id is None:
            current = self.service.settings_snapshot()
            settings = current.get("settings")
            revision = current.get("revision", 0)
            if isinstance(settings, dict) and revision != self._draft_revision:
                self._draft = dict(settings)
                self._draft_revision = revision
        return self.status() if return_status else None

    def has_pending_touch_backlog(self):
        return self._touch_backlog_pending

    def next_deadline_ms(self):
        deadlines = []
        if self._dirty and self._config_job_id is None and \
                self._save_due_ms is not None:
            deadlines.append(max(0, _ticks_diff(self._save_due_ms,
                                                self._clock_ms())))
        next_task_view = getattr(self._task_view, "next_deadline_ms", None)
        if callable(next_task_view):
            deadline = next_task_view()
            if deadline is not None:
                deadlines.append(deadline)
        return min(deadlines) if deadlines else None

    def snapshot(self, brew_state=None):
        state = self.service.status() if brew_state is None else brew_state
        page_index = max(0, min(self._page_index, len(SETTING_PAGES) - 1))
        fields = [{"name": name, "label": SETTING_LABELS[name],
                   "unit": SETTING_UNITS[name], "value": self._draft[name]}
                  for name in SETTING_PAGES[page_index]]
        task_snapshot = self._task_view.snapshot(state) \
            if self._task_view is not None else None
        return {"page": self._page, "page_index": self._page_index,
                "page_count": len(SETTING_PAGES),
                "fields": fields,
                "touch_available": self._touch_available,
                "settings": dict(self._draft),
                "revision": self._draft_revision,
                "dirty": bool(self._dirty),
                "save_state": self._save_state,
                "save_error": self._save_error,
                "last_input_error": self._last_input_error,
                "last_action": self._last_action,
                "enabled": state.get("enabled", False),
                "steam_enabled": state.get("steam_enabled", False),
                "preheat_enabled": state.get("preheat_enabled", False),
                "control_phase": "steam" if state.get(
                    "steam_override_active") else "preheat" if state.get(
                    "preheat_override_active") else state.get("phase"),
                "control_reason": state.get("reason"),
                "brew_reference_temperature_c": state.get(
                    "brew_reference_temperature_c"),
                "boiler_target_temperature_c": state.get(
                    "boiler_target_temperature_c"),
                "sensor_temperature_c": state.get("sensor_temperature_c"),
                "sensor_sample_age_ms": state.get("sample_age_ms"),
                "estimated_flow_ml_s": state.get("estimated_flow_ml_s", 0.0),
                "flow_is_estimate": True,
                "task_view": task_snapshot}

    def status(self, brew_state=None):
        value = self.snapshot(brew_state)
        value["page"] = self._page
        value["touch_available"] = self._touch_available
        return value
