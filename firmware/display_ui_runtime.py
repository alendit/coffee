"""Persisted live layouts. Native code owns recurring model and frame work."""
import hashlib
import json
import os
import time

try:
    import _thread
except ImportError:
    _thread = None

try:
    import ubinascii
except ImportError:
    import binascii as ubinascii

try:
    from . import release_assets as _release_assets
    from . import display_ui as baseline_module
except ImportError:
    import release_assets as _release_assets
    import display_ui as baseline_module

try:
    from . import brew_temperature_display
except ImportError:
    import brew_temperature_display
try:
    from . import display_dimensions
except ImportError:
    import display_dimensions


MAX_SOURCE_BYTES = 20 * 1024
MAX_SOURCE_SLICE = 512
MAX_EDIT_CHUNK_BYTES = 1024
MAX_DISPLAY_UI_COMMANDS = 320
EDIT_ID_BYTES = 32
SHA256_HEX_BYTES = 64
STATE_SCHEMA = "coffee-display-ui-state-v1"


class DisplayUIError(Exception):
    def __init__(self, code, message):
        self.code = code
        self.message = message

    def __str__(self):
        return self.message


def _hex_identity(value, length):
    if not isinstance(value, str) or len(value) != length:
        return False
    for char in value:
        if char not in "0123456789abcdef":
            return False
    return True


def _sha256(value):
    return ubinascii.hexlify(hashlib.sha256(value).digest()).decode()


def _ticks_ms():
    if hasattr(time, "ticks_ms"):
        return time.ticks_ms()
    return int(time.monotonic() * 1000)


def _ticks_diff(later, earlier):
    if hasattr(time, "ticks_diff"):
        return time.ticks_diff(later, earlier)
    return later - earlier


def _baseline_file_path():
    module_path = getattr(baseline_module, "__file__", None)
    if isinstance(module_path, str) and module_path.endswith("display_ui.py"):
        return module_path
    runtime_path = globals().get("__file__", "display_ui_runtime.py")
    if isinstance(runtime_path, str) and "/" in runtime_path:
        return runtime_path.rsplit("/", 1)[0] + "/display_ui.py"
    return "display_ui.py"


