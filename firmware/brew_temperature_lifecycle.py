"""Native algorithm lifecycle, activation, and subscriptions."""

try:
    from .brew_temperature_config import (
        BrewTemperatureError,
        STORAGE_WORKER_STACK_BYTES,
        custom_raw_target_allowed
    )
except ImportError:
    from brew_temperature_config import (
        BrewTemperatureError,
        STORAGE_WORKER_STACK_BYTES,
        custom_raw_target_allowed
    )
try:
    from .brew_temperature_runtime import (
        _thread
    )
except ImportError:
    from brew_temperature_runtime import (
        _thread
    )
try:
    import ubinascii as _binascii
except ImportError:
    import binascii as _binascii
try:
    import uhashlib as _hashlib
except ImportError:
    import hashlib as _hashlib
try:
    import ustruct as _struct
except ImportError:
    import struct as _struct

class _BrewTemperatureLifecycleMixin:
    def fail_safe(self, reason="controller_unavailable"):
        """Release Python ownership after an outer policy-loop exception."""
        if self._native_required:
            try:
                return self._disable(reason)
            except Exception:
                self._reason = reason
                return self.status()
        self._acquire()
        try:
            self._block(reason)
        finally:
            self._release()
        self._flush_control_actions()
        return self.status()

    def start_worker(self):
        if self.storage_worker_state.started:
            return False
        if _thread is None:
            self.storage_worker_state.error = "thread_unavailable"
            self._error = "settings worker unavailable"
            self._available = False
            return False
        try:
            previous_stack_size = _thread.stack_size(STORAGE_WORKER_STACK_BYTES)
            try:
                _thread.start_new_thread(self._storage_worker, ())
            finally:
                _thread.stack_size(previous_stack_size)
            self.storage_worker_state.started = True
            return True
        except Exception as exc:
            self.storage_worker_state.error = type(exc).__name__
            self._error = "settings worker unavailable"
            self._available = False
            return False

    def start(self):
        """Start the settings worker after the native data plane is ready."""
        if self._native_required:
            self._native_retry_at_ms = 0
            if self._native_driver is not None:
                if not self._native_asset_ready:
                    self._ensure_native_algorithm()
                if self._native_asset_ready:
                    self._ensure_native_owner_armed()
            self.start_worker()
            return self.storage_worker_state.started
        self.start_worker()
        if not self._available:
            return False
        if self._enabled:
            self._reset_subscriptions()
        return self.storage_worker_state.started

    def _native_driver_or_raise(self):
        if self._native_driver is None:
            raise BrewTemperatureError("native_brew_unavailable",
                self._native_error or "native brew management is unavailable")
        return self._native_driver

    @staticmethod
    def _native_config_bytes(settings):
        values = (settings["target_temperature_c"], settings["kp"],
            settings["ki"], settings["kd"], settings["e_c"],
            settings["flow_ml_s"])
        size = _struct.calcsize("<II6f")
        return _struct.pack("<II6f", 3, size, *values)

    @staticmethod
    def _native_steam_config_bytes(settings):
        values = (settings["steam_target_c"], settings["steam_kp"],
            settings["steam_ki"], settings["steam_kd"], 0.0,
            settings["flow_ml_s"])
        size = _struct.calcsize("<II6f")
        return _struct.pack("<II6f", 3, size, *values)

    @staticmethod
    def _native_preheat_config_bytes(settings):
        values = (0.0, settings["preheat_kp"], settings["preheat_ki"],
            settings["preheat_kd"], 0.0, settings["flow_ml_s"])
        size = _struct.calcsize("<II6f")
        return _struct.pack("<II6f", 3, size, *values)

    def _native_configure_steam(self, settings=None, brew_enabled=None,
                                steam_enabled=None):
        if not self._native_required or self._native_driver is None:
            return None
        settings = self._settings if settings is None else settings
        brew_enabled = self._enabled if brew_enabled is None else brew_enabled
        steam_enabled = (self._steam_enabled if steam_enabled is None
                         else steam_enabled)
        status = self._native_command("brew_steam_configure",
            self._native_steam_config_bytes(settings),
            bool(brew_enabled), bool(steam_enabled), 5000)
        if status.get("command_result") != 0:
            raise BrewTemperatureError("steam_configure_failed",
                status.get("reason", "native steam configuration failed"))
        self._native_last_status = status
        return self._native_configure_preheat(settings,
            self._preheat_enabled)

    def _native_configure_preheat(self, settings=None, preheat_enabled=None):
        if not self._native_required or self._native_driver is None:
            return None
        settings = self._settings if settings is None else settings
        preheat_enabled = (self._preheat_enabled if preheat_enabled is None
                           else preheat_enabled)
        status = self._native_command("brew_preheat_configure",
            self._native_preheat_config_bytes(settings),
            bool(preheat_enabled), 5000)
        if status.get("command_result") != 0:
            raise BrewTemperatureError("preheat_configure_failed",
                status.get("reason", "native preheat configuration failed"))
        self._native_last_status = status
        return status

    def _native_command(self, method, *args):
        driver = self._native_driver_or_raise()
        before = self._native_status_snapshot()
        before_id = before.get("command_id") if isinstance(before, dict) else None
        try:
            result = getattr(driver, method)(*args)
        except Exception as exc:
            message = str(exc)
            if not message:
                message = type(exc).__name__
            lowered = message.lower()
            if "busy" not in lowered and "unavailable" not in lowered:
                self._native_pending_command_before_id = before_id
            raise BrewTemperatureError("native_brew_command_failed", message)
        if not isinstance(result, dict):
            raise BrewTemperatureError("native_brew_status_invalid",
                                       "native brew status is invalid")
        return result

    def _native_transfer_module(self, data, timeout_ms):
        if not isinstance(data, bytes) or not data or len(data) > 256 * 1024:
            raise BrewTemperatureError("invalid_algorithm_asset",
                                       "algorithm asset size is invalid")
        digest = _binascii.hexlify(_hashlib.sha256(data).digest())
        if not isinstance(digest, str):
            digest = digest.decode()
        driver = self._native_driver_or_raise()
        current = driver.brew_status()
        resuming = False
        if isinstance(current, dict) and current.get("update_reserved") is True:
            if current.get("management_busy") is True:
                raise BrewTemperatureError("algorithm_update_busy",
                    "native update command has not completed")
            prepared = driver.brew_asset_prepare()
            if not isinstance(prepared, dict) or prepared.get("state") == "busy":
                raise BrewTemperatureError("algorithm_update_busy",
                    "another native asset writer is active")
            reservation = current
            resuming = True
        else:
            reservation = self._native_command("brew_update_begin", timeout_ms)
        if (not resuming and reservation.get("command_result") != 0) or \
                reservation.get("update_reserved") is not True or \
                reservation.get("loaded") is True:
            raise BrewTemperatureError("algorithm_update_unavailable",
                reservation.get("reason", "native update reservation failed"))
        token = reservation.get("update_token")
        if isinstance(token, bool) or not isinstance(token, int) or token <= 0:
            raise BrewTemperatureError("algorithm_update_unavailable",
                                       "native update token is invalid")
        writer_started = False
        try:
            driver.brew_asset_begin(token, len(data), digest)
            writer_started = True
            offset = 0
            chunk_bytes = 2048
            while offset < len(data):
                chunk = data[offset:offset + chunk_bytes]
                next_offset = driver.brew_asset_write(token, offset, chunk)
                if next_offset != offset + len(chunk):
                    raise BrewTemperatureError("algorithm_update_incomplete",
                                               "native asset offset did not advance")
                offset = next_offset
            driver.brew_asset_commit(token)
            writer_started = False
        except Exception as exc:
            if writer_started:
                try:
                    driver.brew_asset_abort(token)
                except Exception:
                    pass
            try:
                driver.brew_update_end(token)
            except Exception:
                pass
            self._settle_native_hold()
            if isinstance(exc, BrewTemperatureError):
                raise
            raise BrewTemperatureError("algorithm_update_failed",
                                       type(exc).__name__)
        ended = driver.brew_update_end(token)
        if not isinstance(ended, dict) or ended.get("command_result") != 0:
            raise BrewTemperatureError("algorithm_update_end_failed",
                ended.get("reason", "native update reservation remains active")
                if isinstance(ended, dict) else
                "native update reservation remains active")

    def _ensure_native_algorithm(self):
        if not self._native_required or self._native_driver is None:
            return False
        self._native_retryable = False
        self._native_error_detail = None
        try:
            # Startup always loads the image. SD readiness, files and recovery
            # are relevant only to an explicit custom-module operation.
            status = self._native_command("brew_replace",
                self._native_config_bytes(self._settings), 5000, False)
            self._native_attempted = True
            self._native_last_status = status
            if status.get("command_result") != 0 or \
                    status.get("loaded") is not True:
                self._native_error = status.get("reason") or "algorithm_load_failed"
                self._native_asset_ready = False
                return False
            self._native_asset_ready = True
            self._native_configure_steam(self._settings, self._enabled,
                                         self._steam_enabled)
            self._native_error = None
            self._native_error_detail = None
            self._native_attempted = True
            self._native_retry_at_ms = 0
            self._settle_native_hold()
            return True
        except Exception as exc:
            self._native_error = getattr(exc, "code", type(exc).__name__)
            self._native_error_detail = getattr(exc, "message", None) or str(exc)
            if self._native_error == "native_brew_command_failed":
                self._native_retryable = self._native_error_detail in (
                    "native brew task is unavailable",
                    "native brew management is busy")
            self._native_asset_ready = False
            return False

    def _ensure_native_owner_armed(self):
        if not self._native_required or self._native_driver is None:
            return False
        status = self._native_status_snapshot()
        if isinstance(status, dict) and status.get("armed") is True:
            return True
        session = self.control._native_brew_session_for_arm(0x42525701)
        try:
            result = self._native_command("brew_arm", session.session_id,
                                          0x42525701, 5000)
            if result.get("command_result") != 0 or \
                    result.get("armed") is not True:
                self.control._native_brew_hold_settle(session.session_id,
                                                       0x42525701)
                raise BrewTemperatureError("native_arm_failed",
                    result.get("reason", "native brew owner did not arm"))
        except BrewTemperatureError:
            raise
        except Exception as exc:
            self._settle_native_hold()
            raise BrewTemperatureError("native_arm_failed",
                                       type(exc).__name__)
        self._native_last_status = result
        self._native_asset_ready = bool(result.get("loaded"))
        self._armed = True
        return True

    def _native_hold(self):
        snapshot = getattr(self.control, "_native_brew_hold_snapshot", None)
        if callable(snapshot):
            try:
                hold = snapshot()
            except Exception:
                return None
            return hold if isinstance(hold, dict) else None
        return None

    def _settle_native_hold(self):
        hold = self._native_hold()
        if hold is not None:
            try:
                self.control._native_brew_hold_settle(
                    hold.get("session_id"), hold.get("owner_id"))
            except Exception:
                pass

    def _native_status_snapshot(self):
        if self._native_driver is None:
            return None
        try:
            status = self._native_driver.brew_status()
            if isinstance(status, dict):
                if status.get("reason") == "status_snapshot_busy":
                    return self._native_last_status
                self._native_last_status = status
                self._native_asset_ready = bool(status.get("loaded"))
                before_id = self._native_pending_command_before_id
                if before_id is not None and \
                        status.get("command_id") != before_id and \
                        not status.get("management_busy"):
                    self._native_pending_command_before_id = None
                    if not status.get("armed") and not status.get("active"):
                        self._settle_native_hold()
                if not status.get("armed") and not status.get("management_busy") and \
                        status.get("reason") in (
                            "heater_claim_failed", "heater_program_failed",
                            "heater_lease_renew_failed", "session_expired",
                            "session_revoked"):
                    self._settle_native_hold()
                return status
        except Exception:
            pass
        return self._native_last_status

    def configure_algorithm(self):
        """Copy saved parameters into the native task at its next cycle boundary."""
        if not self._native_required:
            return self.status()
        if not self._native_asset_ready and not self._ensure_native_algorithm():
            raise BrewTemperatureError("algorithm_unavailable",
                                       self._native_error or "algorithm is not loaded")
        status = self._native_command("brew_configure",
            self._native_config_bytes(self._settings), 5000)
        if status.get("command_result") != 0:
            raise BrewTemperatureError("algorithm_configure_failed",
                status.get("reason", "native configuration failed"))
        self._native_last_status = status
        self._native_configure_steam(self._settings, self._enabled,
                                     self._steam_enabled)
        return self.status()

    def reset_learning(self, expected_runtime=None, profile_key=None):
        if expected_runtime is not None and \
                expected_runtime != self.runtime_id:
            raise BrewTemperatureError("stale_runtime",
                "temperature learning reset targets a different runtime")
        if not self._native_required:
            raise BrewTemperatureError("native_brew_unavailable",
                "native temperature learning is unavailable")
        reset = getattr(self.transport, "temperature_learning_reset", None)
        if not callable(reset):
            raise BrewTemperatureError("temperature_learning_unavailable",
                "native temperature learning reset is unavailable")
        try:
            job_id = reset(profile_key)
        except Exception as exc:
            raise BrewTemperatureError("temperature_learning_reset_failed",
                                       str(exc))
        return {"state": "queued", "job_id": job_id,
                "reset_pending": True}

    def replace_algorithm(self, module_bytes=None, source="image"):
        """Load the image, or explicitly hotload SD code until the next reboot.

        Passing module bytes stages and loads them from SD in this operation.
        The source choice is never saved with settings.
        """
        if not self._native_required:
            raise BrewTemperatureError("native_brew_unavailable",
                                       "native plugin management is required")
        if source not in ("image", "sd"):
            raise BrewTemperatureError("invalid_algorithm_source",
                                       "algorithm source must be image or sd")
        hold = self._native_hold()
        if module_bytes is not None:
            self._native_transfer_module(module_bytes, 5000)
            source = "sd"
        args = (self._native_config_bytes(self._settings), 5000,
                source == "sd")
        if source == "sd":
            prepared = self._native_driver.brew_asset_prepare()
            if not isinstance(prepared, dict) or prepared.get("state") != "present":
                raise BrewTemperatureError("algorithm_sd_unavailable",
                                           "custom SD algorithm is not ready")
        status = self._native_command("brew_replace", *args)
        self._native_asset_ready = status.get("loaded") is True
        if self._native_asset_ready:
            self._native_configure_steam(self._settings, False,
                                         self._steam_enabled)
        self._native_last_status = status
        self._enabled = False
        self._armed = False
        self._phase = "disarmed"
        self._reason = status.get("reason", "module_replaced")
        self._native_asset_ready = bool(status.get("loaded"))
        self._native_attempted = True
        self._native_error = None if self._native_asset_ready else self._reason
        if hold is not None:
            try:
                self.control._native_brew_hold_settle(
                    hold.get("session_id"), hold.get("owner_id"))
            except Exception:
                pass
        if status.get("command_result") != 0 or not self._native_asset_ready:
            raise BrewTemperatureError("algorithm_load_failed", self._reason)
        return self.status()

    def arm_algorithm(self):
        return self.set_enabled(True)

    def disarm_algorithm(self):
        return self.set_enabled(False)

    @staticmethod
    def _known_idle_timer_state(timer_state):
        return timer_state in ("off", "warming", "cooling", "ready", "last-shot",
                               "cleaning")

    @staticmethod
    def _native_time(value):
        return isinstance(value, int) and not isinstance(value, bool) and value >= 0

    def set_enabled(self, enabled):
        if type(enabled) is not bool:
            raise BrewTemperatureError("invalid_enabled", "enabled must be boolean")
        if enabled:
            return self._set_enabled_state(True, None)
        self._acquire()
        try:
            self._enable_generation += 1
            generation = self._enable_generation
        finally:
            self._release()
        return self._set_enabled_state(False, generation)

    def set_steam_enabled(self, enabled):
        if type(enabled) is not bool:
            raise BrewTemperatureError("invalid_steam_enabled",
                                       "steam enabled must be boolean")
        self._acquire()
        try:
            self._enable_generation += 1
            generation = self._enable_generation
        finally:
            self._release()
        return self._set_steam_enabled_state(enabled, generation)

    def set_preheat_enabled(self, enabled):
        if type(enabled) is not bool:
            raise BrewTemperatureError("invalid_preheat_enabled",
                                       "preheat enabled must be boolean")
        self._acquire()
        try:
            self._enable_generation += 1
            generation = self._enable_generation
        finally:
            self._release()
        return self._set_preheat_enabled_state(enabled, generation)

    def _set_steam_enabled_state(self, enabled, generation):
        self._acquire()
        try:
            if generation != self._enable_generation:
                return self._status_locked()
            if not self._available or self._storage_uncertain:
                raise BrewTemperatureError("settings_unavailable",
                    self._error or "custom settings are unavailable")

            if enabled and self._steam_target_mirror_error:
                raise BrewTemperatureError("steam_target_mirror_failed",
                    self._steam_target_mirror_error)
            settings = dict(self._settings)
            brew_enabled = self._enabled
        finally:
            self._release()

        if self._native_required:
            if not self._native_asset_ready and \
                    not self._ensure_native_algorithm():
                raise BrewTemperatureError("algorithm_unavailable",
                    self._native_error or "algorithm is not loaded")
            self._native_configure_steam(settings, brew_enabled, enabled)
            self._ensure_native_owner_armed()

        self._acquire()
        try:
            if generation != self._enable_generation:
                return self._status_locked()
            self._steam_enabled = enabled
            self._armed = self._native_required or self._enabled or \
                self._steam_enabled or self._preheat_enabled
            if self._armed:
                self._phase = "armed"
                self._reason = "steam_override_enabled" if enabled else \
                    "waiting_for_brew_start"
            else:
                self._phase = "disabled"
                self._reason = "disabled"
        finally:
            self._release()
        if not self._save_steam_enabled_preference(enabled):
            if self._native_required and self._native_asset_ready:
                try:
                    self._native_configure_steam(settings, brew_enabled, False)
                    self._ensure_native_owner_armed()
                except Exception:
                    self._settle_native_hold()
            self._acquire()
            try:
                self._steam_enabled = False
                self._armed = self._native_required or self._enabled or \
                    self._preheat_enabled
                if not self._armed:
                    self._phase = "disabled"
                    self._reason = "steam_enabled_preference_write_failed"
            finally:
                self._release()
            raise BrewTemperatureError("steam_enabled_preference_write_failed",
                self._steam_enabled_preference_error or "preference write failed")
        return self.status()

    def _set_preheat_enabled_state(self, enabled, generation):
        self._acquire()
        try:
            if generation != self._enable_generation:
                return self._status_locked()
            if not self._available or self._storage_uncertain:
                raise BrewTemperatureError("settings_unavailable",
                    self._error or "custom settings are unavailable")

            settings = dict(self._settings)
        finally:
            self._release()

        if self._native_required:
            if not self._native_asset_ready and \
                    not self._ensure_native_algorithm():
                raise BrewTemperatureError("algorithm_unavailable",
                    self._native_error or "algorithm is not loaded")
            self._native_configure_preheat(settings, enabled)
            self._ensure_native_owner_armed()

        self._acquire()
        try:
            if generation != self._enable_generation:
                return self._status_locked()
            self._preheat_enabled = enabled
            self._armed = self._native_required or self._enabled or \
                self._steam_enabled or self._preheat_enabled
            if self._armed:
                self._phase = "armed"
                self._reason = "preheat_override_enabled" if enabled else \
                    "waiting_for_brew_start"
            else:
                self._phase = "disabled"
                self._reason = "disabled"
        finally:
            self._release()
        if not self._save_preheat_enabled_preference(enabled):
            if self._native_required and self._native_asset_ready:
                try:
                    self._native_configure_preheat(settings, False)
                    self._ensure_native_owner_armed()
                except Exception:
                    self._settle_native_hold()
            self._acquire()
            try:
                self._preheat_enabled = False
                self._armed = self._native_required or self._enabled or \
                    self._steam_enabled
                if not self._armed:
                    self._phase = "disabled"
                    self._reason = "preheat_enabled_preference_write_failed"
            finally:
                self._release()
            raise BrewTemperatureError(
                "preheat_enabled_preference_write_failed",
                self._preheat_enabled_preference_error or
                "preference write failed")
        return self.status()

    def _set_enabled_state(self, enabled, generation):
        if self._native_required:
            return self._set_native_enabled_state(enabled, generation)
        if not enabled:
            self._disable("disabled", expected_generation=generation)
            self._save_enabled_preference(False)
            return self.status()
        try:
            snapshot = self.transport.snapshot()
        except Exception:
            snapshot = {}
        native_now = snapshot.get("monotonic_us") if isinstance(snapshot, dict) else None
        timer_state = snapshot.get("timer_state") if isinstance(snapshot, dict) else None
        self._acquire()
        try:
            if generation is not None and generation != self._enable_generation:
                return self._status_locked()
            if not self._available or self._storage_uncertain:
                raise BrewTemperatureError("settings_unavailable",
                    self._error or "custom settings are unavailable")

            if self._mirror_error:
                raise BrewTemperatureError("target_mirror_failed", self._mirror_error)
            if not custom_raw_target_allowed(self._settings):
                raise BrewTemperatureError("raw_target_out_of_range",
                    "brew target plus E exceeds the custom raw boiler limit")
            if generation is None:
                self._enable_generation += 1
                generation = self._enable_generation
            self._enabled = True
            self._armed = True
            self._phase = "armed"
            self._reason = "waiting_for_brew_start"
            self._reset_runtime_state()
            self._awaiting_start = True
            self._arm_native_us = native_now if self._native_time(native_now) else None
            self._native_now_us = self._arm_native_us
            self._idle_ready = self._known_idle_timer_state(timer_state)
            self._blocked_until_idle = not self._idle_ready
            if timer_state == "shot":
                self._reason = "wait_for_extraction_to_end"
            elif not self._idle_ready:
                self._reason = "waiting_for_known_idle"
        finally:
            self._release()
        self._reset_subscriptions(expected_generation=generation)
        self._save_enabled_preference(True)
        return self.status()

    def _set_native_enabled_state(self, enabled, generation):
        if not enabled:
            if not self._native_asset_ready:
                self._ensure_native_algorithm()
            if self._native_asset_ready:
                self._native_configure_steam(self._settings, False,
                                             self._steam_enabled)
            if self._native_asset_ready:
                self._ensure_native_owner_armed()
            self._acquire()
            try:
                if generation is not None and generation != self._enable_generation:
                    return self._status_locked()
                self._enabled = False
                self._armed = True
                self._phase = "armed"
                self._reason = "waiting_for_brew_start"
            finally:
                self._release()
            self._save_enabled_preference(False)
            return self.status()
        self._acquire()
        try:
            if generation is not None and generation != self._enable_generation:
                return self._status_locked()
            if not self._available or self._storage_uncertain:
                raise BrewTemperatureError("settings_unavailable",
                    self._error or "custom settings are unavailable")

            if self._mirror_error:
                raise BrewTemperatureError("target_mirror_failed", self._mirror_error)
            if not custom_raw_target_allowed(self._settings):
                raise BrewTemperatureError("raw_target_out_of_range",
                    "brew target plus E exceeds the custom raw boiler limit")
            settings = dict(self._settings)
            if generation is None:
                self._enable_generation += 1
                generation = self._enable_generation
        finally:
            self._release()
        if not self._native_asset_ready and not self._ensure_native_algorithm():
            raise BrewTemperatureError("algorithm_unavailable",
                                       self._native_error or "algorithm is not loaded")
        self._native_configure_steam(settings, True, self._steam_enabled)
        self._ensure_native_owner_armed()
        result = self._native_last_status
        if not isinstance(result, dict):
            result = {}
        self._acquire()
        try:
            if generation != self._enable_generation:
                # A later disable won the request race; revoke this arm before
                # returning the newer state to the caller.
                superseded = True
            else:
                superseded = False
                self._enabled = True
                self._armed = True
                self._phase = result.get("phase", "waiting_for_idle")
                self._reason = result.get("reason", "waiting_for_idle")
                self._reset_runtime_state()
        finally:
            self._release()
        if superseded:
            self._native_configure_steam(settings, False, self._steam_enabled)
            self._acquire()
            try:
                self._enabled = False
                self._armed = True
                self._phase = "armed"
                self._reason = "waiting_for_brew_start"
            finally:
                self._release()
        else:
            self._save_enabled_preference(True)
        return self.status()

    def _retain_pending_releases_locked(self):
        releases = [action for action in self._pending_control_actions
                    if action.get("op") == "release"]
        self._pending_control_actions = releases
        self._control_actions_pending = bool(releases)

    def _reset_runtime_state(self):
        self._claim_pending_generation = None
        self._retain_pending_releases_locked()
        self._gicar = {}
        self._lcc = {}
        self._last_gicar_rx_us = None
        self._last_lcc_rx_us = None
        self._last_rx_by_direction = {}
        self._lcc_rx_by_signal = {}
        self._last_sensor_rx_us = None
        self._latest_native_rx_us = None
        self._last_sensor_event_sequence = None
        self._sensor_temperature_c = None
        self._sensor_age_ms = None
        self._last_control_rx_us = None
        self._last_control_temperature_c = None
        self._integral = 0.0
        self._filtered_derivative = 0.0
        self._pid_duty = 0.0
        self._feedforward_duty = 0.0
        self._demand = 0.0
        self._estimated_flow_ml_s = 0.0
        self._window_origin_us = None
        self._last_program_tick = None
        self._last_renew_tick = None
        self._last_successful_renew_tick = None
        self._last_successful_renew_gap_ms = None
        self._max_successful_renew_gap_ms = None
        self._last_program_value = None
        self._start_rx_us = None
        self._pending_brew_rise_rx_us = None
        self._cleaning_mode_seen = False
        self._cleaning_release_seen = False
        self._arm_native_us = None
        self._native_now_us = None
        self._logical_shot_active = False
        self._idle_ready = False
        self._blocked_until_idle = False
        self._brew_button_down = False
        self._pump_on = False
        self._valve_on = False
        self._touch_or_mode_blocked = False
        self._input_dirty = False

    def _cleanup_deactivated_resources(self, claim, subscriptions, generation):
        self._close_subscription_handles(subscriptions)
        if claim is None:
            return
        try:
            defer = getattr(self.control, "defer_claim_release", None)
            if callable(defer):
                released = defer(claim)
                if released:
                    return
            else:
                claim.release()
                return
        except Exception:
            pass
        # The independent native lease restores stock output if release
        # cannot be queued or confirmed. Do not overwrite a newer request.
        self._acquire()
        try:
            if self._enable_generation == generation and not self._enabled:
                self._reason = "claim_release_pending"
        finally:
            self._release()

    def _disable(self, reason, expected_generation=None, expected_revision=None):
        if self._native_required:
            self._acquire()
            try:
                if expected_generation is not None and \
                        expected_generation != self._enable_generation:
                    return self._status_locked()
                if expected_revision is not None and \
                        expected_revision != self._revision:
                    return self._status_locked()
                self._enabled = False
                self._armed = False
                hold = self._native_hold()
            finally:
                self._release()
            try:
                status = self._native_command("brew_disarm", 5000)
            except BrewTemperatureError:
                if hold is not None:
                    try:
                        self.control._revoke_native_brew_hold(
                            hold.get("session_id"), "disarm_failed",
                            "brew_temperature._disable")
                    except Exception:
                        pass
                raise
            if status.get("command_result") != 0 or status.get("armed") is True:
                raise BrewTemperatureError("native_disarm_failed",
                    status.get("reason", "native disarm was not acknowledged"))
            self._native_last_status = status
            self._phase = "disabled"
            self._reason = reason
            if hold is not None:
                try:
                    self.control._native_brew_hold_settle(
                        hold.get("session_id"), hold.get("owner_id"))
                except Exception:
                    pass
            return self.status()
        claim = None
        subscriptions = ()
        generation = None
        self._acquire()
        try:
            if expected_generation is not None and \
                    expected_generation != self._enable_generation:
                return
            if expected_revision is not None and \
                    expected_revision != self._revision:
                return
            claim, subscriptions = self._deactivate_locked(reason)
            generation = self._enable_generation
        finally:
            self._release()
        self._cleanup_deactivated_resources(claim, subscriptions, generation)

    def _deactivate_locked(self, reason):
        self._enabled = False
        self._armed = False
        self._phase = "disabled"
        self._reason = reason
        claim = self._claim
        self._claim = None
        self._claim_pending_generation = None
        subscriptions = self._detach_subscriptions_locked()
        self._reset_runtime_state()
        return claim, subscriptions
