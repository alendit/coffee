"""Safe idle power-off policy for a specifically identified Shelly switch."""
try:
    import ujson as _json
except ImportError:
    import json as _json

try:
    import _thread
except ImportError:
    _thread = None

try:
    import socket as _socket
except ImportError:
    _socket = None

try:
    import time as _time
except ImportError:
    _time = None

try:
    from wake_service import parse_wake_url
except ImportError:
    from firmware.wake_service import parse_wake_url


POWER_VERSION = 1
POWER_VERSION_KEY = "pwr_cfg_ver"
POWER_BLOB_KEY = "pwr_cfg_blob"
POWER_BLOB_MAX_BYTES = 384
MIN_TIMEOUT_MINUTES = 1
MAX_TIMEOUT_MINUTES = 1440
MAX_INPUT_AGE_US = 500000
MAX_SWITCH_STATUS_AGE_US = 30000000
SWITCH_POLL_INTERVAL_MS = 5000
WORKER_INTERVAL_MS = 250
CUTOFF_PENDING_US = 1000000
MAX_RPC_RESPONSE_BYTES = 2048
TIMER_SHOT = 3
TIMER_LAST_SHOT = 4
TIMER_CLEANING = 5

DEFAULT_SETTINGS = {
    "enabled": True,
    "host": "",
    "expected_device_id": "",
    "no_shot_minutes": 60,
    "after_shot_minutes": 15,
    "revision": 1,
}


class MachinePowerError(Exception):
    def __init__(self, code):
        self.code = str(code)
        self.args = (self.code,)


def _integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _valid_device_id(value):
    if not isinstance(value, str) or not 8 <= len(value) <= 64:
        return False
    return all("a" <= char <= "z" or "A" <= char <= "Z" or
               "0" <= char <= "9" or char in "-_." for char in value)


def _parsed_host(host):
    if not isinstance(host, str) or not host or len(host) > 128 or \
            any(ord(char) <= 32 or ord(char) >= 127 for char in host):
        raise MachinePowerError("invalid_host")
    try:
        parsed = parse_wake_url("http://%s/" % host)
    except Exception:
        raise MachinePowerError("nonlocal_host")
    if parsed.get("target") != "/":
        raise MachinePowerError("invalid_host")
    return parsed


def _normalize_settings(value, allow_empty=True):
    if not isinstance(value, dict) or set(value) != set(DEFAULT_SETTINGS):
        raise MachinePowerError("invalid_settings")
    if type(value.get("enabled")) is not bool:
        raise MachinePowerError("invalid_settings")
    host = value.get("host")
    device_id = value.get("expected_device_id")
    if not isinstance(host, str) or not isinstance(device_id, str):
        raise MachinePowerError("invalid_settings")
    if bool(host) != bool(device_id):
        raise MachinePowerError("invalid_device_identity")
    if host:
        _parsed_host(host)
        if not _valid_device_id(device_id):
            raise MachinePowerError("invalid_device_identity")
    elif not allow_empty:
        raise MachinePowerError("invalid_device_identity")
    result = {"enabled": value["enabled"], "host": host,
              "expected_device_id": device_id}
    for name in ("no_shot_minutes", "after_shot_minutes"):
        minutes = value.get(name)
        if not _integer(minutes) or not MIN_TIMEOUT_MINUTES <= minutes <= \
                MAX_TIMEOUT_MINUTES:
            raise MachinePowerError("invalid_timeout")
        result[name] = minutes
    revision = value.get("revision")
    if not _integer(revision) or not 1 <= revision <= 0x7fffffff:
        raise MachinePowerError("invalid_revision")
    result["revision"] = revision
    return result