class DisplayUIRuntime:
    """Own UI sources and publish copied frames from the dedicated compositor.

    Transfer mutations arrive through Workspace's single generic code worker;
    the lock serializes active-source swaps with frame publication.
    """

    def __init__(self, native, runtime_id, release_id, firmware_version,
                 wifi_provider=None, overlay_dir="/flash/user-ui",
                 baseline_path=None, clock_ms=None, snapshot_provider=None,
                 rotation_settings=None):
        if _thread is None:
            raise DisplayUIError("thread_unavailable",
                                 "display compositor requires thread support")
        self.native = native
        self.snapshot_provider = snapshot_provider or native.snapshot
        self.runtime_id = runtime_id
        self.release_id = release_id
        self.firmware_version = firmware_version
        self.wifi_provider = wifi_provider
        self.rotation_settings = rotation_settings
        self._clock_ms = clock_ms or _ticks_ms
        self.overlay_dir = overlay_dir.rstrip("/")
        self.baseline_path = baseline_path or _baseline_file_path()
        self._embedded_baseline = baseline_path is None and _release_assets.available()
        self._lock = _thread.allocate_lock()
        self._worker_started = False
        self._installed_geometry = None
        self._installed_settings = None
        self._worker_state = "stopped"
        self._worker_error = None
        self._last_error = None
        self._last_publish_tick = None
        self._last_gicar_bytes = None
        self._last_lcc_bytes = None
        self._gicar_activity_tick = None
        self._lcc_activity_tick = None
        self._session = None
        self._saved_source = None
        self._saved_revision = None
        self._active_source = "baseline"
        self._active_bytes = b""
        self._active_revision = ""
        self._baseline_compose = baseline_module.compose
        self._active_compose = self._baseline_compose
        self._active_generation = 1
        self._baseline_published = False
        self._marker_generation = 0
        self._marker_index = 0
        self._load_error = None
        self._load_state = "baseline"
        self._pending_saved_source = None
        self._pending_saved_revision = None
        self._pending_saved_transfer_id = None
        self._cleanup_error = None
        self._storage_error = None
        try:
            self._ensure_directory()
        except OSError as exc:
            self._storage_error = self._error_text(exc)
        self._baseline_bytes = self._read_baseline()
        self._baseline_revision = _sha256(self._baseline_bytes)
        self._active_bytes = self._baseline_bytes
        self._active_revision = self._baseline_revision
        self._load_saved_override()

    def _path(self, name):
        return self.overlay_dir + "/" + name

    def _exists(self, path):
        try:
            with open(path, "rb") as source:
                source.read(1)
            return True
        except OSError:
            return False

    def _ensure_directory(self):
        try:
            os.listdir(self.overlay_dir)
        except OSError:
            os.mkdir(self.overlay_dir)

    def _read_file(self, path, maximum=MAX_SOURCE_BYTES):
        with open(path, "rb") as source:
            value = source.read(maximum + 1)
        if len(value) > maximum:
            raise DisplayUIError("source_limit", "saved display source exceeds its limit")
        return value

    def _read_baseline(self):
        value = (_release_assets.source_bytes("display_ui.py", MAX_SOURCE_BYTES)
                 if self._embedded_baseline else self._read_file(self.baseline_path))
        if len(value) > MAX_SOURCE_BYTES:
            raise DisplayUIError("source_limit", "display baseline exceeds its limit")
        if not value:
            raise DisplayUIError("baseline_missing", "checked-in display baseline is empty")
        return value

    def _atomic_file(self, destination, value, replace=False):
        temporary = destination + ".tmp"
        if self._exists(temporary):
            os.remove(temporary)
        try:
            with open(temporary, "wb") as target:
                target.write(value)
                flush = getattr(target, "flush", None)
                if callable(flush):
                    flush()
            if self._read_file(temporary) != value:
                raise DisplayUIError("storage_verify", "display source verification failed")
            if self._exists(destination):
                if not replace:
                    existing = self._read_file(destination)
                    if existing == value:
                        os.remove(temporary)
                        return
                    raise DisplayUIError("source_collision", "display source identity already exists")
                os.remove(destination)
            os.rename(temporary, destination)
        except Exception:
            try:
                os.remove(temporary)
            except OSError:
                pass
            raise

    def _marker(self, index, strict_io=False):
        path = self._path("state%d.json" % index)
        try:
            raw = self._read_file(path, 1024)
            marker = json.loads(raw.decode())
            if not isinstance(marker, dict) or marker.get("schema") != STATE_SCHEMA:
                return None
            generation = marker.get("generation")
            if isinstance(generation, bool) or not isinstance(generation, int) or generation < 1:
                return None
            state = marker.get("state")
            if state not in ("baseline", "override"):
                return None
            if state == "override":
                filename = marker.get("filename")
                if not isinstance(filename, str) or not filename.startswith("source-") or \
                        not filename.endswith(".py") or "/" in filename or "\\" in filename:
                    return None
                if not _hex_identity(marker.get("transfer_id"), EDIT_ID_BYTES) or \
                        not _hex_identity(marker.get("sha256"), SHA256_HEX_BYTES):
                    return None
            return marker
        except OSError:
            if strict_io:
                raise
            return None
        except (ValueError, TypeError, UnicodeError):
            return None

    def _load_saved_override(self):
        markers = []
        for index in (0, 1):
            marker = self._marker(index)
            if marker is not None:
                markers.append((marker.get("generation"), index, marker))
        if not markers:
            return
        markers.sort(key=lambda entry: entry[0])
        generation, index, marker = markers[-1]
        self._marker_generation = generation
        self._marker_index = index
        if marker["state"] == "baseline":
            return
        try:
            saved = self._read_file(self._path(marker["filename"]))
            self._saved_source = saved
            self._saved_revision = _sha256(saved)
            if self._saved_revision != marker["sha256"]:
                raise DisplayUIError("saved_hash_mismatch", "saved UI source hash does not match")
            self._pending_saved_source = saved
            self._pending_saved_revision = self._saved_revision
            self._pending_saved_transfer_id = marker["transfer_id"]
            self._load_state = "pending"
        except BaseException as exc:
            self._load_error = self._error_text(exc)
            self._load_state = "failed"

    @staticmethod
    def _error_text(error):
        message = getattr(error, "message", None) or str(error) or type(error).__name__
        error_type = type(error).__name__
        if error_type not in str(message):
            message = "%s: %s" % (error_type, message)
        return str(message)[:160]

    def _indicator_values(self, snapshot, now):
        lcc_bytes = snapshot.get("lcc_bytes")
        gicar_bytes = snapshot.get("gicar_bytes")
        if self._last_lcc_bytes is None:
            self._last_lcc_bytes = lcc_bytes
        elif lcc_bytes != self._last_lcc_bytes:
            self._lcc_activity_tick = now
            self._last_lcc_bytes = lcc_bytes
        if self._last_gicar_bytes is None:
            self._last_gicar_bytes = gicar_bytes
        elif gicar_bytes != self._last_gicar_bytes:
            self._gicar_activity_tick = now
            self._last_gicar_bytes = gicar_bytes
        lcc_active = self._lcc_activity_tick is not None and \
            0 <= _ticks_diff(now, self._lcc_activity_tick) <= 5000
        gicar_active = self._gicar_activity_tick is not None and \
            0 <= _ticks_diff(now, self._gicar_activity_tick) <= 5000
        return lcc_active, gicar_active

    def _wifi_connected(self):
        try:
            return bool(self.wifi_provider()) if self.wifi_provider is not None else False
        except Exception:
            return False

    def _compose(self, compose, snapshot, now):
        lcc_active, gicar_active = self._indicator_values(snapshot, now)
        return compose(snapshot, self._wifi_connected(), lcc_active,
                       gicar_active, self.firmware_version)

    def _compose_routed(self, compose, snapshot, now):
        ui = snapshot.get("brew_temperature_ui")
        if isinstance(ui, dict) and ui.get("page") == "settings":
            lcc_active, gicar_active = self._indicator_values(snapshot, now)
            return brew_temperature_display.compose_settings(
                snapshot, self._wifi_connected(), lcc_active, gicar_active,
                self.firmware_version)
        return self._compose(compose, snapshot, now)

    def wake(self, seconds=10):
        return self.native.display_ui_wake(self.runtime_id, seconds)

    def rotation_status(self):
        if self.rotation_settings is None:
            raise DisplayUIError("display_settings_unavailable",
                                 "screen rotation settings are unavailable")
        return self.rotation_settings.display_rotation_status()

    def request_rotation(self, request_id, rotation, expected_revision,
                         runtime_id=None):
        if self.rotation_settings is None:
            raise DisplayUIError("display_settings_unavailable",
                                 "screen rotation settings are unavailable")
        return self.rotation_settings.display_rotation_request(
            request_id, rotation, expected_revision, runtime_id)

    def _prepare_source(self, source):
        if not isinstance(source, bytes) or not 1 <= len(source) <= MAX_SOURCE_BYTES:
            raise DisplayUIError("source_limit", "display source must be 1..20480 bytes")
        try:
            text = source.decode("utf-8")
        except UnicodeError:
            raise DisplayUIError("source_encoding", "display source must be UTF-8")
        namespace = {"__name__": "coffee_user_display_ui"}
        try:
            code = compile(text, "<display-ui>", "exec")
            exec(code, namespace, namespace)
        except BaseException as exc:
            raise DisplayUIError("source_execution_failed", type(exc).__name__)
        compose = namespace.get("compose")
        if not callable(compose):
            raise DisplayUIError("compose_missing", "display source must define compose()")
        try:
            snapshot = self.snapshot_provider()
            display_dimensions.configure_from_snapshot(snapshot)
            commands = compose(snapshot, self._wifi_connected(), False, False,
                               self.firmware_version)
        except BaseException as exc:
            raise DisplayUIError("compose_failed", type(exc).__name__)
        geometry = snapshot.get("display_geometry", {})
        geometry_generation = geometry.get("generation", 0) \
            if isinstance(geometry, dict) else 0
        if not self.native.display_ui_validate(commands, geometry_generation):
            raise DisplayUIError("native_validation", "native display rejected the command list")
        return compose, commands

    def refresh_baseline(self):
        """Reload an updated shipped composition without restarting the runtime."""
        if not hasattr(self, "_baseline_compose"):
            self._baseline_compose = baseline_module.compose
        source = self._read_baseline()
        revision = _sha256(source)
        if revision == self._baseline_revision:
            return False
        compose, _ = self._prepare_source(source)
        if not self._lock.acquire(0):
            raise DisplayUIError("busy", "display source is being switched")
        try:
            if revision == self._baseline_revision:
                return False
            self._baseline_bytes = source
            self._baseline_revision = revision
            self._baseline_compose = compose
            if self._active_source == "baseline":
                self._active_bytes = source
                self._active_revision = revision
                self._active_compose = compose
                self._active_generation += 1
                self._baseline_published = False
                self._last_error = None
            updated = True
        finally:
            self._lock.release()
        if updated:
            self._render_once()
        return updated

    def start(self):
        if self._worker_started:
            return self.status()
        self._worker_started = True
        self._worker_state = "native"
        self._render_once(baseline_only=True)
        if self._load_pending_override():
            self._render_once()
        return self.status()

    def _wait_state_lock(self):
        self._lock.acquire()

    def _load_pending_override(self):
        if not self._baseline_published or self._pending_saved_source is None or \
                not self._lock.acquire(0):
            return False
        try:
            source = self._pending_saved_source
            revision = self._pending_saved_revision
            if source is None:
                return False
            expected_generation = self._active_generation
            self._load_state = "loading"
        finally:
            self._lock.release()

        try:
            compose, _commands = self._prepare_source(source)
        except BaseException as exc:
            message = self._error_text(exc)
            self._wait_state_lock()
            try:
                if self._active_generation == expected_generation and \
                        self._pending_saved_source is source:
                    self._load_error = message
                    self._load_state = "failed"
                    self._pending_saved_source = None
                    self._pending_saved_revision = None
                    self._pending_saved_transfer_id = None
            finally:
                self._lock.release()
            return False

        self._wait_state_lock()
        try:
            if self._active_generation != expected_generation or \
                    self._pending_saved_source is not source:
                return False
            self._active_source = "override"
            self._active_bytes = source
            self._active_revision = revision
            self._active_compose = compose
            self._active_generation += 1
            self._load_error = None
            self._load_state = "active"
            self._pending_saved_source = None
            self._pending_saved_revision = None
            self._pending_saved_transfer_id = None
            return True
        finally:
            self._lock.release()

    def _render_once(self, baseline_only=False):
        """Install a retained layout on an edit or geometry/settings event."""
        self._lock.acquire()
        try:
            compose = getattr(self, "_baseline_compose", baseline_module.compose) \
                if baseline_only else self._active_compose
            generation = self._active_generation
            source_name = "baseline" if baseline_only else self._active_source
        finally:
            self._lock.release()
        try:
            snapshot = self.snapshot_provider()
            display_dimensions.configure_from_snapshot(snapshot)
            snapshot_tick = self._clock_ms()
            commands = self._compose_routed(compose, snapshot, snapshot_tick)
            self._lock.acquire()
            try:
                if generation != self._active_generation:
                    return False
                geometry = snapshot.get("display_geometry", {})
                geometry_generation = geometry.get("generation", 0) \
                    if isinstance(geometry, dict) else 0
                result = self.native.display_ui_publish(
                    commands, geometry_generation)
                self._installed_geometry = geometry_generation
                ui = snapshot.get("brew_temperature_ui", {})
                self._installed_settings = ui if ui.get("page") == "settings" else None
                self._last_publish_tick = self._clock_ms()
                self._last_error = None
                self._worker_error = None
                if source_name == "baseline":
                    self._baseline_published = True
                return result
            finally:
                self._lock.release()
        except BaseException as exc:
            message = self._error_text(exc)
            if self._lock.acquire(0):
                try:
                    self._last_error = message
                    self._worker_error = message
                finally:
                    self._lock.release()
            return False

    def service(self):
        """Called by the existing UI event owner, never by a frame timer."""
        snapshot = self.snapshot_provider()
        generation = snapshot.get("display_geometry", {}).get("generation", 0)
        ui = snapshot.get("brew_temperature_ui", {})
        settings = ui if ui.get("page") == "settings" else None
        if generation != self._installed_geometry or settings != self._installed_settings:
            self._render_once()
        if self._load_pending_override():
            self._render_once()

    def status(self):
        if not self._lock.acquire(0):
            return {"status": "busy", "runtime_id": self.runtime_id,
                    "worker_state": self._worker_state}
        try:
            active_source = self._active_source
            active_revision = self._active_revision
            baseline_revision = self._baseline_revision
            saved_revision = self._saved_revision
            saved_override = self._saved_source is not None
            load_error = self._load_error
            load_state = self._load_state
            last_error = self._last_error
            worker_error = self._worker_error
            worker_state = self._worker_state
            cleanup_error = self._cleanup_error
            storage_error = self._storage_error
        finally:
            self._lock.release()
        try:
            native_status = self.native.data_status()
        except Exception:
            native_status = {}
        try:
            rotation_status = self.rotation_status() \
                if self.rotation_settings is not None else None
        except Exception as exc:
            rotation_status = {"state": "unavailable",
                               "error": type(exc).__name__}
        return {
            "runtime_id": self.runtime_id,
            "release_id": self.release_id,
            "firmware_version": self.firmware_version,
            "worker_state": worker_state,
            "load_state": load_state,
            "active_source": active_source,
            "active_revision": active_revision,
            "baseline_revision": baseline_revision,
            "saved_revision": saved_revision,
            "saved_override": saved_override,
            "load_error": load_error,
            "last_error": last_error,
            "worker_error": worker_error,
            "native_available": bool(native_status.get("display_ui_available", 0)),
            "native_stale": bool(native_status.get("display_ui_stale", 1)),
            "native_generation": native_status.get("display_ui_generation", 0),
            "native_errors": native_status.get("display_ui_errors", 0),
            "native_command_count": native_status.get("display_ui_command_count", 0),
            "screen_rotation": rotation_status,
            "cleanup_error": cleanup_error,
            "storage_error": storage_error,
            "edit": self.edit_status(None, self.runtime_id),
        }

    def source(self, name, offset=0, limit=MAX_SOURCE_SLICE):
        if not self._lock.acquire(0):
            raise DisplayUIError("busy", "display source is being switched")
        try:
            if name == "baseline":
                source = self._baseline_bytes
            elif name == "active":
                source = self._active_bytes
            elif name == "saved":
                source = self._saved_source
            else:
                raise DisplayUIError(
                    "invalid_source", "source must be active, baseline, or saved")
        finally:
            self._lock.release()
        if source is None:
            return {"source": name, "revision": None, "offset": 0,
                    "next_offset": 0, "length": 0, "byte_count": 0,
                    "has_more": False, "text": ""}
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise DisplayUIError("invalid_offset", "source offset must be nonnegative")
        if isinstance(limit, bool) or not isinstance(limit, int) or limit <= 0:
            raise DisplayUIError("invalid_limit", "source slice length must be positive")
        limit = min(limit, MAX_SOURCE_SLICE)
        text = source.decode("utf-8")
        next_offset = min(len(text), offset + limit)
        return {"source": name, "revision": _sha256(source), "offset": offset,
                "next_offset": next_offset, "length": len(text),
                "byte_count": len(source), "has_more": next_offset < len(text),
                "text": text[offset:next_offset]}

    def _check_runtime(self, expected_runtime):
        if expected_runtime != self.runtime_id:
            raise DisplayUIError("stale_runtime", "display edit belongs to another runtime")

    def _check_revision(self, expected_revision):
        if expected_revision != self._active_revision:
            raise DisplayUIError("stale_revision", "active display source changed")

    def replace_begin(self, transfer_id, expected_runtime, expected_active_revision,
                      size_bytes, sha256):
        self._check_runtime(expected_runtime)
        if not _hex_identity(transfer_id, EDIT_ID_BYTES):
            raise DisplayUIError("invalid_transfer_id", "transfer id must be 32 lowercase hex digits")
        if not _hex_identity(sha256, SHA256_HEX_BYTES):
            raise DisplayUIError("invalid_sha256", "source SHA-256 must be 64 lowercase hex digits")
        if isinstance(size_bytes, bool) or not isinstance(size_bytes, int) or \
                not 1 <= size_bytes <= MAX_SOURCE_BYTES:
            raise DisplayUIError("source_limit", "display source must be 1..20480 bytes")
        self._check_revision(expected_active_revision)
        if self._session is not None:
            current = self._session
            if current["transfer_id"] == transfer_id and \
                    current["sha256"] == sha256 and current["size"] == size_bytes and \
                    current["expected_revision"] == expected_active_revision:
                return self.edit_status(transfer_id, expected_runtime)
            raise DisplayUIError("edit_busy", "another display source transfer is active")
        self._session = {"transfer_id": transfer_id, "sha256": sha256,
                         "size": size_bytes, "expected_revision": expected_active_revision,
                         "received": 0, "buffer": bytearray(size_bytes),
                         "preview_revision": None, "error": None}
        return self.edit_status(transfer_id, expected_runtime)

    def _require_session(self, transfer_id, expected_runtime):
        self._check_runtime(expected_runtime)
        if not _hex_identity(transfer_id, EDIT_ID_BYTES) or self._session is None or \
                self._session["transfer_id"] != transfer_id:
            raise DisplayUIError("transfer_not_found", "display source transfer is not active")
        return self._session

    def replace_write(self, transfer_id, expected_runtime, offset, chunk):
        session = self._require_session(transfer_id, expected_runtime)
        if isinstance(offset, bool) or not isinstance(offset, int) or offset != session["received"]:
            raise DisplayUIError("invalid_offset", "source chunks must continue at the acknowledged offset")
        if not isinstance(chunk, bytes) or not 1 <= len(chunk) <= MAX_EDIT_CHUNK_BYTES or \
                len(chunk) > session["size"] - offset:
            raise DisplayUIError("invalid_chunk", "source chunk must contain 1..1024 bytes")
        session["buffer"][offset:offset + len(chunk)] = chunk
        session["received"] += len(chunk)
        session["preview_revision"] = None
        session["error"] = None
        return self.edit_status(transfer_id, expected_runtime)

    def edit_status(self, transfer_id, expected_runtime):
        self._check_runtime(expected_runtime)
        session = self._session
        if session is None or (transfer_id is not None and
                               session["transfer_id"] != transfer_id):
            return {"state": "not_found", "transfer_id": transfer_id,
                    "runtime_id": self.runtime_id}
        return {"state": "receiving" if session["received"] < session["size"] else "complete",
                "transfer_id": session["transfer_id"], "runtime_id": self.runtime_id,
                "received_bytes": session["received"], "size_bytes": session["size"],
                "sha256": session["sha256"],
                "expected_active_revision": session["expected_revision"],
                "error": session["error"]}

    def _complete_source(self, session):
        if session["received"] != session["size"]:
            raise DisplayUIError("source_incomplete", "display source transfer is incomplete")
        source = bytes(session["buffer"])
        if _sha256(source) != session["sha256"]:
            raise DisplayUIError("sha256_mismatch", "display source hash does not match transfer")
        return source

    def replace_preview(self, transfer_id, expected_runtime,
                        expected_active_revision):
        session = self._require_session(transfer_id, expected_runtime)
        try:
            self._check_revision(expected_active_revision)
            if session["expected_revision"] != expected_active_revision:
                raise DisplayUIError("stale_revision", "transfer was based on another active source")
            source = self._complete_source(session)
            self._prepare_source(source)
            session["preview_revision"] = expected_active_revision
            session["error"] = None
            return {"valid": True, "transfer_id": transfer_id,
                    "source_revision": session["sha256"],
                    "active_revision": self._active_revision,
                    "persisted": False, "activated": False}
        except Exception as exc:
            session["error"] = self._error_text(exc)
            return {"valid": False, "transfer_id": transfer_id,
                    "active_revision": self._active_revision,
                    "error": session["error"], "persisted": False,
                    "activated": False}

    def _write_marker(self, state, filename=None, transfer_id=None, sha256=None):
        generation = self._marker_generation + 1
        index = 1 - self._marker_index
        marker = {"schema": STATE_SCHEMA, "generation": generation,
                  "state": state}
        if state == "override":
            marker.update({"filename": filename, "transfer_id": transfer_id,
                           "sha256": sha256})
        raw = (json.dumps(marker) + "\n").encode()
        destination = self._path("state%d.json" % index)
        self._atomic_file(destination, raw, replace=True)
        self._marker_generation = generation
        self._marker_index = index

    def replace_commit(self, transfer_id, expected_runtime,
                       expected_active_revision):
        session = self._require_session(transfer_id, expected_runtime)
        try:
            self._check_revision(expected_active_revision)
            if session["expected_revision"] != expected_active_revision:
                raise DisplayUIError("stale_revision", "transfer was based on another active source")
            source = self._complete_source(session)
            compose, commands = self._prepare_source(source)
            self._wait_state_lock()
            try:
                self._check_revision(expected_active_revision)
                if self._session is not session:
                    raise DisplayUIError("stale_transfer", "display transfer changed before commit")
                filename = "source-%s.py" % transfer_id
                source_path = self._path(filename)
                if self._exists(source_path):
                    existing = self._read_file(source_path)
                    if existing != source or _sha256(existing) != session["sha256"]:
                        raise DisplayUIError(
                            "transfer_exists", "transfer identity contains different saved source")
                else:
                    self._atomic_file(source_path, source)
                self._write_marker("override", filename, transfer_id, session["sha256"])
                self._active_source = "override"
                self._active_bytes = source
                self._active_revision = session["sha256"]
                self._active_compose = compose
                self._active_generation += 1
                self._saved_source = source
                self._saved_revision = session["sha256"]
                self._load_error = None
                self._load_state = "active"
                self._pending_saved_source = None
                self._pending_saved_revision = None
                self._pending_saved_transfer_id = None
                self._last_error = None
                self._session = None
                self._prune_sources()
            finally:
                self._lock.release()
            self._render_once()
            return {"committed": True, "active_source": "override",
                    "active_revision": self._active_revision,
                    "transfer_id": transfer_id, "persisted": True,
                    "cleanup_error": self._cleanup_error}
        except Exception as exc:
            session["error"] = self._error_text(exc)
            return {"committed": False, "transfer_id": transfer_id,
                    "active_revision": self._active_revision,
                    "error": session["error"], "persisted": False}

    def replace_abort(self, transfer_id, expected_runtime):
        session = self._require_session(transfer_id, expected_runtime)
        if not self._lock.acquire(0):
            raise DisplayUIError("busy", "display source is being switched")
        try:
            if self._session is not session:
                raise DisplayUIError("stale_transfer", "display transfer changed before abort")
            self._session = None
            self._prune_sources()
        finally:
            self._lock.release()
        return {"aborted": True, "transfer_id": session["transfer_id"],
                "active_revision": self._active_revision,
                "cleanup_error": self._cleanup_error}

    def _prune_sources(self):
        self._cleanup_error = None
        try:
            filenames = os.listdir(self.overlay_dir)
            keep = set()
            for index in (0, 1):
                marker_name = "state%d.json" % index
                if marker_name not in filenames:
                    continue
                marker = self._marker(index, strict_io=True)
                if marker is not None and marker.get("state") == "override":
                    keep.add(marker["filename"])
            if self._session is not None:
                keep.add("source-%s.py" % self._session["transfer_id"])
            for filename in filenames:
                if filename.startswith("source-") and filename.endswith(".py") and \
                        filename not in keep:
                    try:
                        os.remove(self._path(filename))
                    except OSError as exc:
                        self._cleanup_error = self._error_text(exc)
        except OSError as exc:
            self._cleanup_error = self._error_text(exc)

    def reset(self, expected_runtime, expected_active_revision):
        self._check_runtime(expected_runtime)
        self._check_revision(expected_active_revision)
        try:
            self._wait_state_lock()
            try:
                self._check_revision(expected_active_revision)
                self._write_marker("baseline")
                self._active_source = "baseline"
                self._active_bytes = self._baseline_bytes
                self._active_revision = self._baseline_revision
                self._active_compose = getattr(
                    self, "_baseline_compose", baseline_module.compose)
                self._active_generation += 1
                self._saved_source = None
                self._saved_revision = None
                self._load_error = None
                self._load_state = "baseline"
                self._pending_saved_source = None
                self._pending_saved_revision = None
                self._pending_saved_transfer_id = None
                self._last_error = None
                self._session = None
                self._prune_sources()
            finally:
                self._lock.release()
            self._render_once()
            return {"reset": True, "active_source": "baseline",
                    "active_revision": self._active_revision,
                    "saved_override": False, "cleanup_error": self._cleanup_error}
        except Exception as exc:
            return {"reset": False, "active_source": self._active_source,
                    "active_revision": self._active_revision,
                    "error": self._error_text(exc)}
