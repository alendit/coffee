"""Native profile sampling and transport status projection."""

try:
    from .native_transport_core import (
        CAPTURE_SCHEMA_REVISION,
        MAX_OTA_IMAGE_BYTES,
        NativeTransportError,
        TRANSPORT_REVISION
    )
except ImportError:
    from native_transport_core import (
        CAPTURE_SCHEMA_REVISION,
        MAX_OTA_IMAGE_BYTES,
        NativeTransportError,
        TRANSPORT_REVISION
    )

try:
    from .hardware_profile import (
        ProfileError,
        decode_profile,
        profile_revision,
        validate_profile
    )
except ImportError:
    from hardware_profile import (
        ProfileError,
        decode_profile,
        profile_revision,
        validate_profile
    )

def _profile_baseline(raw, reset_detected=False, reset_reason=None,
                      counter_wrap_detected=False,
                      task_identity_ambiguous=False,
                      task_generation_wrapped=False,
                      baseline_reason=None):
    rows = []
    for row in raw.get("tasks", ()):
        item = dict(row)
        item["delta_us"] = None
        item["delta_valid"] = False
        item["cpu_share_percent"] = None
        rows.append(item)
    result = {
        "ok": True,
        "busy": False,
        "runtime_id": raw.get("runtime_id", ""),
        "boot_identity_available": bool(raw.get("runtime_id")),
        "sampled_at_us": raw.get("sampled_at_us", 0),
        "interval_us": 0,
        "snapshot_us": raw.get("snapshot_us", 0),
        "native_total_us": raw.get("native_total_us", 0),
        "counter_hz": raw.get("counter_hz", 1000000),
        "clock": raw.get("clock", "esp_timer_since_boot_us"),
        "counter_bits": raw.get("counter_bits", 64),
        "task_list_generation": raw.get("task_list_generation", 0),
        "task_list_generation_bits": raw.get(
            "task_list_generation_bits", 32),
        "task_id_bits": raw.get("task_id_bits", 32),
        "task_count": raw.get("task_count", len(rows)),
        "capacity": raw.get("capacity", 0),
        "core_count": raw.get("core_count", 2),
        "counter_valid": bool(raw.get("counter_valid", False)),
        "baseline_only": True,
        "complete": False,
        "baseline_reason": baseline_reason,
        "reset_detected": bool(reset_detected),
        "reset_reason": reset_reason,
        "boot_changed": reset_reason == "runtime_id_changed",
        "counter_wrap_detected": bool(counter_wrap_detected),
        "task_identity_ambiguous": bool(task_identity_ambiguous),
        "task_generation_changed": False,
        "task_generation_wrapped": bool(task_generation_wrapped),
        "task_set_changed": False,
        "transient_task_churn": False,
        "created_ids": [],
        "deleted_ids": [],
        "counter_wrap_ids": [],
        "normalization": "delta_us / (interval_us * core_count)",
        "isr_accounting": "charged_to_interrupted_task",
        "tasks": rows,
    }
    return result

