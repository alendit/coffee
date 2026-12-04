"""Thermal settings, storage wakeups and compatibility operations."""

try:
    from .brew_temperature_config import BrewTemperatureStorageError
except ImportError:
    from brew_temperature_config import BrewTemperatureStorageError


class _BrewTemperatureSettingsMixin:
    def _load_enabled_preference(self):
        load = getattr(self.storage, "load_enabled_preference", None)
        if not callable(load):
            # Older host doubles do not model this independent NVS choice.
            self._enabled_preference_state = "unsupported"
            return
        try:
            value = load()
        except Exception as exc:
            value = {"state": "corrupt", "error": type(exc).__name__}
        state = value.get("state") if isinstance(value, dict) else None
        self._enabled_preference_state = state or "corrupt"
        if state in ("absent", "valid"):
            self._enabled_preference = value.get("enabled", True) is True
            self._boot_enable_pending = self._enabled_preference
        else:
            self._enabled_preference = False
            self._enabled_preference_error = value.get("error", "corrupt") \
                if isinstance(value, dict) else "corrupt"

    def _save_enabled_preference(self, enabled):
        save = getattr(self.storage, "save_enabled_preference", None)
        if not callable(save):
            return True
        try:
            saved = save(enabled)
            if not isinstance(saved, dict) or saved.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "enabled_preference_write_failed")
        except Exception as exc:
            self._enabled_preference_error = getattr(
                exc, "code", type(exc).__name__)
            return False
        self._enabled_preference = enabled
        self._enabled_preference_state = "valid"
        self._enabled_preference_error = None
        return True

    def _load_steam_enabled_preference(self):
        load = getattr(self.storage, "load_steam_enabled_preference", None)
        if not callable(load):
            self._steam_enabled_preference_state = "unsupported"
            return
        try:
            value = load()
        except Exception as exc:
            value = {"state": "corrupt", "error": type(exc).__name__}
        state = value.get("state") if isinstance(value, dict) else None
        self._steam_enabled_preference_state = state or "corrupt"
        if state in ("absent", "valid"):
            enabled = value.get("enabled", False) is True
            self._steam_enabled_preference = enabled
            self._boot_steam_enable_pending = enabled
        else:
            self._steam_enabled_preference = False
            self._steam_enabled_preference_error = value.get(
                "error", "corrupt") if isinstance(value, dict) else "corrupt"

    def _save_steam_enabled_preference(self, enabled):
        save = getattr(self.storage, "save_steam_enabled_preference", None)
        if not callable(save):
            self._steam_enabled_preference_error = "preference_unavailable"
            return False
        try:
            saved = save(enabled)
            if not isinstance(saved, dict) or saved.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "steam_enabled_preference_write_failed")
        except Exception as exc:
            self._steam_enabled_preference_error = getattr(
                exc, "code", type(exc).__name__)
            return False
        self._steam_enabled_preference = enabled
        self._steam_enabled_preference_state = "valid"
        self._steam_enabled_preference_error = None
        return True

    def _load_preheat_enabled_preference(self):
        load = getattr(self.storage, "load_preheat_enabled_preference", None)
        if not callable(load):
            self._preheat_enabled_preference_state = "unsupported"
            self._preheat_enabled = False
            return
        try:
            value = load()
        except Exception as exc:
            value = {"state": "corrupt", "error": type(exc).__name__}
        state = value.get("state") if isinstance(value, dict) else None
        self._preheat_enabled_preference_state = state or "corrupt"
        if state in ("absent", "valid"):
            enabled = value.get("enabled", False) is True
            self._preheat_enabled_preference = enabled
            self._preheat_enabled = enabled
            self._boot_preheat_enable_pending = enabled
        else:
            self._preheat_enabled_preference = False
            self._preheat_enabled = False
            self._preheat_enabled_preference_error = value.get(
                "error", "corrupt") if isinstance(value, dict) else "corrupt"

    def _save_preheat_enabled_preference(self, enabled):
        save = getattr(self.storage, "save_preheat_enabled_preference", None)
        if not callable(save):
            self._preheat_enabled_preference_error = "preference_unavailable"
            return False
        try:
            saved = save(enabled)
            if not isinstance(saved, dict) or saved.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "preheat_enabled_preference_write_failed")
        except Exception as exc:
            self._preheat_enabled_preference_error = getattr(
                exc, "code", type(exc).__name__)
            return False
        self._preheat_enabled_preference = enabled
        self._preheat_enabled_preference_state = "valid"
        self._preheat_enabled_preference_error = None
        return True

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

    def register_job_waiter(self, job_id, waiter):
        """Attach a waiter under the same lock that publishes terminal state."""
        self._acquire()
        try:
            job = next((item for item in self._jobs
                        if item["config_job_id"] == job_id), None)
            if job is None or job.get("state") not in ("queued", "running"):
                return dict(job) if job is not None else {
                    "config_job_id": job_id, "state": "unknown"}
            self._job_waiters.setdefault(job_id, []).append(waiter)
            return None
        finally:
            self._release()

    def unregister_job_waiter(self, job_id, waiter):
        self._acquire()
        try:
            waiters = self._job_waiters.get(job_id)
            if waiters is None:
                return
            try:
                waiters.remove(waiter)
            except ValueError:
                pass
            if not waiters:
                self._job_waiters.pop(job_id, None)
        finally:
            self._release()

    def _notify_job_completion(self, job_id):
        self._acquire()
        try:
            waiters = self._job_waiters.pop(job_id, [])
        finally:
            self._release()
        notified = False
        for waiter in waiters:
            try:
                waiter.set()
                notified = True
            except Exception:
                pass
        self.storage_worker_state.notify_completion(notified)

    def _mark_storage_wakeup_locked(self):
        self.storage_worker_state.mark_wakeup_locked()

    def _take_storage_wakeup_release_locked(self):
        return self.storage_worker_state.take_release_token_locked()

    def _release_storage_wakeup(self, release_token):
        self.storage_worker_state.release_token(release_token)

    def initial_target_profile(self):
        """Return a target safe to install before the native data-plane starts."""
        if not self._available:
            return None
        return float(self._settings["target_temperature_c"])

    def initial_steam_target_profile(self):
        if not self._available:
            return None
        return float(self._settings["steam_target_c"])

    def mark_target_mirror_failure(self, error):
        self._acquire()
        try:
            self._mirror_error = str(error)[:120]
            self._mirror_state = "failed"
            self._available = False
            self._error = "native target mirror failed"
        finally:
            self._release()

    def mark_steam_target_mirror_failure(self, error):
        self._acquire()
        try:
            self._steam_target_mirror_error = str(error)[:120]
        finally:
            self._release()

    def target_flow_learning_archive(self):
        return self.preferences.target_flow_learning_archive()

    def target_flow_settings_snapshot(self):
        return self.preferences.target_flow_settings_snapshot()

    def submit_target_flow_settings(self, client_id, request_id, settings,
                                    revision, learning_state=None,
                                    learning_archive=None):
        return self.preferences.submit_target_flow_settings(
            client_id, request_id, settings, revision, learning_state,
            learning_archive)

    def output_stop_settings_snapshot(self):
        return self.preferences.output_stop_settings_snapshot()

    def submit_output_stop_settings(self, request_id, settings, token,
                                    completion):
        return self.preferences.submit_output_stop_settings(
            request_id, settings, token, completion)

    def display_rotation_snapshot(self):
        return self.preferences.display_rotation_snapshot()

    def display_rotation_status(self):
        return self.preferences.display_rotation_status()

    def submit_display_rotation_update(self, request_id, rotation,
                                       expected_revision, runtime_id=None):
        return self.preferences.submit_display_rotation_update(
            request_id, rotation, expected_revision, runtime_id)

    def graph_settings_snapshot(self):
        return self.preferences.graph_settings_snapshot()

    def submit_graph_mask_update(self, request_id, mask, expected_revision,
                                 runtime_id=None):
        return self.preferences.submit_graph_mask_update(
            request_id, mask, expected_revision, runtime_id)
