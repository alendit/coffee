"""Persistent display, graph, output-stop and target-flow preferences."""

try:
    from .brew_temperature_config import (
        BrewTemperatureError,
        BrewTemperatureStorageError,
        DEFAULT_DISPLAY_ROTATION,
        DEFAULT_GRAPH_MASK,
        DEFAULT_OUTPUT_STOP_SETTINGS,
        DEFAULT_TARGET_FLOW_SETTINGS,
        DISPLAY_ROTATION_COUNT,
        GRAPH_MASK_BITS,
        MAX_REQUESTS,
        MAX_TARGET_FLOW_SETTINGS_JOBS
    )
except ImportError:
    from brew_temperature_config import (
        BrewTemperatureError,
        BrewTemperatureStorageError,
        DEFAULT_DISPLAY_ROTATION,
        DEFAULT_GRAPH_MASK,
        DEFAULT_OUTPUT_STOP_SETTINGS,
        DEFAULT_TARGET_FLOW_SETTINGS,
        DISPLAY_ROTATION_COUNT,
        GRAPH_MASK_BITS,
        MAX_REQUESTS,
        MAX_TARGET_FLOW_SETTINGS_JOBS
    )
try:
    from .brew_temperature_storage import (
        NVSConfigStorage
    )
except ImportError:
    from brew_temperature_storage import (
        NVSConfigStorage
    )
try:
    from . import coffee_control_flow_settings as flow_settings
    from . import flow_learning
except ImportError:
    import coffee_control_flow_settings as flow_settings
    import flow_learning