class MachinePowerSettingsStorage:
    """Versioned power settings stored in the existing coffee NVS namespace."""

    def __init__(self, nvs_factory=None):
        self._nvs_factory = nvs_factory

    def _new_handle(self):
        if self._nvs_factory is not None:
            return self._nvs_factory()
        import esp32
        return esp32.NVS("coffee")

    def load(self):
        try:
            handle = self._new_handle()
            version = handle.get_i32(POWER_VERSION_KEY)
            if version != POWER_VERSION:
                return {"state": "corrupt"}
            buffer = bytearray(POWER_BLOB_MAX_BYTES)
            length = handle.get_blob(POWER_BLOB_KEY, buffer)
            if not _integer(length) or not 1 <= length <= POWER_BLOB_MAX_BYTES:
                return {"state": "corrupt"}
            value = _json.loads(bytes(buffer[:length]).decode("utf-8"))
            settings = _normalize_settings(value)
            return {"state": "valid", "record": settings}
        except OSError:
            return {"state": "absent"}
        except Exception:
            return {"state": "corrupt"}

    def save(self, settings):
        normalized = _normalize_settings(settings)
        blob = _json.dumps(normalized).encode("utf-8")
        if not blob or len(blob) > POWER_BLOB_MAX_BYTES:
            raise MachinePowerError("storage_write_failed")
        try:
            handle = self._new_handle()
            handle.set_blob(POWER_BLOB_KEY, blob)
            handle.set_i32(POWER_VERSION_KEY, POWER_VERSION)
            handle.commit()
        except Exception:
            after = self.load()
            if after.get("state") != "valid" or \
                    after.get("record") != normalized:
                raise MachinePowerError("storage_write_failed")
        return {"state": "saved"}


def _ticks_ms(time_module=None):
    module = time_module or _time
    if module is None:
        return 0
    getter = getattr(module, "ticks_ms", None)
    if callable(getter):
        return getter()
    getter = getattr(module, "monotonic", None)
    if callable(getter):
        return int(getter() * 1000)
    return 0


def _ticks_diff(newer, older, time_module=None):
    module = time_module or _time
    diff = getattr(module, "ticks_diff", None) if module is not None else None
    return diff(newer, older) if callable(diff) else newer - older


def _rpc_json(socket_module, host, method, path, payload=None):
    """Perform one bounded local HTTP JSON request and close its socket."""
    if socket_module is None:
        raise MachinePowerError("network_unavailable")
    parsed = _parsed_host(host)
    client = None
    sent = False
    try:
        addresses = socket_module.getaddrinfo(
            parsed["host"], parsed["port"], 0, socket_module.SOCK_STREAM)
        if not addresses:
            raise MachinePowerError("host_unresolved")
        client = socket_module.socket()
        client.settimeout(2)
        client.connect(addresses[0][-1])
        header_host = parsed["host"]
        if ":" in header_host:
            header_host = "[%s]" % header_host
        if parsed["port"] != 80:
            header_host = "%s:%d" % (header_host, parsed["port"])
        body = b"" if payload is None else _json.dumps(payload).encode("utf-8")
        request = ["%s %s HTTP/1.1" % (method, path),
                   "Host: %s" % header_host,
                   "Accept: application/json", "Connection: close"]
        if payload is not None:
            request.extend(("Content-Type: application/json",
                            "Content-Length: %d" % len(body)))
        request_bytes = ("\r\n".join(request) + "\r\n\r\n").encode("ascii")
        client.sendall(request_bytes + body)
        sent = True
        response = bytearray()
        expected_length = None
        while len(response) <= MAX_RPC_RESPONSE_BYTES:
            header_end = response.find(b"\r\n\r\n")
            if header_end >= 0 and expected_length is None:
                header_text = bytes(response[:header_end]).decode("ascii", "ignore")
                for line in header_text.split("\r\n")[1:]:
                    if line.lower().startswith("content-length:"):
                        try:
                            expected_length = int(line.split(":", 1)[1].strip())
                        except Exception:
                            raise MachinePowerError("invalid_rpc_response")
                        if expected_length < 0 or expected_length > \
                                MAX_RPC_RESPONSE_BYTES:
                            raise MachinePowerError("invalid_rpc_response")
                        break
            if header_end >= 0 and expected_length is not None and \
                    len(response) >= header_end + 4 + expected_length:
                break
            chunk = client.recv(256)
            if not chunk:
                break
            response.extend(chunk)
        header_end = response.find(b"\r\n\r\n")
        if header_end < 0:
            raise MachinePowerError("invalid_rpc_response")
        header_text = bytes(response[:header_end]).decode("ascii", "ignore")
        first = header_text.split("\r\n", 1)[0].split()
        if len(first) < 2:
            raise MachinePowerError("invalid_rpc_response")
        try:
            status = int(first[1])
        except Exception:
            raise MachinePowerError("invalid_rpc_response")
        if status < 200 or status >= 300:
            raise MachinePowerError("shelly_http_%d" % status)
        body_start = header_end + 4
        body_end = body_start + expected_length if expected_length is not None \
            else len(response)
        if body_end > len(response) or body_end - body_start > \
                MAX_RPC_RESPONSE_BYTES:
            raise MachinePowerError("incomplete_rpc_response")
        return _json.loads(bytes(response[body_start:body_end]).decode("utf-8"))
    except MachinePowerError:
        raise
    except Exception:
        raise MachinePowerError("rpc_unknown" if sent else "rpc_failed")
    finally:
        if client is not None:
            try:
                client.close()
            except Exception:
                pass