def _runtime_profile_sample(raw, previous):
    """Compute per-task interval deltas from a bounded native snapshot."""
    raw_tasks = raw.get("tasks", ())
    current_by_id = {}
    duplicate_ids = []
    for row in raw_tasks:
        task_id = row.get("id")
        if task_id in current_by_id:
            duplicate_ids.append(task_id)
        current_by_id[task_id] = row

    runtime_id = raw.get("runtime_id", "")
    sampled_at_us = raw.get("sampled_at_us", 0)
    if previous is None:
        return _profile_baseline(raw), raw
    if not runtime_id:
        return _profile_baseline(raw, reset_reason="boot_identity_unavailable"), raw
    if runtime_id != previous.get("runtime_id"):
        return _profile_baseline(raw, reset_detected=True,
                                 reset_reason="runtime_id_changed"), raw
    if sampled_at_us < previous.get("sampled_at_us", 0):
        return _profile_baseline(raw, reset_detected=True,
                                 reset_reason="timebase_decreased",
                                 counter_wrap_detected=True), raw
    if not raw.get("counter_valid", False):
        return _profile_baseline(raw, reset_detected=True,
                                 reset_reason="kernel_counter_discontinuity"), raw
    if not previous.get("counter_valid", True):
        return _profile_baseline(
            raw, baseline_reason="previous_counter_discontinuity"), raw
    if duplicate_ids:
        return _profile_baseline(raw, task_identity_ambiguous=True), raw

    previous_tasks = {}
    previous_duplicate_ids = []
    for row in previous.get("tasks", ()):
        task_id = row.get("id")
        if task_id in previous_tasks:
            previous_duplicate_ids.append(task_id)
        previous_tasks[task_id] = row
    if previous_duplicate_ids:
        return _profile_baseline(raw, task_identity_ambiguous=True), raw

    current_generation = raw.get("task_list_generation", 0)
    previous_generation = previous.get("task_list_generation", 0)
    generation_bits = raw.get("task_list_generation_bits", 32)
    generation_mask = (1 << generation_bits) - 1
    generation_delta = (current_generation - previous_generation) & generation_mask
    generation_changed = generation_delta != 0
    generation_wrapped = current_generation < previous_generation
    if generation_wrapped:
        return _profile_baseline(raw, task_identity_ambiguous=True,
                                 task_generation_wrapped=True), raw

    previous_ids = list(previous_tasks.keys())
    current_ids = list(current_by_id.keys())
    created_ids = [task_id for task_id in current_ids
                   if task_id not in previous_tasks]
    deleted_ids = [task_id for task_id in previous_ids
                   if task_id not in current_by_id]
    task_set_changed = bool(created_ids or deleted_ids)
    elapsed_us = sampled_at_us - previous.get("sampled_at_us", 0)
    core_count = raw.get("core_count", 0)
    counter_wrap_ids = []
    rows = []
    for row in raw_tasks:
        item = dict(row)
        old = previous_tasks.get(row.get("id"))
        delta_us = None
        if old is not None:
            old_runtime = old.get("runtime_us", 0)
            current_runtime = row.get("runtime_us", 0)
            if current_runtime < old_runtime:
                counter_wrap_ids.append(row.get("id"))
            else:
                delta_us = current_runtime - old_runtime
        delta_valid = delta_us is not None and elapsed_us > 0
        item["delta_us"] = delta_us
        item["delta_valid"] = delta_valid
        if delta_valid and core_count > 0:
            item["cpu_share_percent"] = (
                float(delta_us) * 100.0 /
                (float(elapsed_us) * float(core_count)))
        else:
            item["cpu_share_percent"] = None
        rows.append(item)

    counter_wrap_detected = bool(counter_wrap_ids)
    complete = (elapsed_us > 0 and core_count > 0 and
                not generation_changed and not task_set_changed and
                not counter_wrap_detected)
    result = {
        "ok": True,
        "busy": False,
        "runtime_id": runtime_id,
        "boot_identity_available": True,
        "sampled_at_us": sampled_at_us,
        "interval_us": elapsed_us,
        "snapshot_us": raw.get("snapshot_us", 0),
        "native_total_us": raw.get("native_total_us", 0),
        "counter_hz": raw.get("counter_hz", 1000000),
        "clock": raw.get("clock", "esp_timer_since_boot_us"),
        "counter_bits": raw.get("counter_bits", 64),
        "task_list_generation": current_generation,
        "task_list_generation_bits": generation_bits,
        "task_id_bits": raw.get("task_id_bits", 32),
        "task_list_generation_delta": generation_delta,
        "task_count": raw.get("task_count", len(rows)),
        "capacity": raw.get("capacity", 0),
        "core_count": core_count,
        "counter_valid": True,
        "baseline_only": False,
        "complete": complete,
        "baseline_reason": None,
        "reset_detected": False,
        "reset_reason": None,
        "boot_changed": False,
        "counter_wrap_detected": counter_wrap_detected,
        "counter_wrap_ids": counter_wrap_ids,
        "task_identity_ambiguous": False,
        "task_generation_changed": generation_changed,
        "task_generation_wrapped": False,
        "task_set_changed": task_set_changed,
        "transient_task_churn": generation_changed and not task_set_changed,
        "created_ids": created_ids,
        "deleted_ids": deleted_ids,
        "normalization": "delta_us / (interval_us * core_count)",
        "isr_accounting": "charged_to_interrupted_task",
        "tasks": rows,
    }
    return result, raw


