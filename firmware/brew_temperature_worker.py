"""Storage wakeups, worker processing, and durable job completion."""

try:
    from .brew_temperature_config import (
        BrewTemperatureError,
        BrewTemperatureStorageError,
        DEVICE_SETTING_KEYS,
        MAX_JOBS,
        MAX_REQUESTS,
        custom_raw_target_allowed,
        validate_settings
    )
except ImportError:
    from brew_temperature_config import (
        BrewTemperatureError,
        BrewTemperatureStorageError,
        DEVICE_SETTING_KEYS,
        MAX_JOBS,
        MAX_REQUESTS,
        custom_raw_target_allowed,
        validate_settings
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
    from .brew_temperature_runtime import (
        _sleep_ms,
        _ticks_diff
    )
except ImportError:
    from brew_temperature_runtime import (
        _sleep_ms,
        _ticks_diff
    )

class _BrewTemperatureWorkerMixin:
    def _wait_for_storage_work(self):
        """Park only after rechecking every bounded storage slot under _lock."""
        worker_state = self.storage_worker_state
        if self._lock is None or worker_state.event is None:
            _sleep_ms(10)
            return False
        should_wait = False
        self._acquire()
        try:
            if self._pending is None and \
                    not self.preferences.has_pending_storage_work_locked():
                worker_state.waiting = True
                worker_state.wake_pending = False
                worker_state.wake_release_needed = False
                should_wait = True
        finally:
            release_token = worker_state.take_release_token_locked()
            try:
                self._release()
            finally:
                worker_state.release_token(release_token)
        if not should_wait:
            return False

        worker_state.event.acquire()
        self._acquire()
        try:
            worker_state.waiting = False
            worker_state.wake_pending = False
            worker_state.wake_release_needed = False
        finally:
            release_token = worker_state.take_release_token_locked()
            try:
                self._release()
            finally:
                worker_state.release_token(release_token)
        return True

    def _load_configuration(self):
        try:
            loaded = self.storage.load_record()
        except Exception as exc:
            self._error = "settings load failed: %s" % type(exc).__name__
            self._available = False
            return
        state = loaded.get("state") if isinstance(loaded, dict) else None
        if state == "valid":
            try:
                record = loaded["record"]
                self._settings = validate_settings(record["settings"])
                self._revision = record["revision"]
                self._available = True
                return
            except Exception as exc:
                self._error = "settings record rejected: %s" % type(exc).__name__
                self._available = False
                return
        if state == "corrupt":
            self._error = "settings record is corrupt: %s" % loaded.get("reason", "invalid")
            try:
                legacy = self.storage.read_legacy_target()
                if legacy is not None:
                    self._settings["target_temperature_c"] = legacy
            except Exception:
                pass
            self._available = False
            return
        if state != "absent":
            self._error = "settings storage returned an invalid state"
            self._available = False
            return
        try:
            legacy = self.storage.read_legacy_target()
            if legacy is not None:
                self._settings["target_temperature_c"] = legacy
            record = {"revision": 1, "settings": dict(self._settings)}
            result = self.storage.save_record(record)
            if isinstance(result, dict) and result.get("state") == "saved":
                self._revision = 1
                self._available = True
            else:
                self._error = "settings migration was not confirmed"
                self._available = False
        except BrewTemperatureStorageError as exc:
            self._error = exc.code
            self._storage_uncertain = exc.uncertain
            self._available = False
        except Exception as exc:
            self._error = "settings migration failed: %s" % type(exc).__name__
            self._available = False

    def _storage_worker(self):
        register_profile_role = getattr(self.transport, "profile_role", None)
        if callable(register_profile_role):
            try:
                register_profile_role("brew_storage")
            except Exception:
                pass
        while True:
            self.process_pending()
            self.preferences.process_output_stop_pending()
            self.preferences.process_target_flow_pending()
            self.preferences.process_graph_mask_pending()
            self.preferences.process_display_rotation_pending()
            if self._available and self._native_required and \
                    not self._native_asset_ready and \
                    not self._native_attempted and \
                    _ticks_diff(self._clock_ms(), self._native_retry_at_ms) >= 0:
                self._ensure_native_algorithm()
                if self._native_retryable:
                    delay_ms = 1000 if self._native_error in (
                        "algorithm_storage_not_ready",
                        "algorithm_asset_writer_busy",
                        "native_brew_command_failed") else 5000
                    self._native_retry_at_ms = self._clock_ms() + delay_ms
                else:
                    self._native_attempted = True
                    self._native_retry_at_ms = self._clock_ms() + 5000
            if self._available and self._native_required and \
                    self._native_asset_ready and \
                    self._boot_enable_pending and not self._boot_enable_attempted:
                self._boot_enable_attempted = True
                try:
                    self._set_native_enabled_state(True, None)
                except Exception as exc:
                    self._enabled_preference_error = getattr(
                        exc, "code", type(exc).__name__)
            if self._available and self._native_required and \
                    self._native_asset_ready and \
                    self._boot_steam_enable_pending and \
                    not self._boot_steam_enable_attempted:
                self._boot_steam_enable_attempted = True
                try:
                    self.set_steam_enabled(True)
                except Exception as exc:
                    self._steam_enabled_preference_error = getattr(
                        exc, "code", type(exc).__name__)
            if self._available and self._native_required and \
                    self._native_asset_ready and \
                    self._boot_preheat_enable_pending and \
                    not self._boot_preheat_enable_attempted:
                self._boot_preheat_enable_attempted = True
                try:
                    self.set_preheat_enabled(True)
                except Exception as exc:
                    self._preheat_enabled_preference_error = getattr(
                        exc, "code", type(exc).__name__)
            if self._available and self._native_required and \
                    not self._native_asset_ready and \
                    not self._native_attempted and self._native_retryable:
                # Preserve the retry deadline polling only for transient native
                # asset/readiness failures. Stable idle states sleep on the
                # binary event until a settings job is committed.
                _sleep_ms(10)
            else:
                self._wait_for_storage_work()



    def _apply_device_settings(self, settings):
        setter = getattr(self.transport, "set_sound_settings", None)
        if callable(setter):
            setter(settings["sound_volume"], bool(settings["sound_muted"]))
        setter = getattr(self.transport, "set_display_sleep_settings", None)
        if callable(setter):
            setter(settings["display_idle_sleep"], settings["display_sleep_schedule"],
                   settings["display_sleep_start_minute"],
                   settings["display_sleep_end_minute"])

    def process_pending(self):
        """Run one NVS mutation outside the control loop; exposed for tests."""
        if self._pending is None:
            return False
        self._acquire()
        try:
            job = self._pending
            if job is None or job.get("state") != "queued":
                return False
            job["state"] = "running"
            candidate = dict(job["settings"])
            record = {"revision": job["revision"], "settings": candidate}
            previous_target = self._settings["target_temperature_c"]
            previous_steam_target = self._settings["steam_target_c"]
            control_changed = any(candidate[name] != self._settings[name]
                for name in candidate if name not in DEVICE_SETTING_KEYS)
            enable_generation = job.get("enable_generation")
        finally:
            self._release()
        try:
            result = self.storage.save_record(record)
            if not isinstance(result, dict) or result.get("state") != "saved":
                raise BrewTemperatureStorageError(
                    "storage_write_failed", "settings write was not confirmed")
        except BrewTemperatureStorageError as exc:
            self._finish_job(job, "failed", exc.code, uncertain=exc.uncertain)
            return True
        except Exception as exc:
            self._finish_job(job, "failed", type(exc).__name__, uncertain=True)
            return True
        self._apply_device_settings(candidate)
        target_job_id = None
        mirror_error = None
        steam_mirror_error = None
        if candidate["target_temperature_c"] != previous_target:
            try:
                target_receipt = self.transport.set_target(
                    candidate["target_temperature_c"])
                target_job_id = target_receipt.get("job_id")
                mirrored = self.transport.snapshot().get("target_temperature_c")
                if isinstance(mirrored, bool) or not isinstance(mirrored, (int, float)) or \
                        abs(float(mirrored) - candidate["target_temperature_c"]) > 0.051:
                    mirror_error = "native target mirror did not converge"
            except Exception as exc:
                mirror_error = type(exc).__name__
        if candidate["steam_target_c"] != previous_steam_target:
            try:
                setter = getattr(self.transport, "set_steam_target_profile", None)
                if not callable(setter):
                    raise BrewTemperatureError("steam_target_profile_unavailable")
                setter(candidate["steam_target_c"])
                mirrored = self.transport.snapshot().get(
                    "steam_target_temperature_c")
                if isinstance(mirrored, bool) or \
                        not isinstance(mirrored, (int, float)) or \
                        abs(float(mirrored) - candidate["steam_target_c"]) > 0.051:
                    steam_mirror_error = "native steam target mirror did not converge"
            except Exception as exc:
                steam_mirror_error = getattr(exc, "code", type(exc).__name__)
        native_config_error = None
        if control_changed and self._native_required and self._native_asset_ready:
            try:
                native_status = self._native_command("brew_configure",
                    self._native_config_bytes(candidate), 5000)
                if native_status.get("command_result") != 0:
                    native_config_error = native_status.get("reason") or \
                        "algorithm_configure_failed"
                else:
                    self._native_last_status = native_status
                    self._native_error = None
                    self._native_configure_steam(candidate, self._enabled,
                        self._steam_enabled and steam_mirror_error is None)
            except Exception as exc:
                native_config_error = getattr(exc, "code", type(exc).__name__)
        self._acquire()
        disabled_claim = None
        disabled_subscriptions = ()
        disabled_generation = None
        try:
            self._settings = candidate
            self._revision = job["revision"]
            self._available = True
            self._storage_uncertain = False
            self._error = None
            self._mirror_error = mirror_error
            self._mirror_state = "failed" if mirror_error else "synced"
            self._mirror_job_id = target_job_id
            self._steam_target_mirror_error = steam_mirror_error
            if native_config_error is not None:
                self._native_error = native_config_error
            job["target_job_id"] = target_job_id
            job["revision"] = self._revision
            job["state"] = "completed"
            if mirror_error:
                job["target_mirror_error"] = mirror_error
            if steam_mirror_error:
                job["steam_target_mirror_error"] = steam_mirror_error
            if self._pending is job:
                self._pending = None
            if not custom_raw_target_allowed(candidate):
                self._reason = "raw_target_out_of_range"
                if self._enabled:
                    disabled_claim, disabled_subscriptions = \
                        self._deactivate_locked("raw_target_out_of_range")
                    disabled_generation = self._enable_generation
            elif self._reason == "raw_target_out_of_range":
                self._reason = "disabled"
            self._trim_jobs_locked()
        finally:
            self._release()
        self._notify_job_completion(job["config_job_id"])
        if disabled_generation is not None:
            self._cleanup_deactivated_resources(disabled_claim,
                disabled_subscriptions, disabled_generation)
        if steam_mirror_error:
            if self._native_required and self._native_asset_ready:
                try:
                    self._native_configure_steam(candidate, self._enabled, False)
                except Exception:
                    pass
            self._acquire()
            try:
                self._steam_enabled = False
            finally:
                self._release()
        if job.get("enable_after") is True and not mirror_error:
            try:
                status = self._set_enabled_state(True, enable_generation)
                if enable_generation != self._enable_generation:
                    job["enable_superseded"] = True
                else:
                    job["enabled_after_save"] = status.get("enabled", False)
            except BrewTemperatureError as exc:
                job["enable_error"] = exc.code
        if job.get("steam_disable_after") or \
                job.get("steam_enable_after") is True:
            try:
                status = self._set_steam_enabled_state(
                    job.get("steam_enable_after") is True, enable_generation)
                job["steam_enabled_after_save"] = status.get(
                    "steam_enabled", False)
            except BrewTemperatureError as exc:
                job["steam_enable_error"] = exc.code
        if job.get("preheat_disable_after") or \
                job.get("preheat_enable_after") is True:
            try:
                status = self._set_preheat_enabled_state(
                    job.get("preheat_enable_after") is True, enable_generation)
                job["preheat_enabled_after_save"] = status.get(
                    "preheat_enabled", False)
            except BrewTemperatureError as exc:
                job["preheat_enable_error"] = exc.code
        return True

    def _finish_job(self, job, state, error, uncertain=False):
        self._acquire()
        try:
            job["state"] = state
            job["error"] = error
            if self._pending is job:
                self._pending = None
            if uncertain:
                self._storage_uncertain = True
                self._available = False
                self._error = "storage outcome could not be reconciled"
            else:
                self._error = error
            self._trim_jobs_locked()
        finally:
            self._release()
        self._notify_job_completion(job["config_job_id"])

    def _trim_jobs_locked(self):
        while len(self._jobs) > MAX_JOBS:
            self._jobs.pop(0)

    def _record_request_locked(self, receipt, fingerprint):
        self._requests.append({"request_id": receipt["request_id"],
                               "fingerprint": fingerprint,
                               "receipt": dict(receipt)})
        while len(self._requests) > MAX_REQUESTS:
            self._requests.pop(0)

    def _update_request_receipt_locked(self, request_id, receipt):
        item = self._find_request_locked(request_id)
        if item is not None:
            item["receipt"] = dict(receipt)

    def _find_request_locked(self, request_id):
        for item in reversed(self._requests):
            if item["request_id"] == request_id:
                return item
        return None

    def request_update(self, values, expected_revision, request_id,
                       runtime_id=None, enable_after=None,
                       steam_enable_after=None, preheat_enable_after=None):
        if not isinstance(runtime_id, str) or not runtime_id:
            raise BrewTemperatureError("invalid_runtime", "runtime id is required")
        if runtime_id != self.runtime_id:
            raise BrewTemperatureError("stale_runtime", "request targets another runtime")
        if not isinstance(request_id, str) or not 1 <= len(request_id) <= 96:
            raise BrewTemperatureError("invalid_request_id", "request id is invalid")
        if isinstance(expected_revision, bool) or not isinstance(expected_revision, int) or \
                expected_revision < 0:
            raise BrewTemperatureError("invalid_revision", "expected revision is invalid")
        if enable_after is not None and type(enable_after) is not bool:
            raise BrewTemperatureError("invalid_enabled", "enabled must be boolean")
        if steam_enable_after is not None and type(steam_enable_after) is not bool:
            raise BrewTemperatureError("invalid_steam_enabled",
                                       "steam enabled must be boolean")
        if preheat_enable_after is not None and \
                type(preheat_enable_after) is not bool:
            raise BrewTemperatureError("invalid_preheat_enabled",
                                       "preheat enabled must be boolean")
        disable_after = enable_after is False
        if disable_after:
            enable_after = None
        steam_disable_after = steam_enable_after is False
        if steam_disable_after:
            steam_enable_after = None
        preheat_disable_after = preheat_enable_after is False
        if preheat_disable_after:
            preheat_enable_after = None
        if not isinstance(values, dict):
            raise BrewTemperatureError("invalid_settings", "settings must be an object")
        request_values = dict(values)
        if "brew_target_c" in request_values:
            if "target_temperature_c" in request_values:
                raise BrewTemperatureError("invalid_settings", "target is duplicated")
            request_values["target_temperature_c"] = request_values.pop("brew_target_c")
        request_fingerprint = tuple(sorted(
            request_values.items(), key=lambda item: str(item[0])))
        enable_now = False
        disable_now = False
        steam_enable_now = False
        steam_disable_now = False
        preheat_enable_now = False
        preheat_disable_now = False
        generation = None
        duplicate = False
        self._acquire()
        try:
            if not self._available or self._storage_uncertain:
                raise BrewTemperatureError("settings_unavailable",
                    self._error or "custom settings are unavailable")
            fingerprint = (request_fingerprint,
                "disable" if disable_after else enable_after,
                "steam_disable" if steam_disable_after else steam_enable_after,
                "preheat_disable" if preheat_disable_after else
                    preheat_enable_after,
                expected_revision)
            previous = self._find_request_locked(request_id)
            if previous is not None:
                if previous["fingerprint"] != fingerprint:
                    raise BrewTemperatureError("request_id_conflict",
                                               "request id was reused with another payload")
                receipt = dict(previous["receipt"])
                receipt["duplicate"] = True
                duplicate = True
            else:
                if expected_revision != self._revision:
                    raise BrewTemperatureError("stale_revision", "settings revision changed")
                candidate = validate_settings(request_values, self._settings)
                if enable_after is True:

                    if self._mirror_error:
                        raise BrewTemperatureError("target_mirror_failed",
                                                    self._mirror_error)
                    if not custom_raw_target_allowed(candidate):
                        raise BrewTemperatureError("raw_target_out_of_range",
                            "brew target plus E exceeds the custom raw boiler limit")
                if steam_enable_after is True and \
                        self._steam_target_mirror_error:
                    raise BrewTemperatureError("steam_target_mirror_failed",
                        self._steam_target_mirror_error)


                if (enable_after is True or steam_enable_after is True or
                        preheat_enable_after is True) and \
                        self._pending is not None:
                    raise BrewTemperatureError("settings_busy",
                                               "settings cannot arm while a write is pending")
                changed = candidate != self._settings
                if not changed:
                    if enable_after is True or disable_after or \
                            steam_enable_after is True or steam_disable_after or \
                            preheat_enable_after is True or preheat_disable_after:
                        self._enable_generation += 1
                        generation = self._enable_generation
                    receipt = {"state": "completed", "request_id": request_id,
                               "revision": self._revision, "config_job_id": None,
                               "enabled": self._enabled,
                               "steam_enabled": self._steam_enabled,
                               "preheat_enabled": self._preheat_enabled}
                    self._record_request_locked(receipt, fingerprint)
                    enable_now = enable_after is True
                    disable_now = disable_after
                    steam_enable_now = steam_enable_after is True
                    steam_disable_now = steam_disable_after
                    preheat_enable_now = preheat_enable_after is True
                    preheat_disable_now = preheat_disable_after
                else:
                    if self._pending is not None:
                        raise BrewTemperatureError("settings_busy", "another settings update is pending")
                    if enable_after is True or disable_after or \
                            steam_enable_after is True or steam_disable_after or \
                            preheat_enable_after is True or preheat_disable_after:
                        self._enable_generation += 1
                        generation = self._enable_generation
                    job_id = self._next_job_id
                    self._next_job_id += 1
                    job = {"config_job_id": job_id, "request_id": request_id,
                           "state": "queued", "revision": self._revision + 1,
                           "settings": candidate, "enable_after": enable_after,
                           "steam_enable_after": steam_enable_after,
                           "steam_disable_after": steam_disable_after,
                           "preheat_enable_after": preheat_enable_after,
                           "preheat_disable_after": preheat_disable_after,
                           "enable_generation": generation}
                    self._jobs.append(job)
                    self._pending = job
                    self._mark_storage_wakeup_locked()
                    receipt = {"state": "queued", "request_id": request_id,
                               "revision": self._revision, "config_job_id": job_id,
                               "enabled": self._enabled,
                               "steam_enabled": self._steam_enabled,
                               "preheat_enabled": self._preheat_enabled}
                    self._record_request_locked(receipt, fingerprint)
        finally:
            release_token = self._take_storage_wakeup_release_locked()
            try:
                self._release()
            finally:
                self._release_storage_wakeup(release_token)
        if duplicate:
            return receipt
        if disable_after:
            disable_now = True
        if disable_now:
            self._set_enabled_state(False, generation)
            receipt["enabled"] = False
            self._acquire()
            try:
                self._update_request_receipt_locked(request_id, receipt)
            finally:
                self._release()
        if enable_now:
            status = self._set_enabled_state(True, generation)
            receipt["enabled"] = status["enabled"]
            self._acquire()
            try:
                self._update_request_receipt_locked(request_id, receipt)
            finally:
                self._release()
        if steam_disable_now:
            status = self._set_steam_enabled_state(False, generation)
            receipt["steam_enabled"] = status.get("steam_enabled", False)
            self._acquire()
            try:
                self._update_request_receipt_locked(request_id, receipt)
            finally:
                self._release()
        if steam_enable_now:
            status = self._set_steam_enabled_state(True, generation)
            receipt["steam_enabled"] = status.get("steam_enabled", False)
            self._acquire()
            try:
                self._update_request_receipt_locked(request_id, receipt)
            finally:
                self._release()
        if preheat_disable_now:
            status = self._set_preheat_enabled_state(False, generation)
            receipt["preheat_enabled"] = status.get("preheat_enabled", False)
            self._acquire()
            try:
                self._update_request_receipt_locked(request_id, receipt)
            finally:
                self._release()
        if preheat_enable_now:
            status = self._set_preheat_enabled_state(True, generation)
            receipt["preheat_enabled"] = status.get("preheat_enabled", False)
            self._acquire()
            try:
                self._update_request_receipt_locked(request_id, receipt)
            finally:
                self._release()
        return receipt

    def update_target_compat(self, temperature_c, request_id=None,
                             wait=False, timeout_ms=5000):
        self._acquire()
        try:
            expected = self._revision
            if request_id is None:
                request_id = "legacy-target-%d" % self._next_compat_request
                self._next_compat_request += 1
        finally:
            self._release()
        receipt = self.request_update({"target_temperature_c": temperature_c},
            expected, request_id, runtime_id=self.runtime_id)
        if receipt.get("config_job_id") is not None:
            if not wait:
                return receipt
            job = self.wait_job(receipt["config_job_id"], timeout_ms)
            if job.get("state") != "completed":
                raise BrewTemperatureError(
                    job.get("error", "settings_write_failed"),
                    job.get("error", "settings update failed"))
            target_job_id = job.get("target_job_id")
            mirror_error = job.get("target_mirror_error")
            revision = job.get("revision", expected)
            if mirror_error or target_job_id is None:
                raise BrewTemperatureError("target_mirror_failed",
                    mirror_error or "native target mirror receipt is missing")
        else:
            target_job_id = self._mirror_target_compat(temperature_c)
            mirror_error = None
            revision = expected
        if wait or receipt.get("config_job_id") is None:
            receipt = dict(receipt)
            receipt["state"] = "queued"
            receipt["job_id"] = target_job_id
            receipt["target_mirror_error"] = mirror_error
            receipt["revision"] = revision
            return receipt
        return receipt

    def _mirror_target_compat(self, temperature_c):
        try:
            receipt = self.transport.set_target(temperature_c)
            job_id = receipt.get("job_id") if isinstance(receipt, dict) else None
            mirrored = self.transport.snapshot().get("target_temperature_c")
            if isinstance(job_id, bool) or not isinstance(job_id, int) or job_id <= 0 or \
                    isinstance(mirrored, bool) or not isinstance(mirrored, (int, float)) or \
                    abs(float(mirrored) - float(temperature_c)) > 0.051:
                raise ValueError("native target mirror did not converge")
        except Exception as exc:
            self._acquire()
            try:
                self._mirror_error = str(exc)[:120]
                self._mirror_state = "failed"
            finally:
                self._release()
            raise BrewTemperatureError("target_mirror_failed", exc)
        self._acquire()
        try:
            self._mirror_error = None
            self._mirror_state = "synced"
            self._mirror_job_id = job_id
        finally:
            self._release()
        return job_id

    def apply_config_request(self, values, expected_revision, request_id,
                             runtime_id=None, enabled=None,
                             steam_enabled=None, preheat_enabled=None):
        return self.request_update(values, expected_revision, request_id,
            runtime_id, enable_after=enabled,
            steam_enable_after=steam_enabled,
            preheat_enable_after=preheat_enabled)

    def job(self, job_id):
        self._acquire()
        try:
            for item in self._jobs:
                if item["config_job_id"] == job_id:
                    return dict(item)
            return {"config_job_id": job_id, "state": "unknown"}
        finally:
            self._release()

    def wait_job(self, job_id, timeout_ms=5000):
        waited = 0
        while waited <= timeout_ms:
            result = self.job(job_id)
            if result.get("state") not in ("queued", "running"):
                return result
            _sleep_ms(10)
            waited += 10
        return {"config_job_id": job_id, "state": "unknown",
                "error": "settings worker timed out"}