class ControllerPreferences:
    def __init__(self, storage, transport, runtime_id, lock,
                 storage_worker_state):
        self.storage = storage
        self.transport = transport
        self.runtime_id = runtime_id
        self._lock = lock
        self.storage_worker_state = storage_worker_state
        self._output_stop_settings = dict(DEFAULT_OUTPUT_STOP_SETTINGS)
        self._output_stop_settings_state = "unavailable"
        self._output_stop_settings_error = None
        self._output_stop_pending = None
        self._output_stop_last_job = None
        self._next_output_stop_job_id = 1
        self._target_flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
        self._target_flow_learning_state = \
            flow_settings.default_target_flow_learning_state(
                self._target_flow_settings)
        self._target_flow_learning_archive = None
        self._target_flow_settings_state = "unavailable"
        self._target_flow_storage_state = "unavailable"
        self._target_flow_settings_error = None
        self._target_flow_revision = 0
        self._target_flow_pending_jobs = []
        self._target_flow_receipts = []
        self._next_target_flow_job_id = 1
        self._graph_mask = DEFAULT_GRAPH_MASK
        self._graph_mask_state = "unavailable"
        self._graph_mask_error = None
        self._graph_mask_revision = 0
        self._graph_mask_pending = None
        self._graph_mask_job = None
        self._next_graph_mask_job_id = 1
        self._display_rotation = DEFAULT_DISPLAY_ROTATION
        self._display_rotation_state = "unavailable"
        self._display_rotation_error = None
        self._display_rotation_revision = 0
        self._display_rotation_pending = None
        self._display_rotation_job = None
        self._next_display_rotation_job_id = 1
        self._display_rotation_apply_state = "unavailable"
        self._load_output_stop_settings()
        self._load_target_flow_settings()
        self._load_graph_mask()
        self._load_display_rotation()

    def _acquire(self):
        if self._lock is not None:
            self._lock.acquire()

    def _release(self):
        if self._lock is not None:
            self._lock.release()

    def bind_ui_wakeup(self, waiter):
        self.storage_worker_state.bind_ui_wakeup(waiter)

    def bind_asyncio_wake_main_task(self, callback):
        self.storage_worker_state.bind_asyncio_wake_main_task(callback)

    def _notify_preferences_changed(self):
        self.storage_worker_state.notify_completion()

    def has_pending_storage_work_locked(self):
        return self._output_stop_pending is not None or \
            bool(self._target_flow_pending_jobs) or \
            self._graph_mask_pending is not None or \
            self._display_rotation_pending is not None

    def display_rotation_status(self):
        result = self.display_rotation_snapshot()
        try:
            native = self.transport.snapshot()
            result["applied_rotation"] = native.get("display_rotation", 1)
            result["display_geometry"] = {
                "rotation": native.get("display_rotation", 1),
                "width": native.get("display_width", 320),
                "height": native.get("display_height", 240),
                "generation": native.get("display_geometry_generation", 0),
                "pending": native.get("display_rotation_pending", False),
                "error": native.get("display_rotation_error", 0),
            }
        except Exception as exc:
            result["apply_error"] = type(exc).__name__
        return result

    def display_rotation_request(self, request_id, rotation,
                                expected_revision, runtime_id=None):
        return self.submit_display_rotation_update(
            request_id, rotation, expected_revision, runtime_id)


    def _load_output_stop_settings(self):
        load = getattr(self.storage, "load_output_stop_settings", None)
        if not callable(load):
            self._output_stop_settings_state = "unavailable"
            self._output_stop_settings_error = "output_stop_storage_unavailable"
            return
        try:
            loaded = load()
        except Exception as exc:
            loaded = {"state": "unavailable", "error": type(exc).__name__}
        state = loaded.get("state") if isinstance(loaded, dict) else None
        if state == "absent":
            self._output_stop_settings = dict(DEFAULT_OUTPUT_STOP_SETTINGS)
            self._output_stop_settings_state = "default"
            self._output_stop_settings_error = None
            return
        if state == "valid":
            try:
                self._output_stop_settings = \
                    NVSConfigStorage._normalize_output_stop_settings(
                        loaded.get("settings"))
            except Exception as exc:
                self._output_stop_settings_state = "corrupt"
                self._output_stop_settings_error = type(exc).__name__
                return
            self._output_stop_settings_state = "valid"
            self._output_stop_settings_error = None
            return
        if state in ("corrupt", "unavailable"):
            self._output_stop_settings_state = state
            self._output_stop_settings_error = loaded.get("error", state)
            return
        self._output_stop_settings_state = "unavailable"
        self._output_stop_settings_error = "invalid_output_stop_storage_state"

    def _load_target_flow_settings(self):
        load = getattr(self.storage, "load_target_flow_settings", None)
        if not callable(load):
            self._target_flow_settings_state = "unavailable"
            self._target_flow_storage_state = "unavailable"
            self._target_flow_settings_error = \
                "target_flow_storage_unavailable"
            return
        try:
            loaded = load()
        except Exception as exc:
            loaded = {"state": "unavailable", "error": type(exc).__name__}
        state = loaded.get("state") if isinstance(loaded, dict) else None
        if state == "absent":
            self._target_flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
            self._target_flow_learning_state = \
                flow_settings.default_target_flow_learning_state(
                    self._target_flow_settings)
            self._target_flow_settings_state = "default"
            self._target_flow_storage_state = "absent"
            self._target_flow_settings_error = None
            return
        if state == "valid":
            try:
                self._target_flow_settings = \
                    flow_settings.normalize_target_flow_settings(
                        loaded.get("settings"))
                self._target_flow_learning_state = \
                    flow_settings.learning_state_for_settings(
                        loaded.get("learning_state"), self._target_flow_settings)
                self._target_flow_learning_archive = loaded.get("learning_archive")
            except Exception as exc:
                self._target_flow_settings_state = "corrupt"
                self._target_flow_storage_state = "corrupt"
                self._target_flow_settings_error = type(exc).__name__
                return
            self._target_flow_settings_state = "valid"
            self._target_flow_storage_state = "valid"
            self._target_flow_settings_error = None
            return
        if state in ("corrupt", "unavailable"):
            self._target_flow_settings = dict(DEFAULT_TARGET_FLOW_SETTINGS)
            self._target_flow_learning_state = \
                flow_settings.default_target_flow_learning_state(
                    self._target_flow_settings)
            self._target_flow_settings_state = state
            self._target_flow_storage_state = state
            self._target_flow_settings_error = loaded.get("error", state)
            return
        self._target_flow_settings_state = "unavailable"
        self._target_flow_storage_state = "unavailable"
        self._target_flow_settings_error = \
            "invalid_target_flow_storage_state"

    def target_flow_learning_archive(self):
        """Rare restore path; keep archive bytes out of routine snapshots."""
        return self._target_flow_learning_archive

    def target_flow_settings_snapshot(self):
        self._acquire()
        try:
            jobs = self._target_flow_pending_jobs + self._target_flow_receipts
            result = {"state": self._target_flow_settings_state,
                      "storage_state": self._target_flow_storage_state,
                      "settings": dict(self._target_flow_settings),
                      "learning_state": dict(self._target_flow_learning_state),
                      "revision": self._target_flow_revision,
                      "error": self._target_flow_settings_error,
                      "jobs": []}
            for job in jobs:
                item = {"job_id": job["job_id"],
                        "client_id": job["client_id"],
                        "request_id": job["request_id"],
                        "revision": job["revision"],
                        "state": job["state"]}
                if job.get("error"):
                    item["error"] = dict(job["error"])
                result["jobs"].append(item)
            return result
        finally:
            self._release()

    def submit_target_flow_settings(self, client_id, request_id, settings,
                                    revision, learning_state=None,
                                    learning_archive=None):
        """Queue one bounded target-flow NVS write on the storage owner."""
        if not isinstance(client_id, str) or not 1 <= len(client_id) <= 96 or \
                not isinstance(request_id, str) or \
                not 1 <= len(request_id) <= 96:
            raise BrewTemperatureError("invalid_request_id",
                                       "target-flow request id is invalid")
        try:
            candidate = flow_settings.normalize_target_flow_settings(
                settings)
            if learning_state is None:
                existing = self._target_flow_learning_state
                try:
                    learning_state = flow_settings.learning_state_for_settings(
                        existing, candidate)
                except (TypeError, ValueError):
                    learning_state = \
                        flow_settings.default_target_flow_learning_state(
                            candidate)
            else:
                learning_state = flow_settings.learning_state_for_settings(
                    learning_state, candidate)
            if learning_archive is None:
                learning_archive = flow_learning.encode(flow_learning.empty(candidate))
            flow_learning.decode(learning_archive, candidate)
        except Exception as exc:
            raise BrewTemperatureError("invalid_target_flow_settings", exc)
        if isinstance(revision, bool) or not isinstance(revision, int) or \
                revision < 0:
            raise BrewTemperatureError("invalid_target_flow_revision",
                                       "target-flow revision is invalid")
        if not callable(getattr(self.storage,
                                "save_target_flow_settings", None)):
            raise BrewTemperatureError("target_flow_storage_unavailable",
                                       "target-flow storage is unavailable")
        if self.storage_worker_state.error is not None:
            raise BrewTemperatureError("target_flow_storage_unavailable",
                                       "settings worker is unavailable")
        if self._target_flow_settings_state in ("corrupt", "unavailable"):
            raise BrewTemperatureError("target_flow_storage_unavailable",
                "saved target-flow settings cannot be safely replaced")
        release_token = False
        self._acquire()
        try:
            if len(self._target_flow_pending_jobs) >= \
                    MAX_TARGET_FLOW_SETTINGS_JOBS:
                raise BrewTemperatureError("target_flow_storage_busy",
                    "target-flow settings storage queue is full")
            job = {"job_id": self._next_target_flow_job_id,
                   "client_id": client_id, "request_id": request_id,
                   "revision": revision, "settings": candidate,
                   "learning_state": learning_state,
                   "learning_archive": learning_archive,
                   "state": "queued"}
            self._next_target_flow_job_id += 1
            self._target_flow_pending_jobs.append(job)
            self._target_flow_settings = dict(candidate)
            self._target_flow_learning_state = learning_state
            self._target_flow_learning_archive = learning_archive
            self._target_flow_revision = revision
            self._target_flow_settings_state = "pending"
            self._target_flow_settings_error = None
            self.storage_worker_state.mark_wakeup_locked()
            release_token = self.storage_worker_state.take_release_token_locked()
            receipt = {"job_id": job["job_id"], "state": "pending"}
        finally:
            try:
                self._release()
            finally:
                self.storage_worker_state.release_token(release_token)
        return receipt

    def output_stop_settings_snapshot(self):
        self._acquire()
        try:
            result = {"state": self._output_stop_settings_state,
                      "settings": dict(self._output_stop_settings),
                      "error": self._output_stop_settings_error}
            job = self._output_stop_last_job
            if job is not None:
                result["job"] = self._output_stop_job_receipt(job)
            return result
        finally:
            self._release()

    def _load_graph_mask(self):
        load = getattr(self.storage, "load_graph_mask", None)
        if not callable(load):
            self._graph_mask = DEFAULT_GRAPH_MASK
            self._graph_mask_state = "unsupported"
            self._graph_mask_error = None
            return
        try:
            loaded = load()
        except Exception as exc:
            loaded = {"state": "unavailable", "error": type(exc).__name__}
        state = loaded.get("state") if isinstance(loaded, dict) else None
        mask = loaded.get("mask") if isinstance(loaded, dict) else None
        if state in ("absent", "valid") and type(mask) is int and \
                0 <= mask <= GRAPH_MASK_BITS:
            self._graph_mask = mask
            self._graph_mask_state = state
            self._graph_mask_error = None
            return
        if state in ("corrupt", "unavailable"):
            self._graph_mask = DEFAULT_GRAPH_MASK
            self._graph_mask_state = state
            self._graph_mask_error = loaded.get("error", state)
            return
        self._graph_mask = DEFAULT_GRAPH_MASK
        self._graph_mask_state = "corrupt"
        self._graph_mask_error = "invalid_graph_mask_storage_state"

    def _load_display_rotation(self):
        load = getattr(self.storage, "load_display_rotation", None)
        if not callable(load):
            self._display_rotation = DEFAULT_DISPLAY_ROTATION
            self._display_rotation_state = "unsupported"
            return
        try:
            loaded = load()
        except Exception as exc:
            loaded = {"state": "unavailable", "error": type(exc).__name__}
        state = loaded.get("state") if isinstance(loaded, dict) else None
        rotation = loaded.get("rotation") if isinstance(loaded, dict) else None
        if state in ("absent", "valid") and type(rotation) is int and \
                0 <= rotation < DISPLAY_ROTATION_COUNT:
            self._display_rotation = rotation
            self._display_rotation_state = state
            self._display_rotation_error = None
            self._display_rotation_apply_state = "not_started"
            return
        if state in ("corrupt", "unavailable"):
            self._display_rotation = DEFAULT_DISPLAY_ROTATION
            self._display_rotation_state = state
            self._display_rotation_error = loaded.get("error", state)
            self._display_rotation_apply_state = "not_started"
            return
        self._display_rotation = DEFAULT_DISPLAY_ROTATION
        self._display_rotation_state = "corrupt"
        self._display_rotation_error = "invalid_display_rotation_storage_state"
        self._display_rotation_apply_state = "not_started"

    @staticmethod
    def _display_rotation_job_receipt(job, duplicate=False):
        if not isinstance(job, dict):
            return None
        receipt = {"job_id": job.get("job_id"),
                   "request_id": job.get("request_id"),
                   "state": job.get("state"),
                   "rotation": job.get("rotation"),
                   "expected_revision": job.get("expected_revision"),
                   "apply_state": job.get("apply_state")}
        if job.get("revision") is not None:
            receipt["revision"] = job["revision"]
        if duplicate:
            receipt["duplicate"] = True
        if job.get("error") is not None:
            receipt["error"] = dict(job["error"])
        return receipt

    def display_rotation_snapshot(self):
        self._acquire()
        try:
            result = {"rotation": self._display_rotation,
                      "revision": self._display_rotation_revision,
                      "state": self._display_rotation_state,
                      "error": self._display_rotation_error,
                      "apply_state": self._display_rotation_apply_state,
                      "runtime_id": self.runtime_id}
            receipt = self._display_rotation_job_receipt(
                self._display_rotation_job)
            if receipt is not None:
                result["job"] = receipt
            return result
        finally:
            self._release()

    def submit_display_rotation_update(self, request_id, rotation,
                                       expected_revision, runtime_id=None):
        if not isinstance(request_id, str) or not request_id or \
                len(request_id) > 64:
            raise BrewTemperatureError(
                "invalid_display_settings_request", "request_id is invalid")
        if isinstance(rotation, bool) or not isinstance(rotation, int) or \
                not 0 <= rotation < DISPLAY_ROTATION_COUNT:
            raise BrewTemperatureError(
                "invalid_display_rotation", "rotation must be an integer from 0 to 3")
        if isinstance(expected_revision, bool) or \
                not isinstance(expected_revision, int) or expected_revision < 0:
            raise BrewTemperatureError(
                "invalid_display_settings_revision", "expected_revision is invalid")
        if runtime_id != self.runtime_id:
            raise BrewTemperatureError(
                "stale_runtime", "request targets another runtime")
        if not callable(getattr(self.storage, "save_display_rotation", None)):
            raise BrewTemperatureError(
                "display_settings_storage_unavailable",
                "display settings storage is unavailable")
        if self.storage_worker_state.error is not None:
            raise BrewTemperatureError(
                "display_settings_worker_unavailable",
                "settings worker is unavailable")

        release_token = False
        self._acquire()
        try:
            previous = self._display_rotation_job
            fingerprint = (rotation, expected_revision, runtime_id)
            if previous is not None and previous.get("request_id") == request_id:
                if previous.get("fingerprint") != fingerprint:
                    raise BrewTemperatureError(
                        "display_settings_request_id_conflict",
                        "request_id was reused with another rotation")
                receipt = self._display_rotation_job_receipt(previous, duplicate=True)
            elif expected_revision != self._display_rotation_revision:
                raise BrewTemperatureError(
                    "stale_display_settings_revision",
                    "display settings changed; reload the saved rotation")
            elif self._display_rotation_pending is not None:
                raise BrewTemperatureError(
                    "display_settings_busy", "another display setting write is pending")
            elif rotation == self._display_rotation:
                job = {"job_id": None, "request_id": request_id,
                       "fingerprint": fingerprint, "rotation": rotation,
                       "expected_revision": expected_revision,
                       "state": "completed", "apply_state": self._display_rotation_apply_state}
                self._display_rotation_job = job
                receipt = self._display_rotation_job_receipt(job)
            else:
                job = {"job_id": self._next_display_rotation_job_id,
                       "request_id": request_id, "fingerprint": fingerprint,
                       "rotation": rotation,
                       "expected_revision": expected_revision,
                       "previous_rotation": self._display_rotation,
                       "previous_state": self._display_rotation_state,
                       "previous_error": self._display_rotation_error,
                       "state": "queued", "apply_state": "queued"}
                self._next_display_rotation_job_id += 1
                self._display_rotation_pending = job
                self._display_rotation_job = job
                self._display_rotation_state = "pending"
                self._display_rotation_error = None
                self._display_rotation_apply_state = "queued"
                self.storage_worker_state.mark_wakeup_locked()
                receipt = self._display_rotation_job_receipt(job)
        finally:
            release_token = self.storage_worker_state.take_release_token_locked()
            try:
                self._release()
            finally:
                self.storage_worker_state.release_token(release_token)
        return receipt

    def process_display_rotation_pending(self):
        """Persist one display preference on the existing storage worker."""
        if self._display_rotation_pending is None:
            return False
        self._acquire()
        try:
            job = self._display_rotation_pending
            if job is None or job.get("state") != "queued":
                return False
            job["state"] = "running"
            rotation = job["rotation"]
        finally:
            self._release()
        try:
            result = self.storage.save_display_rotation(rotation)
            if isinstance(result, dict) and result.get("state") == "unknown":
                state = "unknown"
                error = {"code": "display_rotation_outcome_unknown",
                         "message": str(result.get("error", "write outcome unknown"))[:120]}
                readback = result.get("readback")
            elif not isinstance(result, dict) or result.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "display_rotation_write_failed",
                    "display rotation write was not confirmed")
            else:
                state = "completed"
                error = None
                readback = None
        except BrewTemperatureStorageError as exc:
            state = "unknown" if exc.uncertain else "failed"
            error = {"code": exc.code, "message": str(exc)[:120]}
            readback = None
        except Exception as exc:
            state = "unknown"
            error = {"code": type(exc).__name__, "message": str(exc)[:120]}
            readback = None

        apply_state = "queued"
        if state == "completed":
            request = getattr(self.transport, "display_rotation_request", None)
            try:
                receipt = request(rotation) if callable(request) else None
                accepted = receipt is True or isinstance(receipt, dict) and \
                    receipt.get("accepted") is True
            except Exception:
                accepted = False
            apply_state = "queued" if accepted else "unavailable"

        self._acquire()
        try:
            if self._display_rotation_pending is job:
                self._display_rotation_pending = None
            job["state"] = state
            job["apply_state"] = apply_state
            if error is not None:
                job["error"] = error
                if state == "unknown":
                    observed_state = readback.get("state") \
                        if isinstance(readback, dict) else None
                    observed_rotation = readback.get("rotation") \
                        if isinstance(readback, dict) else None
                    if observed_state in ("absent", "valid", "corrupt") and \
                            type(observed_rotation) is int and \
                            0 <= observed_rotation < DISPLAY_ROTATION_COUNT:
                        if observed_rotation != self._display_rotation or \
                                observed_state != self._display_rotation_state:
                            self._display_rotation_revision += 1
                        self._display_rotation = observed_rotation
                        self._display_rotation_state = observed_state
                        self._display_rotation_error = readback.get("error")
                    else:
                        self._display_rotation_state = "unknown"
                        self._display_rotation_error = error["code"]
                else:
                    self._display_rotation_state = job["previous_state"]
                    self._display_rotation_error = error["code"]
                    self._display_rotation_apply_state = "unchanged"
            else:
                self._display_rotation = rotation
                self._display_rotation_revision += 1
                self._display_rotation_state = "valid"
                self._display_rotation_error = None
                self._display_rotation_apply_state = apply_state
                job["revision"] = self._display_rotation_revision
        finally:
            self._release()
        return True

    @staticmethod
    def _graph_mask_job_receipt(job, duplicate=False):
        if not isinstance(job, dict):
            return None
        receipt = {"job_id": job.get("job_id"),
                   "request_id": job.get("request_id"),
                   "state": job.get("state"),
                   "mask": job.get("mask"),
                   "expected_revision": job.get("expected_revision")}
        if job.get("revision") is not None:
            receipt["revision"] = job["revision"]
        if duplicate:
            receipt["duplicate"] = True
        if job.get("error") is not None:
            receipt["error"] = job["error"]
        return receipt

    def _graph_settings_snapshot_locked(self):
        result = {"mask": self._graph_mask,
                  "revision": self._graph_mask_revision,
                  "state": self._graph_mask_state,
                  "error": self._graph_mask_error,
                  "runtime_id": self.runtime_id}
        receipt = self._graph_mask_job_receipt(self._graph_mask_job)
        if receipt is not None:
            result["job"] = receipt
        return result

    def graph_settings_snapshot(self):
        self._acquire()
        try:
            return self._graph_settings_snapshot_locked()
        finally:
            self._release()

    def submit_graph_mask_update(self, request_id, mask, expected_revision,
                                 runtime_id=None):
        if not isinstance(request_id, str) or not request_id or \
                len(request_id) > 64:
            raise BrewTemperatureError(
                "invalid_graph_settings_request", "request_id is invalid")
        if isinstance(mask, bool) or not isinstance(mask, int) or \
                not 0 <= mask <= GRAPH_MASK_BITS:
            raise BrewTemperatureError(
                "invalid_graph_mask", "graph mask must be an integer from 0 to 31")
        if isinstance(expected_revision, bool) or \
                not isinstance(expected_revision, int) or expected_revision < 0:
            raise BrewTemperatureError(
                "invalid_graph_settings_revision", "expected_revision is invalid")
        if runtime_id != self.runtime_id:
            raise BrewTemperatureError(
                "stale_runtime", "request targets another runtime")
        if not callable(getattr(self.storage, "save_graph_mask", None)):
            raise BrewTemperatureError(
                "graph_settings_storage_unavailable",
                "graph settings storage is unavailable")
        if self.storage_worker_state.error is not None:
            raise BrewTemperatureError(
                "graph_settings_worker_unavailable",
                "settings worker is unavailable")

        receipt = None
        release_token = False
        self._acquire()
        try:
            previous = self._graph_mask_job
            fingerprint = (mask, expected_revision, runtime_id)
            if previous is not None and previous.get("request_id") == request_id:
                if previous.get("fingerprint") != fingerprint:
                    raise BrewTemperatureError(
                        "graph_settings_request_id_conflict",
                        "request_id was reused with another graph mask")
                receipt = self._graph_mask_job_receipt(previous, duplicate=True)
            elif expected_revision != self._graph_mask_revision:
                raise BrewTemperatureError(
                    "stale_graph_settings_revision",
                    "graph settings changed; reload the committed mask")
            elif self._graph_mask_pending is not None:
                raise BrewTemperatureError(
                    "graph_settings_busy", "another graph mask write is pending")
            elif mask == self._graph_mask:
                job = {"job_id": None, "request_id": request_id,
                       "fingerprint": fingerprint, "mask": mask,
                       "expected_revision": expected_revision,
                       "state": "completed"}
                self._graph_mask_job = job
                receipt = self._graph_mask_job_receipt(job)
            else:
                job_id = self._next_graph_mask_job_id
                self._next_graph_mask_job_id += 1
                job = {"job_id": job_id, "request_id": request_id,
                       "fingerprint": fingerprint, "mask": mask,
                       "expected_revision": expected_revision,
                       "previous_mask": self._graph_mask,
                       "previous_state": self._graph_mask_state,
                       "previous_error": self._graph_mask_error,
                       "state": "queued"}
                self._graph_mask_pending = job
                self._graph_mask_job = job
                self._graph_mask_state = "pending"
                self._graph_mask_error = None
                self.storage_worker_state.mark_wakeup_locked()
                receipt = self._graph_mask_job_receipt(job)
        finally:
            release_token = self.storage_worker_state.take_release_token_locked()
            try:
                self._release()
            finally:
                self.storage_worker_state.release_token(release_token)
        return receipt

    def process_graph_mask_pending(self):
        """Run one graph-mask NVS write on the existing storage worker."""
        if self._graph_mask_pending is None:
            return False
        self._acquire()
        try:
            job = self._graph_mask_pending
            if job is None or job.get("state") != "queued":
                return False
            job["state"] = "running"
            mask = job["mask"]
        finally:
            self._release()
        try:
            result = self.storage.save_graph_mask(mask)
            if isinstance(result, dict) and result.get("state") == "unknown":
                state = "unknown"
                error = {"code": "graph_mask_outcome_unknown",
                         "message": str(result.get("error", "write outcome unknown"))[:120]}
                readback = result.get("readback")
            elif not isinstance(result, dict) or result.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "graph_mask_write_failed", "graph mask write was not confirmed")
            else:
                state = "completed"
                error = None
                readback = None
        except BrewTemperatureStorageError as exc:
            state = "unknown" if exc.uncertain else "failed"
            error = {"code": exc.code, "message": str(exc)[:120]}
            readback = None
        except Exception as exc:
            state = "unknown"
            error = {"code": type(exc).__name__, "message": str(exc)[:120]}
            readback = None
        self._acquire()
        try:
            if self._graph_mask_pending is job:
                self._graph_mask_pending = None
            job["state"] = state
            if error is not None:
                job["error"] = error
                if state == "unknown":
                    observed_state = readback.get("state") \
                        if isinstance(readback, dict) else None
                    if observed_state in ("absent", "valid", "corrupt"):
                        observed_mask = readback.get("mask", DEFAULT_GRAPH_MASK)
                        if type(observed_mask) is not int or not \
                                0 <= observed_mask <= GRAPH_MASK_BITS:
                            observed_state = "corrupt"
                            observed_mask = DEFAULT_GRAPH_MASK
                        if observed_mask != self._graph_mask or \
                                observed_state != self._graph_mask_state:
                            self._graph_mask_revision += 1
                        self._graph_mask = observed_mask
                        self._graph_mask_state = observed_state
                        self._graph_mask_error = readback.get("error")
                    else:
                        self._graph_mask_state = "unknown"
                        self._graph_mask_error = error["code"]
                else:
                    self._graph_mask_state = job["previous_state"]
                    self._graph_mask_error = error["code"]
            else:
                self._graph_mask = mask
                self._graph_mask_revision += 1
                self._graph_mask_state = "valid"
                self._graph_mask_error = None
                job["revision"] = self._graph_mask_revision
        finally:
            self._release()
        self._notify_preferences_changed()
        return True

    @staticmethod
    def _output_stop_job_receipt(job):
        receipt = {"job_id": job["job_id"],
                   "request_id": job["request_id"],
                   "state": job["state"]}
        if job.get("error"):
            receipt["error"] = dict(job["error"])
        return receipt

    def submit_output_stop_settings(self, request_id, settings, token,
                                    completion):
        """Queue one bounded stop-settings write on the existing storage owner."""
        if not isinstance(request_id, str) or not 1 <= len(request_id) <= 96:
            raise BrewTemperatureError("invalid_request_id",
                                       "output-stop request id is invalid")
        if not callable(completion):
            raise BrewTemperatureError("output_stop_storage_unavailable",
                                       "output-stop completion owner is unavailable")
        try:
            candidate = NVSConfigStorage._normalize_output_stop_settings(settings)
        except Exception as exc:
            raise BrewTemperatureError("invalid_output_stop_settings", exc)
        if not callable(getattr(self.storage, "save_output_stop_settings", None)):
            raise BrewTemperatureError("output_stop_storage_unavailable",
                                       "output-stop storage is unavailable")
        if self.storage_worker_state.error is not None:
            raise BrewTemperatureError("output_stop_storage_unavailable",
                                       "settings worker is unavailable")
        fingerprint = (candidate["enabled"], candidate["runout_cg"],
                       candidate["delay_ms"])
        release_token = False
        self._acquire()
        try:
            previous = self._output_stop_last_job
            if previous is not None and previous["request_id"] == request_id:
                if previous["fingerprint"] != fingerprint:
                    raise BrewTemperatureError("request_id_conflict",
                        "output-stop request id was reused with another payload")
                return self._output_stop_job_receipt(previous)
            pending = self._output_stop_pending
            if pending is not None:
                raise BrewTemperatureError("output_stop_storage_busy",
                    "another output-stop settings write is pending")
            job = {"job_id": self._next_output_stop_job_id,
                   "request_id": request_id, "fingerprint": fingerprint,
                   "settings": candidate, "token": token,
                   "completion": completion,
                   "previous_settings": dict(self._output_stop_settings),
                   "previous_state": self._output_stop_settings_state,
                   "state": "queued"}
            self._next_output_stop_job_id += 1
            self._output_stop_pending = job
            self._output_stop_last_job = job
            self._output_stop_settings_state = "pending"
            self._output_stop_settings_error = None
            admission_receipt = self._output_stop_job_receipt(job)
            self.storage_worker_state.mark_wakeup_locked()
            release_token = self.storage_worker_state.take_release_token_locked()
        finally:
            try:
                self._release()
            finally:
                self.storage_worker_state.release_token(release_token)
        return admission_receipt

    def process_output_stop_pending(self):
        """Run one output-stop NVS write outside both control and settings locks."""
        if self._output_stop_pending is None:
            return False
        self._acquire()
        try:
            job = self._output_stop_pending
            if job is None or job.get("state") != "queued":
                return False
            job["state"] = "running"
            candidate = dict(job["settings"])
        finally:
            self._release()
        try:
            result = self.storage.save_output_stop_settings(candidate)
            if isinstance(result, dict) and result.get("state") == "unknown":
                raise BrewTemperatureStorageError(
                    "output_stop_settings_outcome_unknown",
                    "output-stop settings save outcome is unknown", True)
            if not isinstance(result, dict) or result.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "output_stop_settings_write_failed",
                    "output-stop settings write was not confirmed")
        except BrewTemperatureStorageError as exc:
            state = "unknown" if exc.uncertain else "failed"
            error = {"code": exc.code, "message": str(exc)[:120]}
        except Exception as exc:
            state = "unknown"
            error = {"code": type(exc).__name__, "message": str(exc)[:120]}
        else:
            state = "saved"
            error = None
        completion = {"state": state, "job_id": job["job_id"],
                      "request_id": job["request_id"]}
        if error is not None:
            completion["error"] = error
        self._acquire()
        try:
            if self._output_stop_pending is job:
                self._output_stop_pending = None
            job["state"] = state
            if error is None:
                self._output_stop_settings = candidate
                self._output_stop_settings_state = "valid"
                self._output_stop_settings_error = None
            elif state == "unknown":
                self._output_stop_settings_state = "unknown"
                self._output_stop_settings_error = error["code"]
            else:
                self._output_stop_settings_state = job["previous_state"]
                self._output_stop_settings = dict(job["previous_settings"])
                self._output_stop_settings_error = error["code"]
            if error is not None:
                job["error"] = error
            callback = job["completion"]
            token = job["token"]
        finally:
            self._release()
        notified = False
        try:
            notified = callback(token, completion) is not False
        except Exception:
            notified = False
        if not notified and state == "saved":
            self._acquire()
            try:
                if self._output_stop_last_job is job:
                    self._output_stop_settings_state = "saved_pending"
                    self._output_stop_settings_error = "control_owner_unavailable"
            finally:
                self._release()
        return True

    def process_target_flow_pending(self):
        """Run one target-flow NVS write outside control and settings locks."""
        self._acquire()
        try:
            job = next((item for item in self._target_flow_pending_jobs
                        if item.get("state") == "queued"), None)
            if job is None:
                return False
            job["state"] = "running"
            candidate = dict(job["settings"])
            learning_state = dict(job["learning_state"])
            revision = job["revision"]
        finally:
            self._release()

        state = "failed"
        error = None
        try:
            native = self.transport.pump_strength_status()
            if not isinstance(native, dict) or \
                    native.get("flow_revision") != revision or \
                    not flow_settings.target_flow_native_settings_match(
                        native.get("flow_settings"), candidate) or \
                    not flow_settings.target_flow_native_model_matches(native, candidate) or \
                    not flow_settings.target_flow_native_learning_matches(
                        native, learning_state, candidate):
                raise BrewTemperatureStorageError(
                    "target_flow_settings_stale",
                    "target-flow settings changed before persistence")
        except BrewTemperatureStorageError as exc:
            state = "failed"
            error = {"code": exc.code, "message": str(exc)[:120]}
        except Exception as exc:
            state = "failed"
            error = {"code": "pump_flow_status_unavailable",
                     "message": str(exc)[:120]}
        else:
            try:
                result = self.storage.save_target_flow_settings(
                    candidate, learning_state, job.get("learning_archive"))
                if isinstance(result, dict) and result.get("state") == "unknown":
                    state = "unknown"
                    error = {"code": "target_flow_settings_outcome_unknown",
                             "message": "target-flow settings save outcome is unknown"}
                elif isinstance(result, dict) and result.get("state") == "saved":
                    state = "saved"
                else:
                    state = "failed"
                    error = {"code": "target_flow_settings_write_failed",
                             "message": "target-flow settings write was not confirmed"}
            except BrewTemperatureStorageError as exc:
                state = "unknown" if exc.uncertain else "failed"
                error = {"code": exc.code, "message": str(exc)[:120]}
            except Exception as exc:
                state = "unknown"
                error = {"code": type(exc).__name__,
                         "message": str(exc)[:120]}

        self._acquire()
        try:
            try:
                self._target_flow_pending_jobs.remove(job)
            except ValueError:
                pass
            job["state"] = state
            if error is not None:
                job["error"] = error
            self._target_flow_receipts.append(job)
            while len(self._target_flow_receipts) > MAX_REQUESTS:
                self._target_flow_receipts.pop(0)
            if revision == self._target_flow_revision and \
                    not self._target_flow_pending_jobs:
                if state == "saved":
                    self._target_flow_settings_state = "valid"
                    self._target_flow_storage_state = "valid"
                    self._target_flow_settings_error = None
                elif state == "unknown":
                    self._target_flow_settings_state = "unknown"
                    self._target_flow_storage_state = "unknown"
                    self._target_flow_settings_error = error["code"]
                else:
                    self._target_flow_settings_state = "failed"
                    self._target_flow_settings_error = error["code"] \
                        if error is not None else "target_flow_settings_write_failed"
        finally:
            self._release()
        return True