class MachinePowerService:
    """Own session timing, native safety gates, Shelly RPC, and saved settings."""

    def __init__(self, runtime_id, machine_snapshot, manual_snapshot,
                 storage=None, thread_module=None, socket_module=None,
                 time_module=None):
        self.runtime_id = runtime_id
        self.machine_snapshot = machine_snapshot
        self.manual_snapshot = manual_snapshot
        self.storage = storage or MachinePowerSettingsStorage()
        self._thread = thread_module or _thread
        self._socket = socket_module or _socket
        self._time = time_module or _time
        self._lock = self._thread.allocate_lock() \
            if self._thread is not None else None
        loaded = self.storage.load()
        self._storage_state = loaded.get("state", "corrupt")
        self._settings = dict(DEFAULT_SETTINGS)
        if self._storage_state == "valid":
            self._settings = dict(loaded["record"])
        self._storage_error = "configuration_corrupt" \
            if self._storage_state == "corrupt" else None
        self._started = False
        self._worker_started = False
        self._worker_error = None
        self._worker_status = "idle"
        self._settings_busy = False
        self._requested_output = None
        self._activity_generation = 0
        self._seen_activity_generation = 0
        self._switch_output = None
        self._switch_status_us = None
        self._switch_poll_ms = None
        self._session_generation = 0
        self._session_start_us = None
        self._shot_seen = False
        self._shot_sequence = None
        self._last_interaction_us = None
        self._last_active = False
        self._last_gap_generation = None
        self._needs_rebaseline = True
        self._pending_deadline_us = None
        self._pending_signature = None
        self._blocking_reason = "not_configured"
        self._state = "not_configured"
        self._remaining_seconds = None
        self._last_error = None
        self._last_result = None
        self._reconcile_required = False
        self._last_interaction_source = None

    def _acquire(self):
        if self._lock is not None:
            self._lock.acquire()

    def _release(self):
        if self._lock is not None:
            self._lock.release()

    def start(self):
        self._acquire()
        try:
            self._started = True
        finally:
            self._release()
        return self._ensure_worker()

    def _configured(self, settings=None):
        value = settings or self._settings
        return bool(value.get("host") and value.get("expected_device_id"))

    def _ensure_worker(self):
        self._acquire()
        try:
            settings = dict(self._settings)
            if not self._started or \
                    (not settings["enabled"] and self._requested_output is None) or \
                    not self._configured(settings):
                if not settings["enabled"]:
                    self._state = "disabled"
                    self._blocking_reason = "disabled"
                elif not self._configured(settings):
                    self._state = "not_configured"
                    self._blocking_reason = "device_not_configured"
                self._pending_deadline_us = None
                return True
            if self._worker_started:
                return True
            if self._thread is None:
                self._worker_error = "worker_unavailable"
                self._state = "unavailable"
                self._blocking_reason = self._worker_error
                return False
            self._worker_started = True
            self._worker_status = "starting"
        finally:
            self._release()
        try:
            self._thread.start_new_thread(self._worker, ())
            return True
        except Exception:
            self._acquire()
            try:
                self._worker_started = False
                self._worker_error = "worker_unavailable"
                self._state = "unavailable"
                self._blocking_reason = self._worker_error
            finally:
                self._release()
            return False

    def configure(self, runtime_id, expected_revision, settings):
        if runtime_id != self.runtime_id:
            raise MachinePowerError("stale_runtime")
        if not _integer(expected_revision):
            raise MachinePowerError("invalid_revision")
        candidate = dict(settings) if isinstance(settings, dict) else None
        if candidate is None or set(candidate) != {
                "enabled", "host", "expected_device_id",
                "no_shot_minutes", "after_shot_minutes"}:
            raise MachinePowerError("invalid_settings")
        candidate["revision"] = expected_revision + 1
        if candidate["revision"] > 0x7fffffff:
            candidate["revision"] = 1
        candidate = _normalize_settings(candidate)
        self._acquire()
        try:
            if self._settings_busy or self._requested_output is not None:
                raise MachinePowerError("settings_busy")
            if expected_revision != self._settings["revision"]:
                raise MachinePowerError("stale_revision")
            old = dict(self._settings)
            self._settings_busy = True
        finally:
            self._release()
        try:
            self.storage.save(candidate)
        except Exception:
            self._acquire()
            try:
                self._settings_busy = False
            finally:
                self._release()
            raise
        self._acquire()
        try:
            if expected_revision != self._settings["revision"]:
                self._settings_busy = False
                raise MachinePowerError("stale_revision")
            identity_changed = old["host"] != candidate["host"] or \
                old["expected_device_id"] != candidate["expected_device_id"]
            self._settings = dict(candidate)
            self._storage_state = "valid"
            self._storage_error = None
            self._activity_generation += 1
            self._pending_deadline_us = None
            self._pending_signature = None
            if identity_changed:
                self._switch_output = None
                self._switch_status_us = None
                self._session_start_us = None
                self._shot_seen = False
                self._shot_sequence = None
                self._session_generation += 1
                self._needs_rebaseline = True
                self._switch_poll_ms = None
            if not candidate["enabled"]:
                self._state = "disabled"
                self._blocking_reason = "disabled"
            self._settings_busy = False
        finally:
            self._release()
        if not self._ensure_worker():
            raise MachinePowerError("worker_unavailable")
        return self.status()

    def note_interaction(self, runtime_id, source="ui"):
        if runtime_id != self.runtime_id:
            raise MachinePowerError("stale_runtime")
        self._acquire()
        try:
            was_pending = self._pending_deadline_us is not None
            self._activity_generation += 1
            self._pending_deadline_us = None
            self._pending_signature = None
            if was_pending:
                self._state = "waiting"
                self._blocking_reason = "activity_resumed"
            if isinstance(source, str) and source:
                self._last_interaction_source = source[:24]
        finally:
            self._release()
        return {"accepted": True}

    def request_switch(self, on):
        """Queue one explicit power command for the Shelly worker."""
        self._acquire()
        try:
            if not self._configured():
                raise MachinePowerError("device_not_configured")
            if not self._started or self._settings_busy or self._requested_output is not None:
                raise MachinePowerError("power_busy")
            self._requested_output = on
            self._activity_generation += 1
            self._pending_deadline_us = None
            self._pending_signature = None
        finally:
            self._release()
        if not self._ensure_worker():
            self._acquire()
            try:
                self._requested_output = None
            finally:
                self._release()
            raise MachinePowerError("worker_unavailable")

    def _set_block(self, reason, state="blocked"):
        self._acquire()
        try:
            self._set_block_locked(reason, state)
        finally:
            self._release()

    def _set_block_locked(self, reason, state="blocked"):
        self._pending_deadline_us = None
        self._pending_signature = None
        self._blocking_reason = reason
        self._state = state
        self._remaining_seconds = None

    def _block_and_rebaseline(self, reason):
        self._acquire()
        try:
            self._needs_rebaseline = True
            self._set_block_locked(reason)
        finally:
            self._release()

    def observe_switch_status(self, output, now_us, shot_sequence=None):
        self._acquire()
        try:
            self._observe_switch_status_locked(output, now_us, shot_sequence)
        finally:
            self._release()

    def _observe_switch_status_locked(self, output, now_us, shot_sequence=None):
        if type(output) is not bool or not _integer(now_us) or now_us < 0:
            self._switch_output = None
            self._switch_status_us = None
            self._needs_rebaseline = True
            self._reconcile_required = True
            self._set_block_locked("switch_status_unknown", "unknown")
            return
        previous = self._switch_output
        self._switch_status_us = now_us
        self._switch_output = output
        if not output:
            if previous is not False:
                self._session_generation += 1
            self._session_start_us = None
            self._shot_seen = False
            self._shot_sequence = None
            self._last_interaction_us = None
            self._last_active = False
            self._pending_deadline_us = None
            self._pending_signature = None
            self._blocking_reason = "switch_off"
            self._state = "off"
            self._remaining_seconds = None
            self._needs_rebaseline = True
            self._reconcile_required = False
            return
        if previous is not True or self._session_start_us is None or \
                self._reconcile_required:
            self._session_generation += 1
            self._session_start_us = now_us
            self._shot_seen = False
            self._shot_sequence = shot_sequence if _integer(shot_sequence) else None
            self._last_interaction_us = now_us
            self._last_active = False
            self._pending_deadline_us = None
            self._pending_signature = None
            self._needs_rebaseline = True
            self._reconcile_required = False

    def _manual_activity(self, manual):
        if not isinstance(manual, dict) or manual.get("available") is not True:
            return None, "manual_state_unknown"
        signals = manual.get("signals")
        heat = manual.get("heat")
        if not isinstance(signals, dict) or not isinstance(heat, dict):
            return None, "manual_state_unknown"
        active = False
        for value in signals.values():
            if not isinstance(value, dict) or value.get("uncertain") is True:
                return None, "manual_state_unknown"
            mode = value.get("mode")
            remaining = value.get("remaining_ms")
            if mode not in ("auto", "on", "off") or not _integer(remaining):
                return None, "manual_state_unknown"
            if mode != "auto" and remaining > 0:
                active = True
        if heat.get("uncertain") is True:
            return None, "manual_state_unknown"
        mode = heat.get("mode")
        remaining = heat.get("remaining_ms")
        if mode not in ("auto", "manual") or not _integer(remaining):
            return None, "manual_state_unknown"
        if mode == "manual" and remaining > 0:
            active = True
        return active, None

    @staticmethod
    def _fresh_input(snapshot, name, now_us):
        value = snapshot.get(name)
        return _integer(value) and value > 0 and value <= now_us and \
            now_us - value <= MAX_INPUT_AGE_US

    def _validated_input(self, snapshot):
        if not isinstance(snapshot, dict) or snapshot.get("ready") is not True:
            return None, "native_state_unavailable"
        now_us = snapshot.get("read_us")
        if not _integer(now_us) or now_us < 0:
            return None, "native_clock_unavailable"
        for name in ("gicar_known", "lcc_known", "timer_known",
                     "steam_mode_known"):
            if snapshot.get(name) is not True:
                return None, "native_state_unknown"
        if type(snapshot.get("steam_mode")) is not bool or \
                type(snapshot.get("brew_button")) is not bool or \
                type(snapshot.get("steam_button")) is not bool or \
                type(snapshot.get("hot_water_button")) is not bool:
            return None, "native_state_unknown"
        if not _integer(snapshot.get("timer_state")) or \
                not _integer(snapshot.get("shot_completed_sequence")) or \
                not _integer(snapshot.get("telemetry_gap_generation")):
            return None, "native_state_unknown"
        for name in ("last_gicar_rx_us", "last_lcc_rx_us",
                     "brew_button_rx_us", "steam_button_rx_us",
                     "hot_water_button_rx_us"):
            if not self._fresh_input(snapshot, name, now_us):
                return None, "native_telemetry_stale"
        return snapshot, None

    def observe(self, native, manual):
        """Advance the policy from one current native and manual snapshot."""
        self._acquire()
        try:
            return self._observe_locked(native, manual)
        finally:
            self._release()

    @staticmethod
    def _machine_in_use(snapshot, manual_active):
        return snapshot["timer_state"] in (TIMER_SHOT, TIMER_CLEANING) or \
            snapshot["brew_button"] or snapshot["steam_button"] or \
            snapshot["hot_water_button"] or snapshot["steam_mode"] or manual_active

    def _observe_locked(self, native, manual):
        snapshot, error = self._validated_input(native)
        if error is not None:
            self._needs_rebaseline = True
            self._set_block_locked(error)
            return False
        now_us = snapshot["read_us"]
        manual_active, manual_error = self._manual_activity(manual)
        if manual_error is not None:
            self._needs_rebaseline = True
            self._set_block_locked(manual_error)
            return False
        if self._switch_output is not True:
            self._set_block_locked("switch_state_unavailable")
            return False
        if self._switch_status_us is None or now_us < self._switch_status_us or \
                now_us - self._switch_status_us > MAX_SWITCH_STATUS_AGE_US:
            self._needs_rebaseline = True
            self._set_block_locked("switch_status_stale")
            return False
        gap_generation = snapshot["telemetry_gap_generation"]
        if self._last_gap_generation is not None and \
                gap_generation != self._last_gap_generation:
            self._needs_rebaseline = True
        self._last_gap_generation = gap_generation
        if self._needs_rebaseline or self._session_start_us is None:
            self._session_start_us = now_us
            self._last_interaction_us = now_us
            self._needs_rebaseline = False
        sequence = snapshot["shot_completed_sequence"]
        if self._shot_sequence is None:
            self._shot_sequence = sequence
        elif sequence != self._shot_sequence:
            self._shot_seen = True
            self._last_interaction_us = now_us
            self._shot_sequence = sequence
        timer_state = snapshot["timer_state"]
        if timer_state in (TIMER_SHOT, TIMER_LAST_SHOT):
            self._shot_seen = True
        active = self._machine_in_use(snapshot, manual_active)
        activity_changed = self._activity_generation != \
            self._seen_activity_generation
        if activity_changed:
            self._seen_activity_generation = self._activity_generation
            if self._shot_seen:
                self._last_interaction_us = now_us
        if active != self._last_active and self._shot_seen:
            self._last_interaction_us = now_us
        self._last_active = active
        if active:
            self._set_block_locked("machine_in_use")
            return False
        if self._settings_busy:
            self._set_block_locked("settings_busy")
            return False
        if not self._settings["enabled"]:
            self._set_block_locked("disabled", "disabled")
            return False
        if not self._configured():
            self._set_block_locked("device_not_configured", "not_configured")
            return False
        if self._switch_output is not True:
            self._set_block_locked("switch_state_unavailable")
            return False
        baseline = self._last_interaction_us if self._shot_seen else \
            self._session_start_us
        timeout_minutes = self._settings["after_shot_minutes"] \
            if self._shot_seen else self._settings["no_shot_minutes"]
        if not _integer(baseline) or now_us < baseline:
            self._session_start_us = now_us
            self._last_interaction_us = now_us
            self._set_block_locked("clock_rebased")
            return False
        timeout_us = timeout_minutes * 60000000
        elapsed_us = now_us - baseline
        self._remaining_seconds = max(0, (timeout_us - elapsed_us + 999999) //
                                      1000000)
        signature = (self._settings["revision"], self._activity_generation,
                     self._session_generation, gap_generation)
        if elapsed_us < timeout_us:
            self._pending_deadline_us = None
            self._pending_signature = None
            self._blocking_reason = "idle_timeout_remaining"
            self._state = "waiting"
            return False
        if self._pending_deadline_us is None or \
                self._pending_signature != signature:
            self._pending_deadline_us = now_us + CUTOFF_PENDING_US
            self._pending_signature = signature
            self._blocking_reason = "cutoff_pending"
            self._state = "pending"
            return False
        if now_us < self._pending_deadline_us:
            self._blocking_reason = "cutoff_pending"
            self._state = "pending"
            return False
        self._blocking_reason = "cutoff_ready"
        self._state = "cutoff_ready"
        return True

    def _device_status(self, settings):
        identity = _rpc_json(self._socket, settings["host"], "GET",
                             "/rpc/Shelly.GetDeviceInfo")
        if not isinstance(identity, dict) or \
                identity.get("id") != settings["expected_device_id"]:
            raise MachinePowerError("device_identity_mismatch")
        status = _rpc_json(self._socket, settings["host"], "GET",
                           "/rpc/Switch.GetStatus?id=0")
        if not isinstance(status, dict) or type(status.get("output")) is not bool:
            raise MachinePowerError("switch_status_invalid")
        return status["output"]

    def _read_providers(self):
        try:
            manual = self.manual_snapshot()
        except Exception:
            manual = None
        try:
            native = self.machine_snapshot()
        except Exception:
            native = None
        return native, manual

    def _record_rpc_error(self, error, reconcile=False):
        self._acquire()
        try:
            code = getattr(error, "code", "rpc_unknown")
            self._last_error = code
            self._switch_output = None
            self._switch_status_us = None
            self._needs_rebaseline = True
            self._reconcile_required = reconcile
            self._set_block_locked(code, "unknown")
        finally:
            self._release()

    def _refresh_switch(self, settings, native):
        now_us = native.get("read_us") if isinstance(native, dict) else None
        sequence = native.get("shot_completed_sequence") \
            if isinstance(native, dict) else None
        if not _integer(now_us):
            self._record_rpc_error(MachinePowerError("native_clock_unavailable"))
            return False
        try:
            output = self._device_status(settings)
        except Exception as exc:
            self._record_rpc_error(exc)
            return False
        self._acquire()
        try:
            self._last_error = None
        finally:
            self._release()
        self.observe_switch_status(output, now_us, sequence)
        return True

    def _perform_cutoff(self, settings, signature):
        native, manual = self._read_providers()
        if not isinstance(native, dict):
            self.observe(None, manual)
            return
        now_us = native.get("read_us")
        if not _integer(now_us) or not self._refresh_switch(settings, native):
            return
        native, manual = self._read_providers()
        if not isinstance(native, dict):
            self.observe(None, manual)
            return
        self._acquire()
        try:
            current = self._pending_signature == signature and \
                self._settings["revision"] == settings["revision"] == signature[0] and \
                not self._settings_busy and \
                self._activity_generation == signature[1] and \
                self._session_generation == signature[2]
            if not current:
                self._set_block_locked("cutoff_cancelled")
                return
        finally:
            self._release()
        ready = self.observe(native, manual)
        if not ready:
            return
        self._acquire()
        try:
            if self._pending_signature != signature or \
                    self._settings["revision"] != signature[0] or \
                    self._settings_busy or \
                    self._activity_generation != signature[1] or \
                    self._session_generation != signature[2]:
                self._set_block_locked("cutoff_cancelled")
                return
            if self._switch_output is not True:
                return
        finally:
            self._release()
        self._acquire()
        try:
            if self._pending_signature != signature or \
                    self._settings["revision"] != signature[0] or \
                    self._settings_busy or \
                    self._activity_generation != signature[1] or \
                    self._session_generation != signature[2]:
                self._set_block_locked("cutoff_cancelled")
                return
            settings = dict(self._settings)
        finally:
            self._release()
        self._set_switch(settings, False)

    def _perform_requested_switch(self, settings, on):
        try:
            output = self._device_status(settings)
        except Exception as exc:
            self._record_rpc_error(exc)
            return
        if output and not on:
            native, manual = self._read_providers()
            snapshot, error = self._validated_input(native)
            manual_active, manual_error = self._manual_activity(manual)
            if error or manual_error:
                self._set_block(error or manual_error)
                return
            if self._machine_in_use(snapshot, manual_active):
                self._set_block("machine_in_use")
                return
        self._set_switch(settings, on, output)

    def _set_switch(self, settings, on, output=None):
        error = None
        if output is not on:
            try:
                response = _rpc_json(self._socket, settings["host"], "POST",
                    "/rpc/Switch.Set", {"id": 0, "on": on})
                if not isinstance(response, dict) or \
                        type(response.get("was_on")) is not bool:
                    raise MachinePowerError("switch_set_response_invalid")
            except Exception as exc:
                error = exc
            output = None
        native_after, _manual_after = self._read_providers()
        try:
            if output is None:
                output = self._device_status(settings)
            after_us = native_after.get("read_us") \
                if isinstance(native_after, dict) else None
            if not _integer(after_us):
                raise MachinePowerError("native_clock_unavailable")
            self._acquire()
            try:
                self._observe_switch_status_locked(output, after_us,
                    native_after.get("shot_completed_sequence"))
                if output is on:
                    self._last_result = {"state": "completed"}
                    self._last_error = None
                else:
                    self._last_result = {"state": "reconciled_on" if output else
                                         "reconciled_off"}
                    self._last_error = getattr(error, "code", None)
                    self._reconcile_required = True
                    self._needs_rebaseline = True
                    self._session_start_us = after_us
                    self._last_interaction_us = after_us
                    self._shot_seen = False
                    self._shot_sequence = native_after.get(
                        "shot_completed_sequence")
                    self._set_block_locked("on_not_confirmed" if on else
                                           "off_not_confirmed", "unknown")
                self._pending_deadline_us = None
                self._pending_signature = None
            finally:
                self._release()
        except Exception as exc:
            self._record_rpc_error(exc, reconcile=True)
            self._acquire()
            try:
                self._last_result = {"state": "unknown"}
            finally:
                self._release()
            return
        if error is not None:
            self._acquire()
            try:
                self._last_error = getattr(error, "code", "rpc_unknown")
            finally:
                self._release()

    def _worker_step(self):
        self._acquire()
        try:
            settings = dict(self._settings)
            requested_output = self._requested_output
            last_switch_poll_ms = self._switch_poll_ms
            reconcile_required = self._reconcile_required
            if not self._started or \
                    (not settings["enabled"] and requested_output is None) or \
                    not self._configured(settings):
                return False
        finally:
            self._release()
        if requested_output is not None:
            try:
                self._perform_requested_switch(settings, requested_output)
            finally:
                self._acquire()
                try:
                    self._requested_output = None
                finally:
                    self._release()
            return True
        native, manual = self._read_providers()
        if not isinstance(native, dict) or not _integer(native.get("read_us")):
            self._block_and_rebaseline("native_state_unavailable")
            return True
        poll_ms = _ticks_ms(self._time)
        if last_switch_poll_ms is None or _ticks_diff(
                poll_ms, last_switch_poll_ms, self._time) >= \
                SWITCH_POLL_INTERVAL_MS or reconcile_required:
            self._acquire()
            try:
                self._switch_poll_ms = poll_ms
            finally:
                self._release()
            self._refresh_switch(settings, native)
            # Shelly RPC can wait for the socket timeout; refresh both local
            # owners afterward so the final gate uses the newest UART sample.
            native, manual = self._read_providers()
            if not isinstance(native, dict) or not _integer(native.get("read_us")):
                self._block_and_rebaseline("native_state_unavailable")
                return True
        ready = self.observe(native, manual)
        if not ready:
            self._acquire()
            try:
                self._worker_status = "running"
            finally:
                self._release()
            return True
        self._acquire()
        try:
            signature = self._pending_signature
        finally:
            self._release()
        if signature is not None:
            self._perform_cutoff(settings, signature)
        return True

    def _worker(self):
        while True:
            try:
                keep_running = self._worker_step()
            except Exception as exc:
                self._acquire()
                try:
                    self._worker_error = getattr(exc, "code", type(exc).__name__)
                    self._set_block_locked(self._worker_error, "unknown")
                finally:
                    self._release()
                keep_running = True
            if not keep_running:
                self._acquire()
                try:
                    if self._requested_output is None and \
                            not (self._started and self._settings["enabled"] and self._configured()):
                        self._worker_started = False
                        self._worker_status = "idle"
                        return
                finally:
                    self._release()
                continue
            sleep = getattr(self._time, "sleep_ms", None) \
                if self._time is not None else None
            try:
                sleep(WORKER_INTERVAL_MS) if callable(sleep) else \
                    self._time.sleep(WORKER_INTERVAL_MS / 1000.0)
            except Exception:
                break
        self._acquire()
        try:
            self._worker_started = False
            self._worker_status = "idle"
        finally:
            self._release()

    def status(self):
        self._acquire()
        try:
            settings = dict(self._settings)
            result = {
                "runtime_id": self.runtime_id,
                "configured": self._configured(settings),
                "enabled": settings["enabled"],
                "host": settings["host"],
                "expected_device_id": settings["expected_device_id"],
                "no_shot_minutes": settings["no_shot_minutes"],
                "after_shot_minutes": settings["after_shot_minutes"],
                "revision": settings["revision"],
                "settings_busy": self._settings_busy,
                "state": self._state,
                "blocking_reason": self._blocking_reason,
                "output": self._switch_output,
                "shot_seen": self._shot_seen,
                "remaining_seconds": self._remaining_seconds,
                "storage_state": self._storage_state,
                "storage_error": self._storage_error,
                "worker_status": self._worker_status,
                "worker_error": self._worker_error,
                "last_error": self._last_error,
                "last_result": None if self._last_result is None else
                    dict(self._last_result),
                "reconcile_required": self._reconcile_required,
            }
            return result
        finally:
            self._release()
