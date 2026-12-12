"""Event-driven navigation and history queries over the native display model."""
import math
import time

try:
    from .recipe_profiles import staged_plan_pages
except ImportError:
    from recipe_profiles import staged_plan_pages

try:
    from . import display_dimensions as _display_dimensions
except ImportError:
    try:
        from firmware import display_dimensions as _display_dimensions
    except ImportError:
        import display_dimensions as _display_dimensions

try:
    import _thread
except ImportError:
    _thread = None


TRACE_BINS = 76
TRACE_SLOT_BYTES = 4
GRAPH_MASK_DEFAULT = 0x1f
GRAPH_MASK_TEMPERATURE = 0x01
GRAPH_MASK_HEAT = 0x02
GRAPH_MASK_PUMP = 0x04
GRAPH_MASK_FLOW = 0x08
GRAPH_MASK_PRESSURE = 0x10
TRACE_BYTES = TRACE_BINS * TRACE_SLOT_BYTES
# 255/0xffff stay explicit breaks; 254/0xfffe mark unobserved channels.
TRACE_MISSING = 255
TRACE_UNOBSERVED = 254
CENTER_HOLD_US = 1000000
TRACE_TEMPERATURE_UNOBSERVED = 0xfffe
TRACE_PRESSURE_MISSING = 255
TRACE_PRESSURE_UNOBSERVED = 254
SHOT_QUERY_LIMIT = 16
MAX_TRACE_SAMPLES = 1200
MAX_TRACE_SCALE_EVENTS = 10000
MAX_TRACE_PRESSURE_EVENTS = 10000
STATISTICS_PAGE_LIMIT = 8
STATISTICS_WEEK_LIMIT = 6
_DAY_US = 86400000000
_DAY_SECONDS = 86400
_MIN_STATISTICS_UTC_US = 1577836800000000


def _days_from_civil(year, month, day):
    year -= 1 if month <= 2 else 0
    era = year // 400
    year_of_era = year - era * 400
    shifted_month = month + (-3 if month > 2 else 9)
    day_of_year = (153 * shifted_month + 2) // 5 + day - 1
    day_of_era = year_of_era * 365 + year_of_era // 4 - \
        year_of_era // 100 + day_of_year
    return era * 146097 + day_of_era - 719468


def _month_days(year, month):
    if month == 2:
        return 29 if year % 4 == 0 and (year % 100 != 0 or year % 400 == 0) else 28
    return 30 if month in (4, 6, 9, 11) else 31


def _berlin_dst_bounds_utc(year):
    march_last = _month_days(year, 3)
    october_last = _month_days(year, 10)
    march_weekday = (_days_from_civil(year, 3, march_last) + 3) % 7
    october_weekday = (_days_from_civil(year, 10, october_last) + 3) % 7
    march_sunday = march_last - ((march_weekday + 1) % 7)
    october_sunday = october_last - ((october_weekday + 1) % 7)
    return (_days_from_civil(year, 3, march_sunday) * _DAY_SECONDS + 3600,
            _days_from_civil(year, 10, october_sunday) * _DAY_SECONDS + 3600)


def _berlin_dst_active(utc_seconds, year):
    start, end = _berlin_dst_bounds_utc(year)
    return start <= utc_seconds < end


def berlin_date_from_utc_us(utc_us):
    if not _integer(utc_us) or utc_us < 0:
        return None
    utc_seconds = utc_us // 1000000
    utc_year = time.gmtime(utc_seconds)[0]
    offset = 7200 if _berlin_dst_active(utc_seconds, utc_year) else 3600
    local = time.gmtime(utc_seconds + offset)
    year, month, day = local[0], local[1], local[2]
    return (year, month, day, _days_from_civil(year, month, day))


def berlin_midnight_utc_us(year, month, day):
    wall_seconds = _days_from_civil(year, month, day) * _DAY_SECONDS
    candidate = wall_seconds - 3600
    offset = 7200 if _berlin_dst_active(candidate, year) else 3600
    return (wall_seconds - offset) * 1000000


def _display_name(name, limit=23):
    # Native display text slots hold 23 UTF-8 bytes plus the terminator.
    while len(name.encode("utf-8")) > limit:
        name = name[:-1]
    return name