class _NativeTransportProfileMixin:
    def _profile(self):
        if not isinstance(self.profile_revision, str) or \
                len(self.profile_revision) != 64:
            raise NativeTransportError("profile_invalid",
                                       "hardware profile revision is unavailable")
        profile = dict(self._hardware_profile)
        status = profile.pop("status", "valid")
        if status != "valid":
            raise NativeTransportError("profile_invalid",
                                       "hardware profile is not valid")
        try:
            validate_profile(profile)
        except ProfileError as exc:
            raise NativeTransportError("profile_invalid", str(exc))
        if not isinstance(self._profile_bytes, bytes) or \
                profile_revision(self._profile_bytes) != self.profile_revision:
            raise NativeTransportError("stale_profile",
                                       "hardware profile bytes do not match their revision")
        try:
            decoded = decode_profile(self._profile_bytes)
        except ProfileError as exc:
            raise NativeTransportError("profile_invalid", str(exc))
        if decoded != profile:
            raise NativeTransportError("stale_profile",
                                       "loaded profile differs from its revisioned bytes")
        return profile

    def _bench_ports(self):
        try:
            profile = self._profile()
            if profile["mode"] != "bench" or \
                    profile["machine_io_enabled"] is not True:
                raise NativeTransportError(
                    "bench_profile_required",
                    "native UART start requires a validated bench profile")
            values = []
            for name in ("lcc", "gicar"):
                item = profile["interfaces"][name]
                if item["enabled"] is not True:
                    raise NativeTransportError(
                        "bench_profile_required",
                        "%s UART is not enabled in the bench profile" % name)
                parity = {None: None, "even": 0, "odd": 1}[item["parity"]]
                values.append((item["id"], item["rx"], item["tx"],
                               item["baudrate"], item["bits"], parity,
                               item["stop"], item["invert_rx"],
                               item["invert_tx"]))
        except NativeTransportError:
            self._bench_status_profile_ready = False
            raise
        self._bench_status_profile_ready = True
        return values

    def _bench_profile_ready_for_status(self):
        if self._bench_status_profile_ready is None:
            try:
                self._bench_ports()
            except NativeTransportError:
                pass
        return self._bench_status_profile_ready is True

    def _require_driver(self):
        if self._native_driver is None:
            raise NativeTransportError(
                "native_module_unavailable",
                "native data-plane support is absent from this firmware image")
        return self._native_driver

    def start_data_plane(self):
        driver = self._require_driver()
        try:
            driver.data_start(self.runtime_id, self.profile_revision)
        except Exception as exc:
            raise NativeTransportError("native_data_start_failed", str(exc))
        return self.data_status()

    def _control_owner_wake(self):
        try:
            self._require_driver().control_owner_wake()
        except Exception as exc:
            raise NativeTransportError("native_control_owner_wake_failed",
                                       str(exc))

    def _wake_asyncio_main_task(self):
        try:
            self._require_driver().asyncio_wake_main_task()
        except Exception as exc:
            raise NativeTransportError("native_asyncio_wake_failed", str(exc))

    def _control_owner_wait(self, timeout_ms=None):
        try:
            return self._require_driver().control_owner_wait(timeout_ms)
        except Exception as exc:
            raise NativeTransportError("native_control_owner_wait_failed",
                                       str(exc))

    def startup_confirmed(self):
        """Record successful application health without affecting boot."""
        try:
            self._require_driver().startup_confirmed()
        except Exception:
            # Startup diagnostics are optional and must not gate health or OTA.
            return False
        return True

    def start(self, expected_profile_revision):
        """Queue native UART startup against the exact loaded bench profile."""
        if expected_profile_revision != self.profile_revision:
            raise NativeTransportError(
                "stale_profile",
                "expected profile revision does not match the loaded profile")
        ports = self._bench_ports()
        driver = self._require_driver()
        try:
            driver.start(ports[0], ports[1], self.profile_revision,
                         expected_profile_revision, self.runtime_id)
        except Exception as exc:
            raise NativeTransportError("native_start_failed", str(exc))
        return self.status()

    def stop(self):
        driver = self._require_driver()
        try:
            driver.stop()
        except Exception as exc:
            raise NativeTransportError("native_stop_failed", str(exc))
        return self.status()

    def status(self):
        driver = self._require_driver()
        try:
            value = dict(driver.status())
        except Exception as exc:
            raise NativeTransportError("native_status_failed", str(exc))
        value["runtime_id"] = self.runtime_id
        value["profile_revision"] = self.profile_revision
        value["transport_revision"] = TRANSPORT_REVISION
        value["capture_schema_revision"] = CAPTURE_SCHEMA_REVISION
        profile_available = value.get("runtime_profile_available")
        if profile_available is None:
            profile_available = callable(
                getattr(driver, "profile_snapshot", None))
        value["runtime_profile_available"] = bool(profile_available)
        value["machine_io_enabled"] = self._hardware_profile.get(
            "machine_io_enabled", False)
        bench_profile_ready = self._bench_profile_ready_for_status()
        value["generated_command_available"] = bool(
            bench_profile_ready and value.get("state") == "running" and
            value.get("stopped") is False and
            callable(getattr(driver, "enqueue_command", None)))
        return value

    def live_status(self):
        driver = self._require_driver()
        try:
            value = dict(driver.live_status())
        except Exception as exc:
            raise NativeTransportError("native_live_status_failed", str(exc))
        return {
            "state": value.get("state", "unknown"),
            "generated_command_available": bool(
                self._bench_profile_ready_for_status() and
                value.get("state") == "running" and
                value.get("generated_command_available") is True and
                callable(getattr(driver, "enqueue_command", None))),
        }

    def snapshot(self):
        try:
            return dict(self._require_driver().snapshot())
        except Exception as exc:
            raise NativeTransportError("native_snapshot_failed", str(exc))

    def data_status(self):
        try:
            return dict(self._require_driver().data_status())
        except Exception as exc:
            raise NativeTransportError("native_data_status_failed", str(exc))

    def uart_capture_settings(self, enabled=None):
        if enabled is not None and type(enabled) is not bool:
            raise NativeTransportError("invalid_uart_capture", "enabled must be boolean")
        try:
            method = self._require_driver().uart_capture_settings
            return dict(method() if enabled is None else method(enabled))
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("uart_capture_settings_failed", str(exc))

    def set_sound_settings(self, volume, muted):
        self._require_driver().sound_configure(volume, muted)

    def set_display_sleep_settings(self, enabled, scheduled, start_minute, end_minute):
        self._require_driver().display_sleep_configure(
            enabled, scheduled, start_minute, end_minute)

    def flow_debug_capture_settings(self, enabled=None):
        if enabled is not None and type(enabled) is not bool:
            raise NativeTransportError("invalid_flow_debug_capture",
                                       "enabled must be boolean")
        try:
            method = self._require_driver().flow_debug_capture_settings
            return dict(method() if enabled is None else method(enabled))
        except NativeTransportError:
            raise
        except Exception as exc:
            raise NativeTransportError("flow_debug_capture_settings_failed",
                                       str(exc))

    def storage_failure_diagnostics(self):
        empty = {"first_capture_failure": None,
                 "first_shot_store_failure": None}
        try:
            getter = getattr(self._require_driver(),
                             "storage_failure_diagnostics", None)
            if not callable(getter):
                return empty
            value = getter()
        except Exception:
            return empty
        if not isinstance(value, dict):
            return empty
        return {name: value.get(name) for name in empty}

    def resource_heap_snapshot(self):
        """Read resource-only native PSRAM metrics without expanding data_status."""
        try:
            value = self._require_driver().resource_heap_snapshot()
        except Exception as exc:
            return {"psram_heap_available": False,
                    "psram_heap_free_bytes": None,
                    "psram_heap_min_free_bytes": None,
                    "psram_heap_largest_free_block": None,
                    "error": type(exc).__name__}
        if not isinstance(value, dict):
            return {"psram_heap_available": False,
                    "psram_heap_free_bytes": None,
                    "psram_heap_min_free_bytes": None,
                    "psram_heap_largest_free_block": None,
                    "error": "resource_heap_snapshot_invalid"}
        return dict(value)

    def live_data_status(self):
        try:
            value = dict(self._require_driver().live_data_status())
        except Exception as exc:
            raise NativeTransportError("native_live_data_status_failed", str(exc))
        fields = ("shot_history_revision", "active_path",
                  "shot_live_phase", "shot_live_id",
                  "shot_live_has_machine_end", "shot_live_start_monotonic_us",
                  "shot_live_machine_end_us", "shot_live_has_cup_onset",
                  "shot_live_cup_onset_us", "shot_live_has_bloom_start_us",
                  "shot_live_bloom_start_us", "shot_live_has_bloom_end_us",
                  "shot_live_bloom_end_us",
                  "shot_live_has_normal_brew_start_us",
                  "shot_live_normal_brew_start_us",
                  "shot_live_preinfusion_failure_reason",
                  "shot_live_preinfusion_stop_request_failed",
                  "shot_live_scale_eligible",
                  "shot_live_has_last_weight_delta",
                  "shot_live_last_weight_delta_cg",
                  "shot_live_scale_quality_flags",
                  "shot_live_scale_tail_reason",
                  "shot_live_tail_deadline_us", "native_request_valid",
                  "native_request_requested_monotonic_us",
                  "native_request_shot_id")
        return {name: value[name] for name in fields if name in value}

    def usb_ota_poc_status(self):
        try:
            return dict(self._require_driver().usb_ota_poc_status())
        except Exception as exc:
            raise NativeTransportError("usb_ota_poc_status_failed", str(exc))

    def usb_ota_poc_http_receive_begin(self, machine_off, size, sha256,
                                       release_id):
        if machine_off is not True:
            raise NativeTransportError(
                "machine_off_required",
                "confirm that the coffee machine is off before dual-slot upload")
        if isinstance(size, bool) or not isinstance(size, int) or \
                not 1 <= size <= MAX_OTA_IMAGE_BYTES:
            raise NativeTransportError("invalid_ota_size",
                                       "firmware size exceeds the main slot")
        self._ota_identity(sha256, "sha256")
        self._ota_identity(release_id, "release_id")
        try:
            return dict(self._require_driver().usb_ota_poc_http_receive_begin(
                True, size, sha256, release_id))
        except Exception as exc:
            raise NativeTransportError("ota_upload_rejected", str(exc))

    def usb_ota_poc_http_receive_stream(self, transaction_id, offset,
                                        socket_fd, prefix, length):
        self._ota_identity(transaction_id, "transaction_id")
        if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
            raise NativeTransportError("invalid_ota_offset",
                                       "OTA offset must be nonnegative")
        if isinstance(socket_fd, bool) or not isinstance(socket_fd, int) or \
                socket_fd < 0 or not isinstance(prefix, bytes) or \
                len(prefix) > 512 or isinstance(length, bool) or \
                not isinstance(length, int) or not 1 <= length <= 1024 * 1024 or \
                len(prefix) > length:
            raise NativeTransportError("invalid_ota_stream",
                                       "OTA stream is outside bounds")
        try:
            return dict(self._require_driver().usb_ota_poc_http_receive_stream(
                transaction_id, offset, socket_fd, prefix, length))
        except Exception as exc:
            raise NativeTransportError("ota_upload_rejected", str(exc))

    def usb_ota_poc_http_receive_complete(self, transaction_id):
        self._ota_identity(transaction_id, "transaction_id")
        try:
            return dict(self._require_driver().usb_ota_poc_http_receive_complete(
                transaction_id))
        except Exception as exc:
            raise NativeTransportError("ota_finalize_rejected", str(exc))

    def usb_ota_poc_http_receive_abort(self, transaction_id):
        self._ota_identity(transaction_id, "transaction_id")
        try:
            return self._require_driver().usb_ota_poc_http_receive_abort(
                transaction_id) is True
        except Exception as exc:
            raise NativeTransportError("ota_upload_rejected", str(exc))

    def usb_ota_poc_activate_expected(self, machine_off, generation, slot,
                                      size, sha256, release_id):
        if machine_off is not True:
            raise NativeTransportError(
                "machine_off_required",
                "confirm that the coffee machine is off before activation")
        if isinstance(generation, bool) or not isinstance(generation, int) or \
                not 1 <= generation <= 0xffffffff:
            raise NativeTransportError("invalid_ota_generation",
                                       "READY generation is outside bounds")
        if isinstance(slot, bool) or not isinstance(slot, int) or slot not in (0, 1):
            raise NativeTransportError("invalid_ota_slot",
                                       "dual-slot candidate must be slot 0 or 1")
        if isinstance(size, bool) or not isinstance(size, int) or \
                not 1 <= size <= MAX_OTA_IMAGE_BYTES:
            raise NativeTransportError("invalid_ota_size",
                                       "firmware size exceeds the main slot")
        self._ota_identity(sha256, "sha256")
        self._ota_identity(release_id, "release_id")
        try:
            return dict(self._require_driver().usb_ota_poc_activate_expected(
                True, generation, slot, size, sha256, release_id))
        except Exception as exc:
            raise NativeTransportError("ota_activation_rejected", str(exc))

    def profile_role(self, role):
        try:
            register = getattr(self._require_driver(), "profile_role", None)
            if not callable(register):
                return False
            return register(role) is not False
        except Exception:
            # Profiling labels must not change worker availability.
            return False

    def runtime_profile_snapshot(self):
        lock = self._profile_lock
        if lock is not None and not lock.acquire(0):
            return {"ok": False, "busy": True}
        try:
            driver = self._require_driver()
            snapshot = getattr(driver, "profile_snapshot", None)
            if not callable(snapshot):
                return {"ok": False, "busy": False,
                        "error": "profile_unavailable"}
            try:
                raw = snapshot()
            except Exception as exc:
                raise NativeTransportError("profile_snapshot_failed", str(exc))
            if not isinstance(raw, dict):
                raise NativeTransportError(
                    "profile_snapshot_invalid", "native profile snapshot is not a mapping")
            if raw.get("busy"):
                return {"ok": False, "busy": True}
            if not raw.get("ok"):
                self._profile_previous = None
                return dict(raw)
            if not raw.get("runtime_id"):
                raw = dict(raw)
                raw["runtime_id"] = self.runtime_id
            result, previous = _runtime_profile_sample(
                raw, self._profile_previous)
            self._profile_previous = previous
            return result
        finally:
            if lock is not None:
                lock.release()

    def resource_task_snapshot(self):
        """Return one raw native CPU snapshot without changing profile deltas."""
        try:
            snapshot = getattr(self._require_driver(), "profile_snapshot", None)
            if not callable(snapshot):
                return {"ok": False, "busy": False,
                        "error": "profile_unavailable"}
            value = snapshot()
        except Exception as exc:
            return {"ok": False, "busy": False,
                    "error": type(exc).__name__}
        if not isinstance(value, dict):
            return {"ok": False, "busy": False,
                    "error": "profile_snapshot_invalid"}
        return dict(value)