def _review_intervals(task):
    """Observed strip intervals on the same request clock as the plots."""
    if (task.get("recipe") or {}).get("profile_kind") == "stages":
        origin = int(1000 * (task.get("pump_start_s") or 0))
        starts = task.get("stage_start_ms") or ()
        for i, start in enumerate(starts):
            end = starts[i + 1] if i + 1 < len(starts) else task["stage_end_ms"]
            yield i, origin + start, origin + end, None
    else:
        start = 0
        for i, phase in enumerate(("preheat", "preinfusion", "brewing", "finishing")):
            length = round((task.get(phase + "_time") or 0) * 1000)
            if length > 0:
                yield i, start, start + length, phase[0].upper() + phase[1:]
                start += length


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _number(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    try:
        result = float(value)
        return result if math.isfinite(result) else None
    except (TypeError, ValueError, OverflowError):
        return None


def _recipe_value(recipe, name):
    if not isinstance(recipe, dict):
        return None
    value = recipe.get(name)
    return _number(value)


def _empty_trace():
    temperature = TRACE_TEMPERATURE_UNOBSERVED
    return bytearray((temperature & 0xff, temperature >> 8,
                      TRACE_UNOBSERVED, TRACE_UNOBSERVED) * TRACE_BINS)


def _empty_pump_trace():
    return bytearray((TRACE_UNOBSERVED,) * TRACE_BINS)


def _empty_pressure_trace():
    return bytearray((TRACE_PRESSURE_UNOBSERVED,) * TRACE_BINS)


def _fold_history_bins(trace, factor, stride=1, field=0, temperature=False):
    """Widen bins in place, keeping the latest sample or an explicit break."""
    empty = TRACE_TEMPERATURE_UNOBSERVED if temperature else TRACE_UNOBSERVED
    for dest in range(TRACE_BINS):
        value = empty
        first = dest * factor
        for i in range(first, min(TRACE_BINS, first + factor)):
            at = i * stride + field
            sample = trace[at]
            if temperature:
                sample |= trace[at + 1] << 8
            if sample != empty:
                value = sample
            if value == empty + 1:  # explicit gap, including 0xffff for temperature
                break
        at = dest * stride + field
        trace[at] = value & 255
        if temperature:
            trace[at + 1] = value >> 8


class TaskView:
    """Own view routing and detached chart data; never reads SQLite directly."""

    def __init__(self, service, transport, runtime_id, power=None, activity=None,
                 clock_us=None):
        self.service = service
        self.transport = transport
        self.runtime_id = runtime_id
        self._power = power
        self.activity = activity
        self._clock_us = clock_us
        self._lock = _thread.allocate_lock() if _thread is not None else None
        self._view = "ready"
        self._last_action = None
        self._view_generation = 1
        self._power_error = None
        self._machine = {}
        self._scale = {}
        self._live = {}
        self._selected_recipe = self._read_selected_recipe()
        self._selected_recipe_sync_done = False
        self._recipes = []
        self._recipe_index = 0
        self._recipe_offset = 0
        self._recipe_next_offset = 0
        self._recipe_eof = True
        self._plan_recipe = {}
        self._shot_profile_key = None
        self._shot_stage_names = ()
        self._plan_pages = ()
        self._plan_index = 0
        self._plan_needs_detail = False
        self._history = []
        self._history_index = 0
        self._history_offset = 0
        self._history_count = None
        self._history_detail = None
        self._review_details = False
        self._inspected_stage = None
        self._history_weight_trace = _empty_pressure_trace()
        self._history_trace = _empty_trace()
        self._history_pump_trace = _empty_pump_trace()
        self._history_pressure_trace = _empty_pressure_trace()
        self._history_ready = False
        self._history_metrics = None
        self._query = None
        self._query_error = None
        self._pending_query = None
        self._statistics_scan = None
        self._statistics_generation = 0
        self._statistics_refresh_pending = True
        self._statistics_refresh_from_history_revision = False
        self._statistics_loaded = False
        self._statistics_error = None
        self._statistics_day_key = None
        self._statistics_day_start_us = None
        self._statistics_next_midnight_us = None
        self._history_revision = None
        self._statistics_display = self._empty_statistics_display()
        self._statistics_base_view = "ready"
        self._machine_on = False
        self._on_since_us = None
        self._cold = True
        self._ready = False
        self._history_trace_revision = 0
        self._target_apply_key = None
        self._target_apply_desired = None
        self._target_apply_pending = None
        self._target_apply_failed_key = None
        self._target_apply_error = None
        self._target_apply_sequence = 0
        self._native_model_reader = getattr(transport, "display_model", None)
        self._native_model = None
        self._native_auto_view = None
        self._dismissed_result_start_us = 0

    @staticmethod
    def _empty_statistics_display():
        return {"loaded": False, "today_count": "0", "today_dose": "--",
                "today_partial": False, "month_count": "0", "month_dose": "--",
                "month_partial": False, "date_label": "", "month_label": "",
                "coverage_note": "", "status": "Loading statistics", "weeks": []}

    def _fail_statistics(self, code):
        self._statistics_error = code
        self._statistics_scan = None
        self._statistics_loaded = False
        self._statistics_display = self._empty_statistics_display()
        self._statistics_display["status"] = "Stats error: swipe up"

    def _now_utc_us(self):
        if callable(self._clock_us):
            try:
                value = self._clock_us()
            except Exception:
                return None
        else:
            try:
                value = int(time.time() * 1000000)
            except Exception:
                return None
        return value if _integer(value) and \
            value >= _MIN_STATISTICS_UTC_US else None

    @staticmethod
    def _next_civil_day(year, month, day):
        day += 1
        if day <= _month_days(year, month):
            return year, month, day
        month += 1
        if month <= 12:
            return year, month, 1
        return year + 1, 1, 1

    @staticmethod
    def _statistics_week_bins(year, month, day):
        month_first = _days_from_civil(year, month, 1)
        day_number = _days_from_civil(year, month, day)
        if month == 12:
            month_after = _days_from_civil(year + 1, 1, 1)
        else:
            month_after = _days_from_civil(year, month + 1, 1)
        monday = month_first - ((month_first + 3) % 7)
        bins = []
        while monday <= day_number and len(bins) < STATISTICS_WEEK_LIMIT:
            start = max(month_first, monday)
            end = min(month_after, monday + 7, day_number + 1)
            if end > start:
                first_day = start - month_first + 1
                last_day = end - month_first
                label = str(first_day) if first_day == last_day else \
                    "%d-%d" % (first_day, last_day)
                bins.append({"monday": monday, "label": label, "count": 0})
            monday += 7
        return bins

    @staticmethod
    def _statistics_dose_text(total, count, known, partial):
        if count == 0:
            return "0 g"
        if known == 0:
            return "--"
        value = "%.1f" % total
        if value.endswith(".0"):
            value = value[:-2]
        return "~%s g%s" % (value, "*" if partial else "")

    def _statistics_range(self, now_us):
        local = berlin_date_from_utc_us(now_us)
        if local is None:
            return None
        year, month, day, day_number = local
        first = berlin_midnight_utc_us(year, month, 1)
        next_year, next_month, _ = self._next_civil_day(
            year, month, _month_days(year, month))
        month_after = berlin_midnight_utc_us(next_year, next_month, 1)
        after = min(month_after, now_us + 1)
        day_start = berlin_midnight_utc_us(year, month, day)
        next_day = self._next_civil_day(year, month, day)
        self._statistics_day_key = (year, month, day)
        self._statistics_day_start_us = day_start
        self._statistics_next_midnight_us = berlin_midnight_utc_us(*next_day)
        return first, after, local

    def _request_statistics_refresh(self, reason):
        self._statistics_generation += 1
        self._statistics_refresh_pending = True
        if reason == "durable-history-change":
            self._statistics_refresh_from_history_revision = True
        if not self._statistics_loaded:
            self._statistics_display["status"] = "Loading statistics"
        scan = self._statistics_scan
        if scan is not None:
            scan["cancelled"] = True
        if self._view == "statistics":
            self._statistics_base_view = self._native_auto_view \
                if self._native_auto_view in ("standby", "ready") else \
                self._statistics_base_view

    def _statistics_can_read(self):
        if self._query is not None or self._pending_query is not None:
            return False
        if self._machine.get("timer_state") in ("shot", "cleaning"):
            return False
        values = self._native_model.get("values", {}) \
            if isinstance(self._native_model, dict) else {}
        if values.get("steam") == 1 or values.get("cleaning") == 1 or \
                values.get("flushing") == 1:
            return False
        if self._machine.get("steam_mode") is True:
            return False
        if self._native_auto_view == "result" and \
                not self._statistics_refresh_from_history_revision:
            return False
        return self._native_auto_view != "brew"

    def _update_statistics_calendar(self, now_us):
        if now_us is None:
            return
        if self._statistics_day_start_us is not None and \
                self._statistics_next_midnight_us is not None and \
                self._statistics_day_start_us <= now_us < \
                self._statistics_next_midnight_us:
            return
        local = berlin_date_from_utc_us(now_us)
        if local is None:
            return
        year, month, day, day_number = local
        key = (year, month, day)
        previous = self._statistics_day_key
        self._statistics_day_key = key
        self._statistics_day_start_us = berlin_midnight_utc_us(year, month, day)
        next_day = self._next_civil_day(year, month, day)
        self._statistics_next_midnight_us = berlin_midnight_utc_us(*next_day)
        if previous is not None and previous != key:
            self._request_statistics_refresh("calendar-rollover")

    def _start_pending_statistics(self, now_us):
        if self._statistics_refresh_pending:
            self._start_statistics_scan(now_us)

    def _start_statistics_scan(self, now_us):
        if not self._statistics_refresh_pending or not self._statistics_can_read():
            return False
        if now_us is None or now_us < _MIN_STATISTICS_UTC_US:
            return False
        if not callable(getattr(self.transport, "shot_statistics_page", None)):
            self._statistics_refresh_pending = False
            self._fail_statistics("statistics_unavailable")
            return False
        range_value = self._statistics_range(now_us)
        if range_value is None:
            return False
        from_us, to_us, local = range_value
        year, month, day, _ = local
        bins = self._statistics_week_bins(year, month, day)
        self._statistics_scan = {
            "generation": self._statistics_generation,
            "from_us": from_us, "to_us": to_us,
            "snapshot_rowid": None, "cursor": None,
            "year": year, "month": month, "day": day,
            "day_number": _days_from_civil(year, month, day),
            "weeks": bins, "count": 0, "dose_total": 0.0,
            "dose_known": 0, "dose_unknown": 0,
            "today_count": 0, "today_dose_total": 0.0,
            "today_dose_known": 0, "today_dose_unknown": 0,
            "cancelled": False,
        }
        self._statistics_refresh_pending = False
        self._statistics_refresh_from_history_revision = False
        self._statistics_error = None
        if not self._queue_statistics_page():
            self._statistics_scan = None
            if self._statistics_error is None:
                self._statistics_refresh_pending = True
            return False
        return True

    def _queue_statistics_page(self):
        scan = self._statistics_scan
        if not isinstance(scan, dict) or scan.get("cancelled") or \
                self._query is not None:
            return False
        cursor = scan.get("cursor")
        if cursor is None:
            args = (scan["from_us"], scan["to_us"], None, None, None,
                    STATISTICS_PAGE_LIMIT)
        else:
            args = (scan["from_us"], scan["to_us"],
                    scan["snapshot_rowid"], cursor["start_utc_us"],
                    cursor["id"], STATISTICS_PAGE_LIMIT)
        return self._queue("statistics", "shot_statistics_page", *args,
                           statistics_generation=scan["generation"])

    def _consume_statistics_page(self, value, metadata):
        scan = self._statistics_scan
        if not isinstance(scan, dict) or scan.get("cancelled") or \
                metadata.get("statistics_generation") != scan.get("generation"):
            return
        items = value.get("items")
        snapshot = value.get("snapshot_rowid")
        if not isinstance(items, list) or not _integer(snapshot) or snapshot < 0:
            self._fail_statistics("invalid_statistics_page")
            return
        if scan["snapshot_rowid"] is None:
            scan["snapshot_rowid"] = snapshot
        elif scan["snapshot_rowid"] != snapshot:
            self._fail_statistics("statistics_snapshot_changed")
            return
        for item in items:
            if not isinstance(item, dict):
                self._fail_statistics("invalid_statistics_row")
                return
            start_us = item.get("start_utc_us")
            local = berlin_date_from_utc_us(start_us)
            if local is None or local[0] != scan["year"] or \
                    local[1] != scan["month"]:
                self._fail_statistics("invalid_statistics_row")
                return
            _, _, _, day_number = local
            scan["count"] += 1
            for week in scan["weeks"]:
                monday = day_number - ((day_number + 3) % 7)
                if monday == week["monday"]:
                    week["count"] += 1
                    break
            if local[2] == scan["day"]:
                scan["today_count"] += 1
            dose = item.get("dry_dose_g")
            dose_valid = type(dose) in (int, float) and \
                math.isfinite(float(dose)) and dose > 0
            if dose_valid:
                scan["dose_total"] += float(dose)
                scan["dose_known"] += 1
                if local[2] == scan["day"]:
                    scan["today_dose_total"] += float(dose)
                    scan["today_dose_known"] += 1
            else:
                scan["dose_unknown"] += 1
                if local[2] == scan["day"]:
                    scan["today_dose_unknown"] += 1
        cursor = value.get("next_cursor")
        if cursor is not None:
            if not isinstance(cursor, dict) or \
                    not _integer(cursor.get("start_utc_us")) or \
                    not isinstance(cursor.get("id"), str):
                self._fail_statistics("invalid_statistics_cursor")
                return
            scan["cursor"] = cursor
            if not self._queue_statistics_page():
                self._fail_statistics("statistics_query_unavailable")
            return
        if scan.get("cancelled"):
            self._statistics_scan = None
            return
        self._finish_statistics_scan(scan)

    def _finish_statistics_scan(self, scan):
        if scan.get("cancelled") or \
                scan.get("generation") != self._statistics_generation:
            self._statistics_scan = None
            return
        today_partial = scan["today_dose_unknown"] > 0 and scan["today_dose_known"] > 0
        month_partial = scan["dose_unknown"] > 0 and scan["dose_known"] > 0
        month_text = self._statistics_dose_text(scan["dose_total"],
            scan["count"], scan["dose_known"], month_partial)
        today_text = self._statistics_dose_text(scan["today_dose_total"],
            scan["today_count"], scan["today_dose_known"], today_partial)
        month_name = ("JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                      "JUL", "AUG", "SEP", "OCT", "NOV", "DEC")[scan["month"] - 1]
        partial = today_partial or month_partial
        self._statistics_display = {
            "loaded": True,
            "today_count": str(scan["today_count"]),
            "today_dose": today_text,
            "today_partial": today_partial,
            "month_count": str(scan["count"]),
            "month_dose": month_text,
            "month_partial": month_partial,
            "date_label": "%02d %s" % (scan["day"], month_name),
            "month_label": "%s %04d" % (month_name, scan["year"]),
            "coverage_note": "* Some doses unknown" \
                if scan["dose_unknown"] > 0 else "Recipe doses estimated",
            "status": "",
            "weeks": [(week["label"], week["count"])
                      for week in scan["weeks"]],
        }
        self._statistics_loaded = True
        self._statistics_error = None
        self._statistics_scan = None

    def _sync_native(self):
        """Read the native live model only for an action, query, or API read."""
        if not callable(self._native_model_reader):
            return None
        model = self._native_model_reader()
        if not isinstance(model, dict):
            return None
        values = model["values"]
        auto_view = model["view"]
        operating_priority = auto_view in ("brew", "result") or \
            values.get("steam") == 1 or values.get("cleaning") == 1 or \
            values.get("flushing") == 1
        release_statistics = self._view == "statistics" and operating_priority
        if auto_view != self._native_auto_view or \
                auto_view in ("standby", "brew") or release_statistics:
            if self._view == "statistics":
                replace_statistics = release_statistics or \
                    auto_view in ("standby", "ready") and \
                    auto_view != self._statistics_base_view
            else:
                replace_statistics = True
            if replace_statistics and \
                    (self._view not in ("recipes", "history", "plan") or \
                     auto_view in ("standby", "brew", "result")):
                if operating_priority or auto_view == "standby":
                    self._pending_query = None
                if self._view != auto_view:
                    self._review_details = False
                    self._inspected_stage = None
                    self._view = auto_view
                    self._view_generation += 1
                    if self._query is not None and \
                            self._query.get("kind") == "statistics":
                        scan = self._statistics_scan
                        if scan is not None:
                            scan["cancelled"] = True
                            self._statistics_refresh_pending = True
                    elif self._query is not None and \
                            self._query.get("kind") != "select_recipe":
                        if self._query.get("kind") == "shot_profile":
                            self._shot_profile_key = None
                        self._query = None
            self._native_auto_view = auto_view
        self._machine_on = values.get("machine_on") == 1
        self._ready = values.get("ready") == 1
        self._cold = values.get("cold") == 1
        self._on_since_us = model.get("on_since_us")
        self._machine = self.transport.snapshot()
        self._live = {"shot_live_phase": "machine" if auto_view == "brew" else "tail"}
        self._scale = {"connected": values.get("bluetooth") == 1,
                       "state": "connected" if values.get("bluetooth") == 1 else
                       "connecting" if values.get("bluetooth_enabled") == 1 else "disabled"}
        self._native_model = model
        if self._view == "statistics" and auto_view in ("standby", "ready"):
            self._statistics_base_view = auto_view
        revision = self._machine.get("shot_history_revision") \
            if isinstance(self._machine, dict) else None
        if _integer(revision) and 0 <= revision <= 0xffffffff:
            previous_revision = self._history_revision
            self._history_revision = revision
            if previous_revision is not None and revision != previous_revision:
                self._request_statistics_refresh("durable-history-change")
        return model

    def _native_task_snapshot(self, model, status):
        values = model["values"]
        active = self._view in ("brew", "result")
        if self._view == "plan":
            recipe = dict(self._plan_recipe)
        else:
            recipe = dict(model.get("recipe") or self._selected_recipe)
            recipe.update({"name": model["recipe_name"],
                "coffee_weight_g": values.get("dose"), "target_output_g": values.get("output"),
                "target_time_s": values.get("duration"),
                "target_temperature_c": values.get("recipe_temperature")})
        graph = status.get("graph_settings") or {}
        normal_start = model.get("normal_brew_start_us")
        shot_start = model.get("start_us")
        result = {"runtime_id": self.runtime_id, "view": self._view,
            "machine_on": self._machine_on, "ready": self._ready, "cold": self._cold,
            "temperature_status": model.get("temperature_status") if values.get("flushing") != 1 else None,
            "temperature_c": values.get("temperature"), "temperature_fresh": values.get("temperature") is not None,
            "target_temperature_c": values.get("target"), "monotonic_us": model.get("monotonic_us"),
            "on_since_us": model.get("on_since_us"), "recipe": recipe,
            "recipe_override": values.get("override") == 1, "recipes": [], "history_items": [],
            "recipe_index": self._recipe_offset + self._recipe_index + 1,
            "recipe_count": None, "recipe_page_count": len(self._recipes),
            "history_index": self._history_offset + self._history_index + 1 if self._history else 0,
            "history_count": self._history_count, "history_page_count": len(self._history),
            "history_detail": None, "history_loading": False,
            "query_error": self._query_error, "last_action": self._last_action,
            "power_error": self._power_error, "target_apply_error": self._target_apply_error,
            "statistics": dict(self._statistics_display),
            "statistics_loading": self._statistics_scan is not None,
            "statistics_error": self._statistics_error,
            "graph_mask": graph.get("mask", GRAPH_MASK_DEFAULT),
            "graph_mask_revision": graph.get("revision", 0), "graph_mask_state": graph.get("state"),
            "graph_mask_error": graph.get("error"), "trace_bins": TRACE_BINS,
            "temperature_min_c": values.get("temperature_min") if active else None,
            "temperature_max_c": values.get("temperature_max") if active else None,
            "average_heat_percent": values.get("average_heat") if active else None,
            "shot_loading": values.get("shot_loading") == 1,
            "preinfusion_enabled": values.get("preinfusion") == 1,
            "preinfusion_failure_reason": {1: "pressure_unavailable", 2: "pressure_timeout",
                3: "stop_request_failed", 4: "control_owner_conflict"}.get(values.get("preinfusion_fault")),
            "preinfusion_stop_request_failed": values.get("preinfusion_fault") == 3,
            "normal_brew_start_s": (normal_start - shot_start) / 1000000.0
                if _integer(normal_start) and _integer(shot_start) and normal_start >= shot_start else None,
            "normal_brew_start_us": normal_start,
            "steam_override_enabled": values.get("steam_override") == 1,
            "steam_override_active": values.get("steam_active") == 1,
            "bluetooth_connected": self._scale["connected"], "bluetooth_state": self._scale["state"],
            "output_stop": None}
        for name in ("timer_state", "cleaning_flush_count", "cleaning_flush_count_uncertain",
                     "steam_mode", "steam_mode_known"):
            result[name] = self._machine.get(name)
        for destination, source in (("heater_percent", "heater"), ("flow_g_s", "flow"),
                ("total_duration_s", "total_time"), ("coffee_duration_s", "coffee_time"),
                ("average_flow_g_s", "average_flow"), ("preheat_time", "preheat_time"),
                ("preinfusion_time", "preinfusion_time"), ("brewing_time", "brewing_time"),
                ("finishing_time", "finishing_time")):
            result[destination] = values.get(source) if active or source in ("heater", "flow") else None
        result["shot_id"] = model.get("shot_id")
        if active:
            result["yield_g"] = values.get("yield_g")
            if model.get("target_pressure_trace") is not None:
                result["target_pressure_trace"] = model["target_pressure_trace"]
        if self._view == "result":
            result["timestamp"] = model.get("timestamp")
            result["review_stop"] = model.get("review_stop")
        for name in ("trace", "pump_trace", "pressure_trace", "weight_trace", "trace_revision", "trace_target_s",
                     "trace_observed_span_s", "bloom_start_s", "bloom_end_s", "pump_start_s"):
            result[name] = model.get(name) if active else None
        if self._view == "brew" and values.get("profile_stage") is not None:
            result["active_stage"] = {
                "index": int(values["profile_stage"]), "count": recipe.get("stage_count"),
                "pump": ("off", "drive", "water_flow", "pressure", "time")[int(values["profile_pump"])],
                "target": values.get("profile_target"),
                "target_unit": ("", "percent", "estimated_inlet_mL/s", "bar", "cup_g/s")
                    [int(values["profile_pump"])],
                "estimated_water_ml": values.get("profile_water"),
                "fraction": values.get("stage_fraction"),
            }
        if active and model.get("stage_start_ms"):
            result["stage_start_ms"] = model["stage_start_ms"]
            result["stage_end_ms"] = round((values.get("total_time") or 0) * 1000)
        return result

    def _publish_navigation(self):
        publish = getattr(self.transport, "display_context", None)
        if not callable(publish):
            return
        task = self.snapshot()
        recipe = task.get("recipe") or {}
        fields = {"dose": recipe.get("coffee_weight_g"), "output": recipe.get("target_output_g"),
            "duration": recipe.get("target_time_s"), "recipe_temperature": recipe.get("target_temperature_c"),
            "total_time": task.get("total_duration_s"), "coffee_time": task.get("coffee_duration_s"),
            "average_flow": task.get("average_flow_g_s"), "temperature_min": task.get("temperature_min_c"),
            "temperature_max": task.get("temperature_max_c"), "average_heat": task.get("average_heat_percent"),
            "preheat_time": task.get("preheat_time"), "preinfusion_time": task.get("preinfusion_time"),
            "brewing_time": task.get("brewing_time"), "finishing_time": task.get("finishing_time"),
            "index": task.get("history_index"), "count": task.get("history_count")}
        name = _display_name(str(recipe.get("name") or "--"))
        timestamp = "--"
        detail = task.get("history_detail") or {}
        fields["yield_g"] = task.get("yield_g")
        fields["review_details"] = int(self._review_details)
        start_utc_us = detail.get("start_utc_us")
        if _integer(start_utc_us) and start_utc_us >= 0:
            try:
                utc = time.gmtime(start_utc_us // 1000000)
                timestamp = "%02d.%02d.%04d %02d:%02d UTC" % (utc[2], utc[1], utc[0], utc[3], utc[4])
            except (IndexError, OverflowError, TypeError, ValueError):
                pass
        fields["preinfusion_fault"] = {"pressure_unavailable": 1, "pressure_timeout": 2,
            "stop_request_failed": 3, "control_owner_conflict": 4}.get(task.get("preinfusion_failure_reason"), 0)
        if task.get("preinfusion_stop_request_failed"):
            fields["preinfusion_fault"] = 3
        context = {"view": self._view, "values": fields,
            "recipe_name": name, "timestamp": timestamp,
            "dismissed_result_start_us": self._dismissed_result_start_us,
            "graph_mask": task.get("graph_mask", GRAPH_MASK_DEFAULT),
            "statistics": self._statistics_display}
        context["review_stop"] = _display_name(task.get("review_stop") or "Stop unavailable")
        if self._view == "history" and detail:
            context["weight_trace"] = bytes(self._history_weight_trace)
        if self._view in ("history", "result") and recipe.get("profile_kind") == "stages":
            context.update(stage_start_ms=task.get("stage_start_ms", []),
                stage_count=recipe.get("stage_count", 0), stage_end_ms=task.get("stage_end_ms", 0))
        if self._view in ("history", "result") and not self._review_details and self._inspected_stage is not None:
            for i, start, end, name in _review_intervals(task):
                if i != self._inspected_stage:
                    continue
                if name is None and self._shot_profile_key == (recipe.get("id"), recipe.get("revision")) \
                        and i < len(self._shot_stage_names):
                    name = self._shot_stage_names[i]
                context["inspected_stage"] = i
                duration = (" %.3f s" if end - start < 100 else " %.1f s") % ((end - start) / 1000)
                context["timestamp"] = _display_name(name or "Stage %d" % (i + 1),
                    23 - len(duration)) + duration
                break
        if self._view == "brew" and self._shot_stage_names and self._shot_profile_key == (
                recipe.get("id"), recipe.get("revision")):
            context["stage_names"] = self._shot_stage_names
            context["stage_recipe_id"] = recipe["id"]
            context["stage_recipe_revision"] = recipe["revision"]
        if self._view == "plan":
            heading, rows = self._plan_pages[self._plan_index]
            context["plan"] = {"heading": heading, "rows": rows,
                                "page": self._plan_index + 1,
                                "count": len(self._plan_pages)}
        for name in ("trace", "pump_trace", "pressure_trace", "trace_target_s",
                     "trace_observed_span_s", "bloom_start_s", "bloom_end_s", "pump_start_s"):
            context[name] = task.get(name)
        publish(context)

    def _acquire(self):
        if self._lock is not None:
            self._lock.acquire()

    def _release(self):
        if self._lock is not None:
            self._lock.release()

    def _read_selected_recipe(self):
        try:
            value = self.transport.recipe_selected()
            return dict(value) if isinstance(value, dict) else {}
        except Exception:
            return {}

    def _queue(self, kind, operation, *args, **metadata):
        if self._query is not None:
            if self._query.get("kind") == "statistics" and \
                    kind != "statistics":
                self._pending_query = {"kind": kind, "operation": operation,
                    "args": args, "metadata": dict(metadata)}
                scan = self._statistics_scan
                if scan is not None:
                    scan["cancelled"] = True
                    self._statistics_refresh_pending = True
                return True
            return False
        try:
            receipt = getattr(self.transport, operation)(*args)
            job_id = receipt.get("job_id") if isinstance(receipt, dict) else None
            if not _integer(job_id) or job_id <= 0:
                if kind == "statistics":
                    self._fail_statistics("statistics_query_unavailable")
                return False
        except Exception as exc:
            if kind == "statistics":
                self._fail_statistics(getattr(exc, "code", type(exc).__name__))
            else:
                self._query_error = getattr(exc, "code", type(exc).__name__)
            return False
        metadata["epoch"] = self._view_generation
        self._query = {"kind": kind, "operation": operation,
                       "args": args, "job_id": job_id,
                       "metadata": metadata}
        self._query_error = None
        return True

    def _start_pending_query(self):
        pending = self._pending_query
        if pending is None or self._query is not None:
            return False
        self._pending_query = None
        return self._queue(pending["kind"], pending["operation"],
                           *pending["args"], **pending["metadata"])

    def _poll_query(self):
        query = self._query
        if query is None:
            return
        try:
            receipt = self.transport.shot_job(query["job_id"])
        except Exception as exc:
            self._query = None
            if query["kind"] == "statistics":
                self._fail_statistics(getattr(exc, "code", type(exc).__name__))
            else:
                self._query_error = getattr(exc, "code", type(exc).__name__)
            return
        state = receipt.get("state") if isinstance(receipt, dict) else None
        if state in ("queued", "running"):
            return
        self._query = None
        pending = self._pending_query
        if pending is not None and query["kind"] == "statistics":
            self._statistics_scan = None
            self._start_pending_query()
            return
        if state != "completed":
            error = (receipt.get("error") if isinstance(receipt, dict)
                     else None) or "query_failed"
            if query["kind"] == "statistics":
                self._fail_statistics(error)
            else:
                self._query_error = error
            if query["kind"] == "plan":
                self._plan_pages = (("Plan unavailable", ()),)
            return
        value = receipt.get("value") if isinstance(receipt, dict) else None
        if not isinstance(value, dict):
            if query["kind"] == "statistics":
                self._fail_statistics("invalid_query_result")
            else:
                self._query_error = "invalid_query_result"
            return
        kind = query["kind"]
        meta = query["metadata"]
        meta["kind"] = kind
        if kind == "statistics":
            scan = self._statistics_scan
            if scan is None or scan.get("cancelled") or \
                    meta.get("statistics_generation") != scan.get("generation"):
                self._statistics_scan = None
                return
        elif meta.get("epoch") != self._view_generation and kind != "select_recipe":
            return
        if kind == "shot_profile":
            if self._shot_profile_key == (value.get("id"), value.get("revision")):
                definition = (value.get("profile") or {}).get("definition") or {}
                self._shot_stage_names = tuple(_display_name(str(stage.get("name") or ""))
                    for stage in definition.get("stages", ())[:16])
        elif kind == "plan":
            definition = (value.get("profile") or {}).get("definition")
            if value.get("id") != self._plan_recipe.get("id") or \
                    value.get("revision") != self._plan_recipe.get("revision") or \
                    not isinstance(definition, dict):
                self._plan_pages = (("Plan unavailable", ()),)
                return
            self._plan_pages = staged_plan_pages(definition,
                _recipe_value(self._plan_recipe, "target_temperature_c"))
        elif kind == "recipes":
            items = value.get("items")
            if not isinstance(items, list):
                self._query_error = "invalid_recipe_page"
                return
            offset = value.get("offset", self._recipe_offset)
            next_offset = value.get("next_offset")
            eof = value.get("eof")
            if not _integer(offset) or not _integer(next_offset) or \
                    type(eof) is not bool:
                self._query_error = "invalid_recipe_page"
                return
            scan = meta.get("scan")
            selected_index = next((index for index, recipe in enumerate(items)
                if recipe.get("id") == self._selected_recipe.get("id") and
                   recipe.get("revision") == self._selected_recipe.get("revision")),
                None)
            if scan == "selected" and selected_index is None and not eof:
                self._queue("recipes", "recipe_page", next_offset, 8, False,
                            scan="selected")
                return
            if scan == "last" and not eof:
                self._queue("recipes", "recipe_page", next_offset, 8, False,
                            scan="last", select_on_load=True)
                return
            self._recipes = items[:8]
            self._recipe_offset = offset
            self._recipe_next_offset = next_offset
            self._recipe_eof = eof
            if scan == "selected" and selected_index is not None:
                self._recipe_index = selected_index
            elif scan == "last":
                self._recipe_index = max(0, len(self._recipes) - 1)
            else:
                self._recipe_index = max(0, min(meta.get("index", 0),
                                                len(self._recipes) - 1)) \
                    if self._recipes else 0
            if meta.get("select_on_load") and self._recipes:
                self._select_recipe_at(self._recipe_index)
            if self._recipes:
                self._last_action = "recipes_loaded"
        elif kind == "select_recipe":
            recipe = meta.get("recipe")
            self._selected_recipe = self._read_selected_recipe()
            if not self._selected_recipe and isinstance(recipe, dict):
                self._selected_recipe = dict(recipe)
            self._apply_selected_target()
            self._last_action = "recipe_selected"
        elif kind == "history":
            items = value.get("items")
            if not isinstance(items, list):
                self._query_error = "invalid_shot_page"
                return
            self._history = items[:8]
            self._history_offset = value.get("offset", self._history_offset)
            self._history_count = value.get("total_count")
            self._history_index = max(0, min(meta.get("index", 0),
                                             len(self._history) - 1)) \
                if self._history else 0
            self._history_detail = None
            self._history_trace = _empty_trace()
            self._history_pump_trace = _empty_pump_trace()
            self._history_pressure_trace = _empty_pressure_trace()
            self._history_trace_revision += 1
            self._history_ready = False
            self._history_metrics = None
            if self._history:
                self._load_history_selection()
        elif kind == "history_detail":
            shot_id = meta.get("shot_id")
            if shot_id != self._current_history_id(kind):
                return
            self._history_detail = value
            self._inspected_stage = None
            self._history_weight_trace = _empty_pressure_trace()
            starts = []
            last_ms = 0
            count = (value.get("recipe") or {}).get("stage_count", 0)
            for event in value.get("stage_trace") or ():
                ms = event.get("elapsed_ms")
                index = max(0, len(starts) - 1)
                if event.get("stage") != index or not _integer(ms) or ms < last_ms:
                    break
                if not starts:
                    starts.append(0)
                last_ms = ms
                if event.get("reason") in ("entered", "pump_on"):
                    continue
                if event.get("reason") == "stage_exit" and event.get("action") == 1 and len(starts) < count:
                    starts.append(ms)
                else:
                    break
            else:
                if starts and len(starts) == count and value.get("status") != "interrupted" and _integer(value.get("end_monotonic_us")):
                    last_ms = (value["end_monotonic_us"] - value["start_monotonic_us"]) // 1000
            value["stage_start_ms"] = starts
            value["stage_end_ms"] = last_ms
            final = value.get("final_yield_cg")
            partial = final is None and _integer(value.get("last_weight_delta_cg"))
            grams = value.get("last_weight_delta_cg") if partial else final
            reason = "Interrupted" if value.get("status") == "interrupted" else value.get("stop_reason")
            # Older recordings can carry the weight-stop decision only in
            # the sequencer trace. It says nothing about actuator timing.
            trace = value.get("stage_trace")
            if not reason and value.get("status") == "complete" and trace and \
                    trace[-1].get("reason") == "predictive_yield" and trace[-1].get("elapsed_ms") == last_ms:
                reason = "Predictive yield"
            self._history_metrics = {
                "yield_g": grams / 100 if _integer(grams) else None,
                "review_stop": ("Partial / " if partial else "") + str(reason or "Stop unavailable").replace("_", " "),
                "start_us": value.get("start_monotonic_us"),
                "end_us": value.get("end_monotonic_us"),
                "baseline_cg": value.get("scale_baseline_weight_cg"),
                "onset_us": value.get("cup_onset_us"),
                "quality_bad": False, "delta_cg": None,
                "sample_at_us": None,
                "temperature_min_c": None, "temperature_max_c": None,
                "heat_sum": 0.0, "heat_observations": 0,
            }
            if value.get("status") == "interrupted" and not _integer(value.get("end_monotonic_us")) \
                    and _integer(value.get("start_monotonic_us")):
                self._history_metrics["observed_us"] = value["start_monotonic_us"] + last_ms * 1000
            self._finish_history_metrics()
            self._history_trace = _empty_trace()
            self._history_pump_trace = _empty_pump_trace()
            self._history_pressure_trace = _empty_pressure_trace()
            self._history_trace_revision += 1
            self._history_ready = False
            detail = self._history_detail
            recipe = detail.get("recipe") if isinstance(detail, dict) else None
            self._queue("history_samples", "shot_samples", shot_id, 0,
                        SHOT_QUERY_LIMIT, shot_id=shot_id, offset=0,
                        count=0, target=self._detail_trace_target(recipe, detail))
        elif kind == "history_samples":
            self._consume_machine_samples(value, meta)
        elif kind == "history_thermal":
            self._consume_history_thermal(value, meta)
        elif kind == "history_flow":
            self._consume_flow_events(value, meta)
        elif kind == "history_pressure":
            self._consume_pressure_events(value, meta)
        elif kind == "statistics":
            self._consume_statistics_page(value, meta)

    def _current_history_id(self, kind):
        if 0 <= self._history_index < len(self._history):
            return self._history[self._history_index].get("id")
        return None

    def _trace_target(self, recipe, duration_s=0.0,
                      normal_start_offset_s=0.0):
        value = _recipe_value(recipe, "target_time_s")
        if value is None or value <= 0.0:
            value = 30.0
        origin = _number(normal_start_offset_s) or 0.0
        if not isinstance(recipe, dict) or \
                recipe.get("preinfusion_enabled") is not True:
            origin = 0.0
        required = max(40.0, min(600.0, max(0.1, value)) + origin +
                       10.0, max(0.0, _number(duration_s) or 0.0))
        if required <= 40.0:
            return 40.0
        return 40.0 + int((required - 40.0 + 4.999999) / 5.0) * 5.0


    def _detail_plot_start(self, detail):
        if not isinstance(detail, dict):
            return None
        start = detail.get("start_monotonic_us")
        requested = detail.get("requested_monotonic_us")
        return requested if _integer(requested) and _integer(start) and \
            0 < requested <= start else start

    def _detail_trace_target(self, recipe, detail):
        start = detail.get("start_monotonic_us") if isinstance(detail, dict) else None
        end = detail.get("end_monotonic_us") if isinstance(detail, dict) else None
        if _integer(start) and not _integer(end) and detail.get("status") == "interrupted":
            end = start + detail.get("stage_end_ms", 0) * 1000
        tail_end = detail.get("scale_tail_end_us") if isinstance(detail, dict) else None
        if _integer(end) and _integer(tail_end) and tail_end > end:
            end = tail_end
        duration = (end - start) / 1000000.0 if _integer(start) and \
            _integer(end) and end >= start else 0.0
        normal_start = detail.get("normal_brew_start_us") \
            if isinstance(detail, dict) else None
        normal_offset = (normal_start - start) / 1000000.0 \
            if _integer(normal_start) and _integer(start) and \
            normal_start >= start else 0.0
        plot_start = self._detail_plot_start(detail)
        preheat = (start - plot_start) / 1000000.0 if \
            _integer(start) and _integer(plot_start) else 0.0
        span = self._trace_target(recipe, duration, normal_offset) + preheat
        return int((span + 4.999999) / 5.0) * 5.0

    def _history_page_target(self, items, time_field):
        detail = self._history_detail
        metric = self._history_metrics
        if not metric or "observed_us" not in metric:
            return self._detail_trace_target((detail or {}).get("recipe"), detail)
        # A recovered shot can lack a terminal timestamp. Bound all channels
        # to the same 76 bins as later pages extend the observed interval.
        last = metric["observed_us"]
        for row in items:
            if isinstance(row, dict):
                at = row.get(time_field)
                if _integer(at) and at > last:
                    last = at
        metric["observed_us"] = last
        target = metric.get("trace_target_s") or self._detail_trace_target(detail.get("recipe"), detail)
        span = (last - self._detail_plot_start(detail)) / 1000000.0
        if span > target:
            factor = 2
            while span > target * factor:
                factor *= 2
            for trace in (self._history_pump_trace, self._history_weight_trace, self._history_pressure_trace):
                _fold_history_bins(trace, factor)
            _fold_history_bins(self._history_trace, factor, TRACE_SLOT_BYTES, 0, True)
            _fold_history_bins(self._history_trace, factor, TRACE_SLOT_BYTES, 2)
            _fold_history_bins(self._history_trace, factor, TRACE_SLOT_BYTES, 3)
            target *= factor
            metric["trace_target_s"] = target
        return target

    @staticmethod
    def _detail_has_finishing_tail(detail):
        if not isinstance(detail, dict):
            return False
        end = detail.get("end_monotonic_us")
        tail_end = detail.get("scale_tail_end_us")
        return _integer(end) and _integer(tail_end) and tail_end > end

    @staticmethod
    def _detail_trace_end(detail):
        if not isinstance(detail, dict):
            return None
        end = detail.get("end_monotonic_us")
        tail_end = detail.get("scale_tail_end_us")
        return tail_end if _integer(end) and _integer(tail_end) and tail_end > end else end

    def _set_trace_sample(self, trace, elapsed_s, target_s, temperature,
                          heat, flow, gaps=0):
        if not isinstance(trace, bytearray) or target_s <= 0 or elapsed_s < 0 or \
                elapsed_s > target_s:
            return False
        index = min(TRACE_BINS - 1,
                    max(0, int(elapsed_s * (TRACE_BINS - 1) / target_s)))
        offset = index * TRACE_SLOT_BYTES
        changed = False
        temp = _number(temperature)
        if temp is not None and 0.0 <= temp <= 150.0 and not gaps & 1:
            encoded = min(1500, max(0, int(temp * 10.0 + 0.5)))
            low, high = encoded & 0xff, encoded >> 8
            explicit_gap = trace[offset] == TRACE_MISSING and \
                trace[offset + 1] == TRACE_MISSING
            if not explicit_gap and (trace[offset] != low or \
                    trace[offset + 1] != high):
                trace[offset] = low
                trace[offset + 1] = high
                changed = True
        elif gaps & 1:
            if trace[offset] != TRACE_MISSING or trace[offset + 1] != 0xff:
                trace[offset] = TRACE_MISSING
                trace[offset + 1] = 0xff
                changed = True
        heat_number = _number(heat)
        if heat_number is not None and 0.0 <= heat_number <= 100.0 and \
                not gaps & 2:
            encoded_heat = min(100, max(0, int(heat_number + 0.5)))
            if trace[offset + 2] != TRACE_MISSING and \
                    trace[offset + 2] != encoded_heat:
                trace[offset + 2] = encoded_heat
                changed = True
        elif gaps & 2:
            if trace[offset + 2] != TRACE_MISSING:
                trace[offset + 2] = TRACE_MISSING
                changed = True
        flow_number = _number(flow)
        if flow_number is not None and flow_number >= 0.0 and \
                not gaps & 4:
            encoded_flow = int(min(2.5, flow_number) * 100.0 + 0.5)
            if trace[offset + 3] != TRACE_MISSING and \
                    trace[offset + 3] != encoded_flow:
                trace[offset + 3] = encoded_flow
                changed = True
        elif gaps & 4:
            if trace[offset + 3] != TRACE_MISSING:
                trace[offset + 3] = TRACE_MISSING
                changed = True
        return changed

    @staticmethod
    def _set_pump_trace_sample(trace, elapsed_s, target_s, percent,
                               missing=False):
        if not isinstance(trace, bytearray) or target_s <= 0 or \
                elapsed_s < 0 or elapsed_s > target_s:
            return False
        index = min(TRACE_BINS - 1,
                    max(0, int(elapsed_s * (TRACE_BINS - 1) / target_s)))
        if _integer(percent) and 0 <= percent <= 100:
            value = percent
        else:
            value = TRACE_MISSING if missing else TRACE_UNOBSERVED
        if trace[index] == value:
            return False
        trace[index] = value
        return True

    @staticmethod
    def _set_pressure_trace_sample(trace, elapsed_s, target_s,
                                   pressure_millibar, valid=True):
        if not isinstance(trace, bytearray) or target_s <= 0 or \
                elapsed_s < 0 or elapsed_s > target_s:
            return False
        index = min(TRACE_BINS - 1,
                    max(0, int(elapsed_s * (TRACE_BINS - 1) / target_s)))
        if valid and _integer(pressure_millibar) and \
                0 <= pressure_millibar <= 16000:
            value = min(160, max(0, (pressure_millibar + 50) // 100))
        else:
            value = TRACE_PRESSURE_MISSING
        if trace[index] == value:
            return False
        trace[index] = value
        return True

    @staticmethod
    def _pressure_trace_index(elapsed_s, target_s):
        if target_s <= 0 or elapsed_s < 0 or elapsed_s > target_s:
            return None
        return min(TRACE_BINS - 1,
            max(0, int(elapsed_s * (TRACE_BINS - 1) / target_s)))


    def _finish_history_metrics(self):
        metrics = self._history_metrics
        if not isinstance(metrics, dict):
            return
        start_us = metrics.get("start_us")
        end_us = metrics.get("end_us")
        onset = metrics.get("onset_us")
        baseline = metrics.get("baseline_cg")
        duration_us = end_us - onset if _integer(end_us) and \
            _integer(onset) and onset <= end_us else None
        valid = not metrics.get("quality_bad") and \
            _integer(baseline) and _integer(metrics.get("delta_cg")) and \
            metrics.get("sample_at_us") is not None and onset is not None and \
            metrics.get("sample_at_us") >= onset and duration_us is not None and \
            duration_us > 0 and metrics["delta_cg"] >= 0
        metrics["total_duration_s"] = (end_us - start_us) / 1000000.0 \
            if _integer(end_us) and _integer(start_us) and end_us >= start_us else None
        metrics["coffee_duration_s"] = duration_us / 1000000.0 \
            if duration_us is not None else None
        metrics["average_flow_g_s"] = (metrics["delta_cg"] / 100.0) / \
            (duration_us / 1000000.0) if valid else None


    def _apply_selected_target_if_idle(self):
        if self.service is None or self._machine.get("timer_state") in \
                ("shot", "cleaning") or \
                self._live.get("shot_live_phase") == "machine":
            return
        target = _recipe_value(self._selected_recipe, "target_temperature_c")
        if target is None:
            self._target_apply_desired = None
            return
        key = (self._selected_recipe.get("id"),
               self._selected_recipe.get("revision"), target)
        self._target_apply_desired = key
        if self._target_apply_pending is not None or \
                key == self._target_apply_key or \
                key == self._target_apply_failed_key:
            return
        try:
            current = self.service.current()
            settings = current.get("settings")
            if not isinstance(settings, dict) or \
                    abs(float(settings.get("target_temperature_c")) - target) <= 0.05:
                self._target_apply_key = key
                self._target_apply_failed_key = None
                self._target_apply_error = None
                return
            self._target_apply_sequence += 1
            request_id = "%s-recipe-target-%d" % (
                self.runtime_id, self._target_apply_sequence)
            receipt = self.service.request_update(
                {"target_temperature_c": target}, current.get("revision", 0),
                request_id, runtime_id=self.runtime_id)
            job_id = receipt.get("config_job_id") if isinstance(receipt, dict) else None
            if _integer(job_id) and job_id > 0:
                self._target_apply_pending = {"key": key, "job_id": job_id}
            elif isinstance(receipt, dict) and receipt.get("state") in (
                    "completed", "saved"):
                self._target_apply_key = key
                self._target_apply_failed_key = None
                self._target_apply_error = None
            else:
                raise RuntimeError("recipe target update was not admitted")
        except Exception as exc:
            self._target_apply_failed_key = key
            self._target_apply_error = getattr(exc, "code", type(exc).__name__)

    def _advance_target_application(self):
        pending = self._target_apply_pending
        if pending is not None:
            try:
                result = self.service.job(pending["job_id"])
            except Exception as exc:
                result = {"state": "failed",
                          "error": getattr(exc, "code", type(exc).__name__)}
            state = result.get("state") if isinstance(result, dict) else None
            if state not in ("queued", "running"):
                self._target_apply_pending = None
                if state == "completed" and not result.get("target_mirror_error"):
                    self._target_apply_key = pending["key"]
                    self._target_apply_error = None
                    self._target_apply_failed_key = None
                else:
                    self._target_apply_failed_key = pending["key"]
                    self._target_apply_error = result.get(
                        "target_mirror_error") or result.get("error") or \
                        "recipe_target_update_failed"
        if self._target_apply_pending is None and \
                self._target_apply_desired != self._target_apply_key and \
                self._target_apply_desired != self._target_apply_failed_key:
            self._apply_selected_target_if_idle()

    def _apply_selected_target(self):
        self._target_apply_failed_key = None
        self._apply_selected_target_if_idle()

    def _enter_recipes(self):
        self._view_generation += 1
        self._view = "recipes"
        self._recipes = []
        self._recipe_offset = 0
        self._recipe_index = 0
        self._queue("recipes", "recipe_page", 0, 8, False,
                    scan="selected")

    def _enter_history(self):
        self._view_generation += 1
        self._review_details = False
        self._inspected_stage = None
        self._history_detail = None
        self._view = "history"
        self._history = []
        self._history_offset = 0
        self._history_index = 0
        self._history_count = None
        self._queue("history", "shot_page", 0, 8, index=0)

    def _enter_plan(self):
        recipe = self._read_selected_recipe() or self._selected_recipe
        self._plan_recipe = dict(recipe)
        self._plan_index = 0
        self._view_generation += 1
        self._query_error = None
        self._view = "plan"
        self._plan_needs_detail = recipe.get("profile_kind") == "stages"
        if self._plan_needs_detail:
            self._plan_pages = (("Loading plan", ()),)
            self._request_plan_detail()
            return
        plan = self.legacy_plan(recipe)
        stages = plan["stages"]
        finish = plan["finish"]
        overview = tuple((stage["name"], stage["target"]) for stage in stages)
        pages = [("", overview + (("Stop", finish),))]
        pages.extend((stage["name"], (("Target", stage["target"]),
                     ("Brew ref", plan["temperature"])) + stage["conditions"]) for stage in stages)
        self._plan_pages = tuple(pages)

    def legacy_plan(self, recipe):
        """Resolve the Victoria plan for the LCD and browser detail reader."""
        try:
            pump = self.transport.pump_strength_status()
        except Exception:
            pump = {}
        settings = pump.get("flow_settings") or {}
        control = getattr(self.service, "control", None)
        read_stop = getattr(control, "output_stop_snapshot", None)
        stop = read_stop(include_requests=False) if callable(read_stop) else {}
        target = _recipe_value(recipe, "target_temperature_c")
        if target is None or target <= 0:
            settings_snapshot = self.service.settings_snapshot() if self.service is not None else {}
            target = _recipe_value(settings_snapshot.get("settings"), "target_temperature_c")
        temperature = "%.1f C" % target if target is not None else "Machine target"
        strength = _recipe_value(recipe, "pump_strength_percent")
        if strength is None:
            strength = _number(pump.get("selected_percent"))
        drive = "%d%% drive" % strength if strength is not None else "Machine drive"
        max_pressure = _number(settings.get("max_pressure_mbar"))
        limit = "Up to %g bar" % (max_pressure / 1000) \
            if max_pressure is not None else "Machine setting"
        output = _recipe_value(recipe, "target_output_g")
        duration = _recipe_value(recipe, "target_time_s")
        finish = "%.1f g predicted" % output if output and output > 0 and \
            stop.get("enabled") is True else "Manual stop"
        stages = []
        if recipe.get("preinfusion_enabled") is True:
            fill = _recipe_value(recipe, "preinfusion_start_percent")
            charge = "%d%% drive" % fill if fill is not None else "Recipe drive"
            pressure = _recipe_value(recipe, "preinfusion_target_pressure_mbar")
            charge_exit = "%g bar pressure" % (pressure / 1000) \
                if pressure is not None else "Recipe pressure"
            timeout = _number(pump.get("preinfusion_pressure_timeout_s"))
            abort = (("Abort after", "%g s" % timeout),) if timeout else ()
            stages.append(("Preinfusion", charge,
                (("Pressure cap", limit), ("Advance", charge_exit)) + abort +
                (("Abort if", "Pressure unavailable"),)))
            pressurized_bloom = _recipe_value(
                recipe, "pressurized_bloom_duration_s")
            if pressurized_bloom is not None and pressurized_bloom > 0:
                pressure_hold_target = "%g bar" % (pressure / 1000) \
                    if pressure is not None else "Recipe pressure"
                stages.append(("Pressurized bloom", pressure_hold_target,
                    (("Hold for", "%g s" % pressurized_bloom),)))
            bloom = _recipe_value(recipe, "bloom_duration_s")
            stages.append(("Bloom", "Pump off",
                (("Advance", "%g s" % bloom if bloom is not None else "Recipe time"),)))
        if pump.get("flow_enabled") is True and output and output > 0 and duration and duration > 0:
            flow = "%.2f g/s" % (output / duration)
            handoff = _number(settings.get("handoff_pressure_mbar"))
            pressure_exit = "%g bar" % (handoff / 1000) \
                if handoff is not None else "Handoff pressure"
            stages.append(("Handoff", drive, (("Pressure cap", limit),
                ("Advance at", pressure_exit), ("or cup flow", flow))))
            model = "Calibrated" if pump.get("flow_model_flow_valid") is True \
                else "Calibration needed"
            stages.append(("Extraction", flow + " water",
                (("Pressure cap", limit), ("Pump model", model), ("Finish", finish))))
        else:
            stages.append(("Extraction", drive,
                (("Pressure cap", limit), ("Finish", finish))))
        return {"temperature": temperature, "finish": finish,
                "stages": [{"name": name, "target": target, "conditions": conditions}
                           for name, target, conditions in stages]}

    def _request_plan_detail(self):
        if self._view == "plan" and self._plan_needs_detail and self._query is None:
            self._plan_needs_detail = False
            if not self._queue("plan", "recipe_detail", self._plan_recipe["id"],
                               self._plan_recipe["revision"]):
                self._plan_pages = (("Plan unavailable", ()),)

    def _load_history_selection(self):
        if not self._history or not 0 <= self._history_index < len(self._history):
            return
        shot_id = self._history[self._history_index].get("id")
        self._history_detail = None
        self._history_trace = _empty_trace()
        self._history_pump_trace = _empty_pump_trace()
        self._history_pressure_trace = _empty_pressure_trace()
        self._history_weight_trace = _empty_pressure_trace()
        self._history_trace_revision += 1
        self._history_ready = False
        self._history_metrics = None
        self._queue("history_detail", "shot_detail", shot_id,
                    shot_id=shot_id,
                    target=self._trace_target(self._selected_recipe))

    def _move_recipe(self, delta):
        if self._query is not None:
            return
        target = self._recipe_index + delta
        if 0 <= target < len(self._recipes):
            self._recipe_index = target
            self._select_recipe_at(target)
            return
        if not self._recipes:
            return
        if delta > 0:
            if self._recipe_eof:
                offset, index = 0, 0
            else:
                offset, index = self._recipe_next_offset, 0
            scan = None
        elif self._recipe_offset > 0:
            offset, index = max(0, self._recipe_offset - 8), 7
            scan = None
        else:
            offset, index, scan = 0, 0, "last"
        self._recipes = []
        self._recipe_index = index
        self._queue("recipes", "recipe_page", offset, 8, False,
                    index=index, select_on_load=True, scan=scan)

    def _select_recipe_at(self, index):
        if not 0 <= index < len(self._recipes):
            return False
        recipe = self._recipes[index]
        return self._queue("select_recipe", "recipe_select", recipe.get("id"),
                           recipe.get("revision"), recipe=recipe)

    def _move_history(self, delta):
        if self._query is not None:
            return
        target = self._history_index + delta
        if 0 <= target < len(self._history):
            self._history_index = target
            self._load_history_selection()
            return
        if target >= len(self._history) and len(self._history) == 8:
            self._history_offset += 8
        elif target < 0 and self._history_offset > 0:
            self._history_offset = max(0, self._history_offset - 8)
        else:
            return
        self._history = []
        self._history_index = 0 if delta > 0 else 7
        self._queue("history", "shot_page", self._history_offset, 8,
                    index=self._history_index)

    def action(self, action, enabled=None, recipe_id=None, revision=None,
               pump_strength_percent=None, expected_shot_id=None,
               expected_idle_generation=None):
        self._sync_native()
        if action == "up" and self._view == "statistics" and \
                self._statistics_error:
            self._request_statistics_refresh("retry")
        elif action == "up" and self._view in ("standby", "ready"):
            values = self._native_model.get("values", {}) \
                if isinstance(self._native_model, dict) else {}
            if self._machine.get("steam_mode") is True or \
                    self._machine.get("timer_state") == "cleaning" or \
                    values.get("steam") == 1 or values.get("cleaning") == 1 or \
                    values.get("flushing") == 1 or \
                    self._view == "ready" and not self._ready:
                return False
            self._statistics_base_view = self._view
            self._view_generation += 1
            self._view = "statistics"
            now_us = self._now_utc_us()
            date = berlin_date_from_utc_us(now_us) if now_us is not None else None
            if not self._statistics_loaded or self._statistics_error or \
                    date is None or (date[0], date[1], date[2]) != \
                    self._statistics_day_key:
                self._request_statistics_refresh("screen-entry")
        elif action == "down" and self._view == "statistics":
            base = self._native_auto_view if self._native_auto_view in \
                ("standby", "ready") else self._statistics_base_view
            self._view = base
            self._view_generation += 1
            if self._query is not None and \
                    self._query.get("kind") == "statistics":
                scan = self._statistics_scan
                if scan is not None:
                    scan["cancelled"] = True
                    self._statistics_refresh_pending = True
        elif action == "right" and self._view == "ready" and self._machine_on:
            self._enter_history()
        elif action == "left" and self._view == "ready" and self._machine_on:
            self._enter_recipes()
        elif action == "down" and self._view == "ready" and self._machine_on:
            self._enter_plan()
        elif action in ("left", "right") and self._view == "plan":
            delta = 1 if action == "left" else -1
            self._plan_index = max(0, min(self._plan_index + delta, len(self._plan_pages) - 1))
        elif action == "up" and self._view == "recipes":
            self._move_recipe(-1)
        elif action == "down" and self._view == "recipes":
            self._move_recipe(1)
        elif action == "up" and self._view == "history":
            self._move_history(-1)
        elif action == "down" and self._view == "history":
            self._move_history(1)
        elif action == "details" and self._view in ("result", "history"):
            self._review_details = not self._review_details
        elif action == "center" or (self._view, action) in (
                ("recipes", "right"), ("history", "left"), ("plan", "up")):
            if self._machine_on and self._view != "brew":
                if self._native_model is not None and self._view == "result":
                    self._dismissed_result_start_us = self._native_model.get("start_us", 0)
                self._view = "ready"
                self._view_generation += 1
                self._pending_query = None
                if self._query is not None and self._query.get("kind") != "select_recipe":
                    self._query = None
        elif action == "select_recipe":
            if not isinstance(recipe_id, str) or not recipe_id or \
                    not _integer(revision) or revision <= 0:
                return False
            recipe = {"id": recipe_id, "revision": revision}
            if not self._queue("select_recipe", "recipe_select", recipe_id, revision,
                               recipe=recipe):
                return False
        elif action == "override":
            current_status = self.service.status() \
                if self.service is not None else {}
            current = current_status.get("enabled_preference",
                                         current_status.get("enabled", False))
            desired = not current if enabled is None else enabled
            if type(desired) is bool and self.service is not None:
                already_applied = desired == current and \
                    (not desired or current_status.get("enabled") is True)
                if already_applied:
                    self._last_action = "override_unchanged"
                    return True
                try:
                    self.service.set_enabled(desired)
                    self._last_action = "override_changed"
                except Exception as exc:
                    self._query_error = getattr(exc, "code", type(exc).__name__)
        elif action in ("pump_strength_override", "pump_strength_reset"):
            if not self._machine_on or self._view not in ("ready", "brew", "result"):
                return False
            shot_scope = isinstance(expected_shot_id, str) and \
                bool(expected_shot_id) and expected_idle_generation is None
            idle_scope = expected_shot_id is None and \
                type(expected_idle_generation) is int and \
                1 <= expected_idle_generation <= 0xffffffff
            if shot_scope == idle_scope:
                return False
            if action == "pump_strength_override":
                if type(pump_strength_percent) is not int or \
                        not 0 <= pump_strength_percent <= 100:
                    return False
                operation = getattr(self.transport,
                    "pump_strength_override", None)
                arguments = (pump_strength_percent,)
            else:
                operation = getattr(self.transport, "pump_strength_reset", None)
                arguments = ()
            if not callable(operation):
                return False
            try:
                operation(*arguments, expected_shot_id=expected_shot_id,
                          expected_idle_generation=expected_idle_generation)
                self._query_error = None
            except Exception as exc:
                self._query_error = getattr(exc, "code", type(exc).__name__)
                return False
        else:
            return False
        self._last_action = action
        self._publish_navigation()
        if callable(self.activity):
            try:
                self.activity()
            except Exception:
                pass
        return True

    def center_button(self, held_us):
        if self._sync_native() is None or self._power is None:
            return False
        if self._native_auto_view == "standby":
            on = True
        elif self._native_auto_view == "ready" and self._ready and held_us >= CENTER_HOLD_US:
            on = False
        else:
            return False
        try:
            self._power(on)
            self._power_error = None
        except Exception as exc:
            self._power_error = getattr(exc, "code", type(exc).__name__)
        return True

    def handle_touch(self, event):
        """Consume a complete native touch event from BrewTemperatureUI."""
        gesture = event.get("gesture")
        if gesture in ("right", "left", "up", "down"):
            return self.action(gesture)
        x, y = event.get("x"), event.get("y")
        if isinstance(x, bool) or not isinstance(x, int) or \
                isinstance(y, bool) or not isinstance(y, int):
            return False
        if y < 32 or self._view == "plan":
            if y < 32 and self._view in ("result", "history"):
                return self.action("details")
            return True
        if self._view == "history":
            nav = _display_dimensions.history_navigation()
            if abs(y - nav["y"]) <= nav["hit_radius"]:
                for action, center in (("up", nav["up_x"]), ("down", nav["down_x"])):
                    if abs(x - center) <= nav["hit_radius"]:
                        return self.action(action)
        if self._view in ("history", "result") and not self._review_details:
            left, span, center = _display_dimensions.review_stage_strip()
            if abs(y - center) <= 12 and left <= x <= left + span:
                task = self.snapshot()
                observed = int(1000 * (task.get("trace_observed_span_s") or 0))
                stage = None
                if observed:
                    # Inverse of coffee_chart_x, including subpixel stages that
                    # paint a one-pixel marker over the next interval.
                    def pixel(ms):
                        return left + (ms * span + observed // 2) // observed
                    for index, start, end, _ in _review_intervals(task):
                        if x == pixel(start) or pixel(start) < x < pixel(end):
                            stage = index
                            break
                self._inspected_stage = None if stage == self._inspected_stage else stage
                self._publish_navigation()
                return True
        if self._view == "ready":
            if y >= _display_dimensions.task_button_hit_top():
                return self.action("override")
            return True
        if self._view == "standby":
            return True
        if y >= _display_dimensions.task_button_hit_top():
            if x < _display_dimensions.WIDTH // 3:
                return self.action("up")
            if x > _display_dimensions.WIDTH * 2 // 3:
                return self.action("down")
            return self.action("center")
        return True

    def _consume_machine_samples(self, value, meta):
        shot_id = meta.get("shot_id")
        if shot_id != self._current_history_id(meta.get("kind", "")):
            return
        items = value.get("items")
        if not isinstance(items, list):
            self._query_error = "invalid_sample_page"
            return
        count = meta.get("count", 0) + len(items)
        if count > MAX_TRACE_SAMPLES:
            self._query_error = "trace_limit"
            self._history_trace = _empty_trace()
            self._history_pump_trace = _empty_pump_trace()
            self._history_pressure_trace = _empty_pressure_trace()
            self._history_trace_revision += 1
            self._history_ready = True
            return
        detail = self._history_detail
        target = self._history_page_target(items, "interval_end_us")
        start_us = detail.get("start_monotonic_us") if isinstance(detail, dict) else None
        plot_start_us = self._detail_plot_start(detail)
        end_us = detail.get("end_monotonic_us") if isinstance(detail, dict) else None
        trace = self._history_trace
        metrics = self._history_metrics
        for item in items:
            at_us = item.get("interval_end_us") if isinstance(item, dict) else None
            if not _integer(at_us) or not _integer(start_us) or at_us < start_us:
                continue
            if _integer(end_us) and at_us > end_us:
                continue
            relative = (at_us - plot_start_us) / 1000000.0
            pump_percent = item.get("pump_strength_percent")
            flags = item.get("quality_flags", 0)
            gaps = 3 if _integer(flags) and flags else 0
            self._set_trace_sample(trace, relative, target,
                item.get("temperature_mean_c"), item.get("heat_percent"),
                None, gaps)
            self._set_pump_trace_sample(self._history_pump_trace,
                relative, target, pump_percent, missing=True)
            if isinstance(metrics, dict) and _integer(flags) and flags == 0:
                temperature = _number(item.get("temperature_mean_c"))
                if temperature is not None and 0 <= temperature <= 150:
                    minimum = metrics.get("temperature_min_c")
                    maximum = metrics.get("temperature_max_c")
                    metrics["temperature_min_c"] = temperature if minimum is None else \
                        min(minimum, temperature)
                    metrics["temperature_max_c"] = temperature if maximum is None else \
                        max(maximum, temperature)
                heat = _number(item.get("heat_percent"))
                count_heat = item.get("heater_observations")
                if heat is not None and 0 <= heat <= 100 and \
                        _integer(count_heat) and count_heat > 0:
                    metrics["heat_sum"] += heat * count_heat
                    metrics["heat_observations"] += count_heat
        if items:
            self._history_trace_revision += 1
        offset = value.get("next_offset")
        eof = value.get("eof")
        if not _integer(offset) or type(eof) is not bool:
            self._query_error = "invalid_sample_page"
            return
        if not eof and items:
            kind = meta.get("kind", "history_samples")
            self._queue(kind, "shot_samples", shot_id, offset,
                SHOT_QUERY_LIMIT, shot_id=shot_id, offset=offset,
                count=count, target=target)
            return
        if self._detail_has_finishing_tail(detail):
            self._queue("history_thermal", "shot_recording_samples", shot_id,
                0, SHOT_QUERY_LIMIT, False, True, shot_id=shot_id,
                offset=0, count=0, target=target)
        else:
            self._queue("history_flow", "shot_scale_events", shot_id, 0,
                SHOT_QUERY_LIMIT, shot_id=shot_id, offset=0, count=0,
                target=target)

    def _consume_history_thermal(self, value, meta):
        shot_id = meta.get("shot_id")
        if shot_id != self._current_history_id("history_thermal"):
            return
        items = value.get("items")
        if not isinstance(items, list):
            self._query_error = "invalid_thermal_page"
            return
        count = meta.get("count", 0) + len(items)
        detail = self._history_detail
        recipe = detail.get("recipe") if isinstance(detail, dict) else None
        target = self._detail_trace_target(recipe, detail)
        start_us = detail.get("start_monotonic_us") if isinstance(detail, dict) else None
        machine_end_us = detail.get("end_monotonic_us") if isinstance(detail, dict) else None
        tail_end_us = detail.get("scale_tail_end_us") if isinstance(detail, dict) else None
        plot_start_us = self._detail_plot_start(detail)
        if count > MAX_TRACE_SAMPLES:
            self._query_error = "trace_limit"
        else:
            for row in items:
                if not isinstance(row, list) or len(row) < 9:
                    continue
                at_us = row[1]
                if not _integer(at_us) or not _integer(start_us) or \
                        not _integer(machine_end_us) or not _integer(tail_end_us) or \
                        at_us < start_us or at_us < machine_end_us or \
                        at_us > tail_end_us or not _integer(plot_start_us):
                    continue
                relative = (at_us - plot_start_us) / 1000000.0
                sensor = row[5]
                display_offset = row[6]
                temperature = (sensor - display_offset) / 1000.0 \
                    if _integer(sensor) and _integer(display_offset) else None
                heater = row[7] if _integer(row[7]) else row[8]
                heat = heater / 10.0 if _integer(heater) else None
                self._set_trace_sample(self._history_trace, relative, target,
                    temperature, heat, None)
            if items:
                self._history_trace_revision += 1
        offset = meta.get("offset", 0)
        result_offset = value.get("offset", offset)
        next_offset = value.get("next_offset")
        eof = value.get("eof")
        if not _integer(offset) or result_offset != offset or \
                not _integer(next_offset) or next_offset != offset + len(items) or \
                type(eof) is not bool or (not eof and not items):
            self._query_error = "invalid_thermal_page"
            return
        if not eof and items and count <= MAX_TRACE_SAMPLES:
            self._queue("history_thermal", "shot_recording_samples", shot_id,
                next_offset, SHOT_QUERY_LIMIT, False, True, shot_id=shot_id,
                offset=next_offset, count=count, target=target)
            return
        self._queue("history_flow", "shot_scale_events", shot_id, 0,
            SHOT_QUERY_LIMIT, shot_id=shot_id, offset=0, count=0,
            target=target)

    def _consume_flow_events(self, value, meta):
        shot_id = meta.get("shot_id")
        items = value.get("items")
        if shot_id != self._current_history_id("history_detail") or \
                not isinstance(items, list):
            return
        count = meta.get("count", 0) + len(items)
        if count > MAX_TRACE_SCALE_EVENTS:
            self._query_error = "trace_limit"
            self._history_trace = _empty_trace()
            self._history_pump_trace = _empty_pump_trace()
            self._history_pressure_trace = _empty_pressure_trace()
            self._history_trace_revision += 1
            self._history_ready = True
            return
        detail = self._history_detail
        target = self._history_page_target(items, "received_us")
        start_us = detail.get("start_monotonic_us") if isinstance(detail, dict) else None
        plot_start_us = self._detail_plot_start(detail)
        end_us = detail.get("end_monotonic_us") if isinstance(detail, dict) else None
        trace_end_us = self._detail_trace_end(detail)
        metrics = self._history_metrics
        for event in items:
            if not isinstance(event, dict):
                continue
            at_us = event.get("received_us")
            if not _integer(at_us) or not _integer(start_us) or at_us < start_us:
                continue
            if _integer(trace_end_us) and at_us > trace_end_us:
                continue
            flow = event.get("reported_flow_cg_s")
            flags = event.get("quality_flags", 0)
            is_sample = event.get("kind") == "sample"
            index = self._pressure_trace_index((at_us - plot_start_us) / 1000000.0, target)
            if index is not None and self._history_weight_trace[index] != 255:
                baseline, weight = detail.get("scale_baseline_weight_cg"), event.get("filtered_weight_cg")
                self._history_weight_trace[index] = (weight - baseline + 25) // 50 if (
                    is_sample and flags == 0 and _integer(weight) and _integer(baseline)
                    and 0 <= weight - baseline <= 12650) else 255
            if isinstance(metrics, dict) and \
                    (not _integer(end_us) or at_us <= end_us):
                reason = event.get("reason")
                if _integer(flags) and flags != 0 or reason in (
                        "tare_request", "tare_submitted", "tare_unknown",
                        "device_selection"):
                    metrics["quality_bad"] = True
                if is_sample and _integer(flags) and flags == 0 and \
                        _integer(metrics.get("baseline_cg")):
                    filtered = event.get("filtered_weight_cg")
                    if _integer(filtered):
                        metrics["delta_cg"] = filtered - metrics["baseline_cg"]
                        metrics["sample_at_us"] = at_us
            if not is_sample or not _integer(flags) or flags != 0:
                self._set_trace_sample(self._history_trace,
                    (at_us - plot_start_us) / 1000000.0, target, None, None,
                    None, 4)
                continue
            flow_number = _number(flow)
            if flow_number is None or flow_number < 0:
                self._set_trace_sample(self._history_trace,
                    (at_us - plot_start_us) / 1000000.0, target, None, None,
                    None, 4)
                continue
            self._set_trace_sample(self._history_trace,
                (at_us - plot_start_us) / 1000000.0, target, None, None,
                flow_number / 100.0)
        if items:
            self._history_trace_revision += 1
        offset = value.get("next_offset")
        eof = value.get("eof")
        if not _integer(offset) or type(eof) is not bool:
            self._query_error = "invalid_scale_page"
            return
        if not eof and items:
            self._queue("history_flow", "shot_scale_events", shot_id,
                offset, SHOT_QUERY_LIMIT, shot_id=shot_id, offset=offset,
                count=count, target=target)
            return
        self._queue("history_pressure", "shot_pressure_events", shot_id, 0,
            SHOT_QUERY_LIMIT, shot_id=shot_id, offset=0, count=0,
            target=target, generation=None)

    def _consume_pressure_events(self, value, meta):
        shot_id = meta.get("shot_id")
        items = value.get("items")
        if shot_id != self._current_history_id("history_detail") or \
                not isinstance(items, list):
            return
        count = meta.get("count", 0) + len(items)
        if count > MAX_TRACE_PRESSURE_EVENTS:
            self._query_error = "pressure_trace_limit"
            self._history_pressure_trace = _empty_pressure_trace()
            self._history_trace_revision += 1
            self._history_ready = True
            return
        detail = self._history_detail
        target = self._history_page_target(items, "received_us")
        start_us = detail.get("start_monotonic_us") if isinstance(detail, dict) else None
        plot_start_us = self._detail_plot_start(detail)
        end_us = self._detail_trace_end(detail)
        previous_generation = meta.get("generation")
        gap_pending = meta.get("gap_pending") is True
        gap_bin = meta.get("gap_bin")
        if not _integer(gap_bin):
            gap_bin = None
        elif meta.get("target") and meta["target"] < target:
            gap_bin = int(gap_bin * meta["target"] / target)
        for event in items:
            if not isinstance(event, dict):
                continue
            at_us = event.get("received_us")
            if not _integer(at_us) or not _integer(start_us) or at_us < start_us:
                continue
            if _integer(end_us) and at_us > end_us:
                continue
            relative = (at_us - plot_start_us) / 1000000.0
            generation = event.get("generation")
            if _integer(generation) and _integer(previous_generation) and \
                    generation != previous_generation:
                self._set_pressure_trace_sample(self._history_pressure_trace,
                    relative, target, None, False)
                gap_pending = True
                gap_bin = self._pressure_trace_index(relative, target)
            if _integer(generation):
                previous_generation = generation
            flags = event.get("quality_flags", 0)
            is_sample = event.get("kind") == "sample"
            valid = is_sample and _integer(flags) and flags == 0 and \
                event.get("pressure_valid") is True
            if not valid:
                first = event.get("loss_first_received_us")
                last = event.get("loss_last_received_us")
                if not _integer(first) or first < start_us:
                    first = at_us
                if not _integer(last) or last < first:
                    last = first
                self._set_pressure_trace_sample(self._history_pressure_trace,
                    (first - plot_start_us) / 1000000.0, target, None, False)
                gap_pending = True
                gap_bin = self._pressure_trace_index(
                    (first - plot_start_us) / 1000000.0, target)
                if last != first and (not _integer(end_us) or last <= end_us):
                    self._set_pressure_trace_sample(self._history_pressure_trace,
                        (last - plot_start_us) / 1000000.0, target, None, False)
                    gap_bin = self._pressure_trace_index(
                        (last - plot_start_us) / 1000000.0, target)
                continue
            pressure_mbar = event.get("filtered_pressure_millibar")
            if not event.get("has_filtered_pressure") or \
                    not _integer(pressure_mbar):
                self._set_pressure_trace_sample(self._history_pressure_trace,
                    relative, target, None, False)
                gap_pending = True
                gap_bin = self._pressure_trace_index(relative, target)
                continue
            pressure_bin = self._pressure_trace_index(relative, target)
            if gap_pending and pressure_bin == gap_bin:
                continue
            gap_pending = False
            gap_bin = None
            self._set_pressure_trace_sample(self._history_pressure_trace,
                relative, target, pressure_mbar, True)

        if items:
            self._history_trace_revision += 1
        offset = meta.get("offset", 0)
        result_offset = value.get("offset", offset)
        next_offset = value.get("next_offset")
        eof = value.get("eof")
        if not _integer(offset) or result_offset != offset or \
                not _integer(next_offset) or next_offset != offset + len(items) or \
                type(eof) is not bool or (not eof and not items):
            self._query_error = "invalid_pressure_page"
            self._history_ready = True
            return
        if not eof and items:
            self._queue("history_pressure", "shot_pressure_events", shot_id,
                next_offset, SHOT_QUERY_LIMIT, shot_id=shot_id, offset=next_offset,
                count=count, target=target, generation=previous_generation,
                gap_pending=gap_pending, gap_bin=gap_bin)
            return
        self._history_ready = True
        self._last_action = "history_loaded"
        self._finish_history_metrics()


    def snapshot(self, brew_state=None):
        status = brew_state if isinstance(brew_state, dict) else \
            (self.service.status() if self.service is not None else {})
        model = self._sync_native()
        if model is None:
            return {"runtime_id": self.runtime_id, "view": "standby",
                    "machine_on": False, "ready": False,
                    "error": "display_model_unavailable"}
        result = self._native_task_snapshot(model, status)
        if self._view not in ("recipes", "history"):
            return result
        self._acquire()
        try:
            history = self._view == "history"
            detail = self._history_detail if history else None
            recipe = dict(self._selected_recipe)
            if not history and 0 <= self._recipe_index < len(self._recipes):
                recipe = dict(self._recipes[self._recipe_index])
            if isinstance(detail, dict):
                recipe = dict(detail.get("recipe") or {})
            metric = (self._history_metrics or {}) if history else {}
            stats_ready = history and self._history_ready and self._query_error is None
            start = detail.get("start_monotonic_us") if isinstance(detail, dict) else None
            end = detail.get("end_monotonic_us") if isinstance(detail, dict) else None
            tail_end = detail.get("scale_tail_end_us") if isinstance(detail, dict) else None
            trace_end = metric.get("observed_us", self._detail_trace_end(detail))
            phase_end = metric.get("observed_us", end)
            requested = detail.get("requested_monotonic_us") if isinstance(detail, dict) else None
            plot_start = self._detail_plot_start(detail)
            normal_start = detail.get("normal_brew_start_us") if isinstance(detail, dict) else None
            bloom_start = detail.get("bloom_start_us") if isinstance(detail, dict) else None
            bloom_end = detail.get("bloom_end_us") if isinstance(detail, dict) else None
            def duration(begin, end):
                return (end - begin) / 1000000.0 if _integer(begin) and _integer(end) and end >= begin else None
            def offset(at):
                return duration(plot_start, at)
            preinfusion = recipe.get("preinfusion_enabled") is True
            result.update({
                "recipe": recipe,
                "stage_start_ms": detail.get("stage_start_ms", []) if detail else [],
                "stage_end_ms": detail.get("stage_end_ms", 0) if detail else 0,
                "recipes": [dict(item) for item in self._recipes] if not history else [],
                "history_items": [dict(item) for item in self._history] if history else [],
                "history_detail": dict(detail) if isinstance(detail, dict) else None,
                "history_loading": history and not self._history_ready,
                "yield_g": metric.get("yield_g"),
                "review_stop": metric.get("review_stop"),
                "total_duration_s": metric.get("total_duration_s"),
                "coffee_duration_s": metric.get("coffee_duration_s"),
                "average_flow_g_s": metric.get("average_flow_g_s"),
                "temperature_min_c": metric.get("temperature_min_c") if stats_ready else None,
                "temperature_max_c": metric.get("temperature_max_c") if stats_ready else None,
                "average_heat_percent": metric["heat_sum"] / metric["heat_observations"]
                    if stats_ready and metric.get("heat_observations", 0) > 0 else None,
                "trace": bytes(self._history_trace) if history else None,
                "pump_trace": bytes(self._history_pump_trace) if history else None,
                "pressure_trace": bytes(self._history_pressure_trace) if history else None,
                "weight_trace": bytes(self._history_weight_trace) if history else None,
                "trace_revision": self._history_trace_revision,
                "trace_target_s": metric.get("trace_target_s") or self._detail_trace_target(recipe, detail),
                "trace_observed_span_s": offset(trace_end),
                "shot_loading": False, "pump_start_s": offset(start),
                "preheat_time": duration(requested, start) if requested == plot_start else None,
                "preinfusion_time": duration(start, normal_start if _integer(normal_start) else phase_end) if preinfusion else None,
                "brewing_time": duration(normal_start if preinfusion else start, phase_end),
                "finishing_time": duration(end, tail_end)
                    if self._detail_has_finishing_tail(detail) else None,
                "preinfusion_enabled": preinfusion,
                "bloom_start_s": offset(bloom_start), "bloom_end_s": offset(bloom_end),
                "normal_brew_start_s": duration(start, normal_start), "normal_brew_start_us": normal_start,
                "preinfusion_failure_reason": detail.get("preinfusion_failure_reason") if isinstance(detail, dict) else None,
                "preinfusion_stop_request_failed": isinstance(detail, dict) and detail.get("preinfusion_stop_request_failed") is True,
            })
            return result
        finally:
            self._release()

    def status(self, packed_traces=False):
        """Return JSON-safe status unless its HTTP projector requests packed traces."""
        value = self.snapshot()
        if not packed_traces:
            if isinstance(value.get("trace"), bytes):
                value["trace"] = list(value["trace"])
            if isinstance(value.get("pump_trace"), bytes):
                value["pump_trace"] = list(value["pump_trace"])
            if isinstance(value.get("pressure_trace"), bytes):
                value["pressure_trace"] = list(value["pressure_trace"])
            if isinstance(value.get("target_pressure_trace"), bytes):
                value["target_pressure_trace"] = list(value["target_pressure_trace"])
            if isinstance(value.get("weight_trace"), bytes):
                value["weight_trace"] = list(value["weight_trace"])
        pump_status = getattr(self.transport, "pump_strength_status", None)
        if callable(pump_status):
            try:
                current = pump_status()
                if isinstance(current, dict):
                    current = dict(current)
                    reported = current.get("dimmer_level_percent")
                    reported_valid = current.get("dimmer_level_valid") is True and \
                        type(reported) is int and 0 <= reported <= 100
                    current["reported_level_valid"] = reported_valid
                    current["reported_level_percent"] = reported \
                        if reported_valid else None
                    value["pump_strength"] = current
                else:
                    value["pump_strength"] = None
            except Exception as exc:
                value["pump_strength"] = {
                    "worker_available": False,
                    "readiness": "unavailable",
                    "error": getattr(exc, "code", type(exc).__name__),
                }
        else:
            value["pump_strength"] = None
        return value

    def _reconcile_initial_selected_recipe(self):
        if self._selected_recipe_sync_done:
            return
        query = self._query
        if isinstance(query, dict) and query.get("kind") == "select_recipe":
            return
        try:
            status = self.transport.data_status()
        except Exception:
            return
        if not isinstance(status, dict) or \
                status.get("shot_store_state") != "ready":
            return
        try:
            recipe = self.transport.recipe_selected()
        except Exception:
            return
        if not isinstance(recipe, dict) or not isinstance(recipe.get("id"), str) or \
                not recipe.get("id"):
            return
        self._selected_recipe = dict(recipe)
        self._selected_recipe_sync_done = True

    def step(self):
        """Advance one native query job outside the render path."""
        self._sync_native()
        now_us = self._now_utc_us()
        self._update_statistics_calendar(now_us)
        self._poll_query()
        self._start_pending_query()
        self._start_pending_statistics(now_us)
        self._request_plan_detail()
        if self._view in ("brew", "result", "history") and self._query is None:
            owner = self._history_detail if self._view == "history" else self._native_model
            recipe = (owner or {}).get("recipe") or {}
            key = (recipe.get("id"), recipe.get("revision"))
            if recipe.get("profile_kind") == "stages" and key != self._shot_profile_key:
                self._shot_stage_names = ()
                if self._queue("shot_profile", "recipe_detail", *key):
                    self._shot_profile_key = key
        if not self._selected_recipe_sync_done:
            self._reconcile_initial_selected_recipe()
        self._advance_target_application()
        self._apply_selected_target_if_idle()
        self._publish_navigation()

    def next_deadline_ms(self):
        now_us = self._now_utc_us()
        deadline = self._statistics_next_midnight_us
        if now_us is None or deadline is None:
            return None
        return max(0, (deadline - now_us) // 1000)
