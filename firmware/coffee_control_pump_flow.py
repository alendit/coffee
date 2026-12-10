"""Pump-flow persistence, calibration, and learning updates."""

import math

try:
    from . import flow_learning
except ImportError:
    import flow_learning

try:
    from .coffee_control_core import (
        ControlError,
        OUTPUT_STOP_REQUESTS,
        _integer,
        _manual_text,
        _serialize_control_api
    )
except ImportError:
    from coffee_control_core import (
        ControlError,
        OUTPUT_STOP_REQUESTS,
        _integer,
        _manual_text,
        _serialize_control_api
    )

try:
    from .coffee_control_flow_settings import (
        TARGET_FLOW_DEFAULT_SETTINGS,
        TARGET_FLOW_NATIVE_SETTING_FIELDS,
        default_target_flow_learning_state,
        normalize_target_flow_learning_state,
        normalize_target_flow_settings,
        target_flow_native_learning_matches,
        target_flow_native_model_matches,
        target_flow_native_settings_match
    )
except ImportError:
    from coffee_control_flow_settings import (
        TARGET_FLOW_DEFAULT_SETTINGS,
        TARGET_FLOW_NATIVE_SETTING_FIELDS,
        default_target_flow_learning_state,
        normalize_target_flow_learning_state,
        normalize_target_flow_settings,
        target_flow_native_learning_matches,
        target_flow_native_model_matches,
        target_flow_native_settings_match
    )

try:
    from .coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_add,
        _ticks_diff
    )
except ImportError:
    from coffee_control_runtime import (
        _read_ticks_ms as _ticks_ms,
        _ticks_add,
        _ticks_diff
    )

class PumpFlowControl:
    """Own active pump-flow learning and calibration on the control owner."""

    def __init__(self, transport, manual_control, api_guard):
        self.transport = transport
        self.manual_control = manual_control
        self._api_guard = api_guard
        self._pump_flow_requests = []
        self._target_flow_settings_snapshot = None
        self._submit_target_flow_settings = None
        self._pump_flow_initial_settings = dict(TARGET_FLOW_DEFAULT_SETTINGS)
        self._pump_flow_initial_learning_state = \
            default_target_flow_learning_state(TARGET_FLOW_DEFAULT_SETTINGS)
        self._pump_flow_archive = flow_learning.empty(
            TARGET_FLOW_DEFAULT_SETTINGS)
        self._pump_flow_learning_pending = False
        self._pump_flow_learning_retry_ms = None
        self._pump_flow_persistence_state = "unavailable"
        self._pump_flow_storage_state = "unavailable"
        self._pump_flow_persistence_error = "storage_not_bound"
        self._pump_flow_restore_error = None
        self._pump_flow_persistence_revision = 0
        self._pump_flow_scale_provider = None
        self._pump_flow_calibration = {
            "state": "idle", "kind": None, "drive_percent": 0,
            "point_index": 0}
        self._pump_flow_calibration_sequence = 0
        self._pump_flow_calibration_requests = []
        self._pump_flow_observed_shot_id = None
        self._pump_flow_observed_shot_revision = None
        self._pump_flow_learned_save_signature = None
        self._pump_flow_last_learned_save_shot_id = None

    def bind_scale_provider(self, provider):
        self._pump_flow_scale_provider = provider if callable(provider) else None

    def mark_learning_pending(self):
        self._pump_flow_learning_pending = True
        self._pump_flow_learning_retry_ms = None

    def owner_deadlines(self):
        deadlines = []
        calibration = self._pump_flow_calibration
        if isinstance(calibration, dict) and \
                calibration.get("state") == "running":
            deadlines.extend((_ticks_add(calibration["started_ms"], 60000),
                              _ticks_add(
                                  calibration["last_lease_renew_ms"], 4000),
                              calibration["next_ms"]))
            measure_end = calibration.get("measure_end_ms")
            if calibration.get("phase") == "measuring_pressure" and \
                    measure_end is not None:
                deadlines.append(measure_end)
        if self._pump_flow_learning_pending and \
                self._pump_flow_learning_retry_ms is not None:
            deadlines.append(self._pump_flow_learning_retry_ms)
        return deadlines

    def bind_settings_store(self, store):
        snapshot = getattr(store, "target_flow_settings_snapshot", None)
        submit = getattr(store, "submit_target_flow_settings", None)
        if not callable(snapshot) or not callable(submit):
            self._pump_flow_persistence_state = "unavailable"
            self._pump_flow_storage_state = "unavailable"
            self._pump_flow_persistence_error = \
                "target_flow_storage_unavailable"
            self._target_flow_settings_snapshot = None
            self._submit_target_flow_settings = None
            return False
        try:
            loaded = snapshot()
        except Exception as exc:
            loaded = {"state": "unavailable", "storage_state": "unavailable",
                      "error": type(exc).__name__}
        state = loaded.get("state") if isinstance(loaded, dict) else None
        values = loaded.get("settings") if isinstance(loaded, dict) else None
        try:
            values = normalize_target_flow_settings(values)
        except (TypeError, ValueError):
            values = dict(TARGET_FLOW_DEFAULT_SETTINGS)
            if state in ("default", "valid"):
                state = "corrupt"
        try:
            learning = normalize_target_flow_learning_state(
                loaded.get("learning_state"), values)
        except (TypeError, ValueError):
            learning = default_target_flow_learning_state(values)
        if state not in ("default", "valid", "corrupt", "unavailable"):
            state = "unavailable"
        self._target_flow_settings_snapshot = snapshot
        self._submit_target_flow_settings = submit
        archive_reader = getattr(store, "target_flow_learning_archive", None)
        self._pump_flow_initial_settings = dict(values)
        self._pump_flow_initial_learning_state = learning
        archive_blob = archive_reader() if callable(archive_reader) else None
        self._pump_flow_archive = flow_learning.decode(archive_blob, values) \
            if archive_blob is not None else flow_learning.empty(values)
        self._pump_flow_persistence_state = state
        self._pump_flow_storage_state = loaded.get(
            "storage_state", state) if isinstance(loaded, dict) else state
        self._pump_flow_persistence_error = loaded.get("error") \
            if isinstance(loaded, dict) else "invalid_target_flow_storage_state"
        return True

    @_serialize_control_api
    def restore_settings(self):
        try:
            current = self.transport.pump_strength_status()
        except Exception as exc:
            self._pump_flow_restore_error = getattr(
                exc, "code", type(exc).__name__)
            raise ControlError("pump_flow_unavailable", str(exc))
        if not isinstance(current, dict) or not all(key in current for key in
                ("flow_enabled", "flow_delay_ms", "flow_revision",
                 "flow_settings")):
            self._pump_flow_restore_error = "native_target_flow_status_invalid"
            raise ControlError("pump_flow_unavailable",
                               "native target-flow status is unavailable")
        settings = normalize_target_flow_settings(
            self._pump_flow_initial_settings)
        if target_flow_native_settings_match(
                current.get("flow_settings"), settings) and \
                target_flow_native_model_matches(current, settings) and \
                target_flow_native_learning_matches(current,
                    self._pump_flow_initial_learning_state, settings):
            self._pump_flow_persistence_revision = current["flow_revision"]
            self._pump_flow_restore_error = None
            return False
        try:
            self.transport.pump_flow_configure(settings,
                current["flow_revision"],
                self._pump_flow_initial_learning_state)
            restored = self.transport.pump_strength_status()
        except Exception as exc:
            self._pump_flow_restore_error = getattr(
                exc, "code", type(exc).__name__)
            raise ControlError("target_flow_restore_failed", str(exc))
        if not isinstance(restored, dict) or \
                not target_flow_native_settings_match(
                    restored.get("flow_settings"), settings) or \
                not target_flow_native_model_matches(restored, settings):
            self._pump_flow_restore_error = "target_flow_restore_mismatch"
            raise ControlError("target_flow_restore_failed",
                               "restored target-flow settings did not read back")
        if not target_flow_native_learning_matches(restored,
                self._pump_flow_initial_learning_state, settings):
            self._pump_flow_restore_error = "target_flow_learning_restore_mismatch"
            raise ControlError("target_flow_restore_failed",
                "restored target-flow posterior did not read back")
        self._pump_flow_persistence_revision = restored["flow_revision"]
        self._pump_flow_restore_error = None
        return True

    def _sync_pump_flow_persistence(self, stored):
        if not isinstance(stored, dict):
            return
        receipts = {}
        for job in stored.get("jobs", ()):
            if isinstance(job, dict) and type(job.get("job_id")) is int:
                receipts[job["job_id"]] = job
        self._api_guard.acquire()
        try:
            for record in self._pump_flow_requests:
                receipt = receipts.get(record.get("job_id"))
                if receipt is None:
                    continue
                job_state = receipt.get("state")
                if job_state in ("queued", "running"):
                    record["state"] = "pending"
                elif job_state in ("saved", "failed", "unknown"):
                    record["state"] = job_state
                else:
                    continue
                error = receipt.get("error")
                if isinstance(error, dict):
                    record["error"] = dict(error)
                else:
                    record.pop("error", None)
                if receipt.get("revision") != \
                        self._pump_flow_persistence_revision:
                    continue
                if job_state in ("queued", "running"):
                    self._pump_flow_persistence_state = "pending"
                    self._pump_flow_persistence_error = None
                elif job_state == "saved":
                    self._pump_flow_persistence_state = "valid"
                    self._pump_flow_storage_state = "valid"
                    self._pump_flow_persistence_error = None
                elif job_state == "unknown":
                    self._pump_flow_persistence_state = "unknown"
                    self._pump_flow_storage_state = "unknown"
                    self._pump_flow_persistence_error = \
                        error.get("code") if isinstance(error, dict) else \
                        "target_flow_settings_outcome_unknown"
                else:
                    self._pump_flow_persistence_state = "failed"
                    self._pump_flow_persistence_error = \
                        error.get("code") if isinstance(error, dict) else \
                        "target_flow_settings_write_failed"
        finally:
            self._api_guard.release()

    @_serialize_control_api
    def _persist_learned_flow_after_shot(self, pump, settings):
        if pump.get("shot_active") is True:
            shot_id = pump.get("shot_id")
            shot_revision = pump.get("flow_shot_revision")
            if isinstance(shot_id, str) and shot_id:
                self._pump_flow_observed_shot_id = shot_id
                self._pump_flow_observed_shot_revision = shot_revision
            return
        completed_id = pump.get("flow_learning_completed_shot_id")
        completed_revision = pump.get("flow_learning_completed_revision")
        if not isinstance(completed_id, str) or not completed_id or \
                type(completed_revision) is not int:
            return
        self._pump_flow_observed_shot_id = None
        self._pump_flow_observed_shot_revision = None
        self._persist_completed_flow_learning(pump, settings, completed_id,
                                              completed_revision)

    def _persist_completed_flow_learning(self, pump, settings, shot_id,
                                         completed_revision):
        flow_revision = pump.get("flow_revision")
        shot_revision = pump.get("flow_shot_revision")
        if type(flow_revision) is not int or \
                flow_revision != completed_revision or \
                shot_revision != completed_revision or \
                self._pump_flow_last_learned_save_shot_id == shot_id:
            self._pump_flow_last_learned_save_shot_id = shot_id
            return
        try:
            candidate = normalize_target_flow_settings(settings)
            summary = self.transport.pump_flow_shot_fit(shot_id, flow_revision)
            if summary is None:
                return
            archive, learning = flow_learning.append(self._pump_flow_archive,
                candidate, shot_id, summary)
            if learning is None:
                self._pump_flow_last_learned_save_shot_id = shot_id
                return
            learning = normalize_target_flow_learning_state(learning)
            if not self.transport.pump_flow_learning_commit(
                    shot_id, flow_revision, learning):
                return  # A newly started shot or a settings edit wins the fence.
            candidate["drive_exponent"] = learning["mean_drive_exponent"]
            candidate["pressure_coefficient_per_bar"] = \
                learning["mean_pressure_coefficient_per_bar"]
            candidate["delay_ms"] = learning["delay_ms"]
            self._pump_flow_archive = archive
        except (TypeError, ValueError):
            self._pump_flow_last_learned_save_shot_id = shot_id
            return
        previous = self._pump_flow_initial_settings
        previous_learning = self._pump_flow_initial_learning_state
        settings_unchanged = candidate["drive_exponent"] == previous.get(
                "drive_exponent") and \
            candidate["pressure_coefficient_per_bar"] == previous.get(
                "pressure_coefficient_per_bar") and \
            candidate["delay_ms"] == previous.get("delay_ms")
        if settings_unchanged and learning == previous_learning:
            self._pump_flow_last_learned_save_shot_id = shot_id
            return
        submit = self._submit_target_flow_settings
        if not callable(submit):
            self._pump_flow_last_learned_save_shot_id = shot_id
            return
        revision = flow_revision
        request_id = "learn-%s-%d" % (shot_id, revision)
        try:
            receipt = submit("flow-learning", request_id, candidate, revision,
                             learning, flow_learning.encode(archive))
            if not isinstance(receipt, dict) or receipt.get("state") != "pending":
                raise ControlError("target_flow_storage_unavailable",
                    "learned target-flow settings were not queued")
        except Exception as exc:
            self._pump_flow_persistence_state = "failed"
            self._pump_flow_persistence_error = getattr(
                exc, "code", "target_flow_storage_unavailable")
            self._pump_flow_last_learned_save_shot_id = shot_id
            return
        fingerprint = (self.transport.runtime_id, flow_revision,
                       tuple(sorted(candidate.items())),
                       tuple(sorted((name, tuple(value) if isinstance(value, list)
                                     else value)
                                    for name, value in learning.items())))
        self._append_pump_flow_request({
            "client_id": "flow-learning", "request_id": request_id,
            "fingerprint": fingerprint, "state": "pending",
            "native_state": "accepted", "job_id": receipt.get("job_id"),
            "revision": revision})
        self._pump_flow_initial_settings = dict(candidate)
        self._pump_flow_initial_learning_state = learning
        self._pump_flow_persistence_revision = revision
        self._pump_flow_persistence_state = "pending"
        self._pump_flow_persistence_error = None
        self._pump_flow_last_learned_save_shot_id = shot_id

    def _pump_flow_learning_monitor_step(self):
        if not self._pump_flow_learning_pending:
            return
        now = _ticks_ms()
        retry_at = self._pump_flow_learning_retry_ms
        if retry_at is not None and _ticks_diff(now, retry_at) < 0:
            return
        if self._target_flow_settings_snapshot is None:
            self._pump_flow_learning_pending = False
            self._pump_flow_learning_retry_ms = None
            return
        try:
            pump = self.transport.pump_strength_status()
        except Exception:
            self._pump_flow_learning_retry_ms = _ticks_add(now, 1000)
            return
        self._pump_flow_learning_pending = False
        self._pump_flow_learning_retry_ms = None
        settings = dict(self._pump_flow_initial_settings)
        native_settings = pump.get("flow_settings")
        if isinstance(native_settings, dict):
            for name in TARGET_FLOW_NATIVE_SETTING_FIELDS:
                if name in native_settings:
                    settings[name] = native_settings[name]
        settings["enabled"] = pump.get("flow_enabled") is True
        settings["delay_ms"] = pump.get("flow_delay_ms", settings["delay_ms"])
        self._persist_learned_flow_after_shot(pump, settings)

    def pump_flow_snapshot(self, include_requests=True, include_model=None):
        if include_model is None:
            include_model = include_requests
        if not hasattr(self, "_pump_flow_requests"):
            self._pump_flow_requests = []
        stored = None
        store_snapshot = self._target_flow_settings_snapshot
        if callable(store_snapshot):
            try:
                stored = store_snapshot()
            except Exception:
                stored = None
        self._sync_pump_flow_persistence(stored)
        self._api_guard.acquire()
        try:
            request_records = tuple(self._pump_flow_requests)
        finally:
            self._api_guard.release()
        try:
            pump = self.transport.pump_strength_status()
        except Exception as exc:
            raise ControlError("pump_flow_unavailable", str(exc))
        if not isinstance(pump, dict) or not all(key in pump for key in
                ("flow_enabled", "flow_delay_ms", "flow_revision")):
            raise ControlError("pump_flow_unavailable",
                               "native target-flow status is unavailable")
        settings = dict(self._pump_flow_initial_settings)
        native_settings = pump.get("flow_settings")
        if isinstance(native_settings, dict):
            for name in TARGET_FLOW_NATIVE_SETTING_FIELDS:
                if name in native_settings:
                    settings[name] = native_settings[name]
        settings["enabled"] = pump["flow_enabled"] is True
        settings["delay_ms"] = pump["flow_delay_ms"]
        try:
            settings = normalize_target_flow_settings(settings)
        except (TypeError, ValueError):
            raise ControlError("pump_flow_unavailable",
                               "native target-flow settings are invalid")
        shot_settings = pump.get("flow_shot_settings")
        if isinstance(shot_settings, dict):
            try:
                shot_values = dict(settings)
                for name in TARGET_FLOW_NATIVE_SETTING_FIELDS:
                    if name in shot_settings:
                        shot_values[name] = shot_settings[name]
                shot_settings = normalize_target_flow_settings(shot_values)
            except (TypeError, ValueError):
                shot_settings = None
        else:
            shot_settings = None
        try:
            learning_state = normalize_target_flow_learning_state(
                pump.get("flow_learning_state"), settings)
        except (TypeError, ValueError):
            learning_state = default_target_flow_learning_state(settings)
        delay_weights = [math.exp(value) for value in
                         learning_state["delay_log_evidence"]]
        delay_weight_total = sum(delay_weights)
        delay_best_index = max(range(len(delay_weights)),
                               key=lambda index: delay_weights[index])
        learning_display = {
            "valid": learning_state["valid"],
            "independent_observations":
                learning_state["independent_observations"],
            "delay_observations": learning_state["delay_observations"],
            "completed_shots": learning_state["completed_shots"],
            "mean_drive_exponent": learning_state["mean_drive_exponent"],
            "mean_pressure_coefficient_per_bar":
                learning_state["mean_pressure_coefficient_per_bar"],
            "delay_ms": learning_state["delay_ms"],
            "covariance_nn": learning_state["covariance_nn"],
            "covariance_nk": learning_state["covariance_nk"],
            "covariance_kk": learning_state["covariance_kk"],
            "drive_exponent_sigma": math.sqrt(
                learning_state["covariance_nn"]),
            "pressure_coefficient_sigma": math.sqrt(
                learning_state["covariance_kk"]),
            "delay_candidate_ms": delay_best_index * 250,
            "delay_candidate_confidence": delay_weights[delay_best_index] /
                delay_weight_total if delay_weight_total else 0.0,
        }
        observed_valid = pump.get("flow_observed_valid") is True
        acknowledged_valid = pump.get("acknowledged_valid") is True
        reported_percent = pump.get("dimmer_level_percent")
        reported_valid = pump.get("dimmer_level_valid") is True and \
            type(reported_percent) is int and 0 <= reported_percent <= 100
        current = {
            "available": True,
            "runtime_id": self.transport.runtime_id,
            "settings_persistence":
                "stored across restarts; defaults used when no record exists",
            "settings_persistence_state":
                self._pump_flow_persistence_state,
            "settings_persistence_storage_state":
                self._pump_flow_storage_state,
            "enabled": pump["flow_enabled"] is True,
            "delay_ms": pump["flow_delay_ms"],
            "settings": settings if include_model else {
                name: settings[name] for name in TARGET_FLOW_NATIVE_SETTING_FIELDS},
            "learning": learning_display,
            "flow_model_flow_valid":
                pump.get("flow_model_flow_valid") is True,
            "flow_model_pressure_valid":
                pump.get("flow_model_pressure_valid") is True,
            "flow_model_revision": pump.get("flow_model_revision", 0),
            "estimated_opv_mbar": pump.get("flow_estimated_opv_mbar"),
            "effective_pressure_limit_mbar":
                pump.get("flow_effective_pressure_limit_mbar"),
            "ramp_complete": pump.get("flow_ramp_complete") is True,
            "pressure_limited": pump.get("flow_pressure_limited") is True,
            "revision": pump["flow_revision"],
            "shot_active": pump.get("shot_active") is True,
            "shot_id": pump.get("shot_id"),
            "recipe_percent": pump.get("shot_recipe_percent"),
            "shot_enabled": pump.get("flow_shot_enabled") is True,
            "shot_delay_ms": pump.get("flow_shot_delay_ms"),
            "change_pending": pump.get("flow_change_pending") is True,
            "state": pump.get("flow_state", "off"),
            "phase": "tracking" if pump.get("flow_state") == "tracking" else None,
            "reason": pump.get("flow_reason", "disabled"),
            "target_valid": pump.get("flow_target_valid") is True,
            "target_output_g": pump.get("flow_target_output_g"),
            "target_time_s": pump.get("flow_target_time_s"),
            "target_flow_g_s": pump.get("flow_target_g_s"),
            "observed_valid": observed_valid,
            "observed_flow_g_s": pump.get("flow_observed_g_s")
                if observed_valid else None,
            "prediction_valid": pump.get("flow_prediction_valid") is True,
            "predicted_flow_g_s": pump.get("flow_predicted_g_s")
                if pump.get("flow_prediction_valid") is True else None,
            "target_drive_percent": pump.get("flow_target_drive_percent")
                if pump.get("flow_prediction_valid") is True else None,
            "sample_received_us": pump.get("flow_sample_received_us"),
            "effective_percent": pump.get("flow_effective_percent")
                if pump.get("desired_valid") is True else None,
            "desired_valid": pump.get("desired_valid") is True,
            "desired_percent": pump.get("desired_percent")
                if pump.get("desired_valid") is True else None,
            "shot_settings": shot_settings if include_model else
                ({name: shot_settings[name]
                  for name in TARGET_FLOW_NATIVE_SETTING_FIELDS}
                 if isinstance(shot_settings, dict) else None),
            "pressure_inhibited":
                pump.get("flow_pressure_inhibited") is True,
            "reported_level_valid": reported_valid,
            "reported_level_percent": reported_percent if reported_valid else None,
            "acknowledged_valid": acknowledged_valid,
            "acknowledged_percent": pump.get("acknowledged_percent")
                if acknowledged_valid else None,
            "set_ack_uncertain": pump.get("set_ack_uncertain") is True,
            "recovery_pending": pump.get("recovery_pending") is True,
            "at_limit": pump.get("flow_at_limit") is True,
        }
        current["calibration"] = self._pump_flow_calibration_snapshot()
        if self._pump_flow_persistence_error:
            current["settings_persistence_error"] = \
                self._pump_flow_persistence_error
        if self._pump_flow_restore_error:
            current["settings_restore_error"] = self._pump_flow_restore_error
        requests = []
        for record in reversed(request_records):
            item = {"client_id": record["client_id"],
                    "request_id": record["request_id"],
                    "state": record["state"]}
            if "error" in record:
                item["error"] = dict(record["error"])
            requests.append(item)
        if include_requests:
            current["requests"] = requests
        return current

    def _append_pump_flow_request(self, record):
        self._pump_flow_requests.append(record)
        while len(self._pump_flow_requests) > OUTPUT_STOP_REQUESTS:
            removable = None
            for index, item in enumerate(self._pump_flow_requests):
                if item.get("state") != "pending":
                    removable = index
                    break
            if removable is None:
                break
            self._pump_flow_requests.pop(removable)

    def _pump_flow_update_direct(self, runtime_id, client_id, request_id,
                                 expected_revision, settings):
        try:
            settings = normalize_target_flow_settings(settings)
        except (TypeError, ValueError) as exc:
            raise ControlError("invalid_target_flow_settings", str(exc))
        return self._apply_admitted_flow_update(
            runtime_id, client_id, request_id, expected_revision, settings)

    @_serialize_control_api
    def _apply_admitted_flow_update(self, runtime_id, client_id, request_id,
                                    expected_revision, settings):
        if runtime_id != self.transport.runtime_id:
            raise ControlError("stale_runtime",
                               "target-flow request targets another runtime")
        client_id = _manual_text(client_id, "client_id")
        request_id = _manual_text(request_id, "request_id")
        expected_revision = _integer(expected_revision,
                                     "expected_revision", 0, 0x7ffffffe)
        current = self.pump_flow_snapshot()
        fingerprint = (runtime_id, expected_revision,
                       tuple(sorted(settings.items())))
        for old in self._pump_flow_requests:
            if old["client_id"] == client_id and \
                    old["request_id"] == request_id:
                if old["fingerprint"] != fingerprint:
                    raise ControlError("request_id_conflict",
                        "request id was already used for another target-flow update")
                result = self.pump_flow_snapshot()
                result["request_id"] = request_id
                result["duplicate"] = True
                result["result"] = {"state": old["state"]}
                if old.get("native_state"):
                    result["result"]["native_state"] = old["native_state"]
                if old.get("job_id") is not None:
                    result["result"]["job_id"] = old["job_id"]
                if "error" in old:
                    result["result"]["error"] = dict(old["error"])
                return result
        if expected_revision != current["revision"]:
            raise ControlError("stale_revision",
                "target-flow settings changed; refresh before applying")
        record = {"client_id": client_id, "request_id": request_id,
                  "fingerprint": fingerprint, "state": "unknown"}
        self._append_pump_flow_request(record)
        try:
            prior = self._pump_flow_initial_settings
            reset = any(settings[name] != prior[name] for name in (
                "delay_ms", "flow_curve_cg_s", "pressure_curve_mbar")) or any(
                abs(settings[name] - prior[name]) > 0.0001 for name in (
                    "drive_exponent", "pressure_coefficient_per_bar"))
            archive = flow_learning.empty(settings) if reset else self._pump_flow_archive
            learning_state = flow_learning.fit(archive, settings)
            if learning_state is None:
                learning_state = default_target_flow_learning_state(settings)
            else:
                settings["drive_exponent"] = learning_state["mean_drive_exponent"]
                settings["pressure_coefficient_per_bar"] = \
                    learning_state["mean_pressure_coefficient_per_bar"]
                settings["delay_ms"] = learning_state["delay_ms"]
            self.transport.pump_flow_configure(
                settings, expected_revision, learning_state)
            record["native_state"] = "accepted"
            record["revision"] = expected_revision + 1
            self._pump_flow_persistence_revision = record["revision"]
            self._pump_flow_initial_settings = dict(settings)
            self._pump_flow_archive = archive
            updated_native = self.transport.pump_strength_status()
            learning_state = normalize_target_flow_learning_state(
                updated_native.get("flow_learning_state"), settings)
            submit = self._submit_target_flow_settings
            if not callable(submit):
                raise ControlError("target_flow_storage_unavailable",
                    "durable target-flow settings are unavailable")
            receipt = submit(client_id, request_id, settings,
                record["revision"], learning_state, flow_learning.encode(archive))
            if not isinstance(receipt, dict) or receipt.get("state") != "pending":
                raise ControlError("target_flow_storage_unavailable",
                    "target-flow settings worker did not accept the write")
            record["state"] = "pending"
            record["job_id"] = receipt.get("job_id")
            record.pop("error", None)
            self._pump_flow_initial_learning_state = learning_state
            self._pump_flow_archive = archive
            self._pump_flow_persistence_state = "pending"
            self._pump_flow_persistence_error = None
        except Exception as exc:
            if record.get("native_state") == "accepted":
                code = getattr(exc, "code", "target_flow_storage_unavailable")
                record["state"] = "failed"
                record["error"] = {"code": code,
                                    "message": str(exc)[:160]}
                stored = None
                snapshot = self._target_flow_settings_snapshot
                if callable(snapshot):
                    try:
                        stored = snapshot()
                    except Exception:
                        stored = None
                stored_state = stored.get("state") if isinstance(
                    stored, dict) else None
                if stored_state in ("corrupt", "unavailable"):
                    self._pump_flow_persistence_state = stored_state
                elif self._pump_flow_storage_state in (
                        "corrupt", "unavailable"):
                    self._pump_flow_persistence_state = \
                        self._pump_flow_storage_state
                else:
                    self._pump_flow_persistence_state = "failed"
                self._pump_flow_storage_state = stored.get(
                    "storage_state", self._pump_flow_storage_state) \
                    if isinstance(stored, dict) else self._pump_flow_storage_state
                self._pump_flow_persistence_error = code
                current = self.pump_flow_snapshot()
                current["request_id"] = request_id
                current["result"] = {"state": "failed",
                                      "native_state": "accepted",
                                      "error": dict(record["error"])}
                return current
            code = getattr(exc, "code", "pump_flow_update_unknown")
            failed = code in ("invalid_enabled", "invalid_target_flow_settings",
                              "invalid_revision", "stale_revision",
                              "flow_revision_exhausted")
            error_code = "pump_flow_revision_exhausted" if \
                code == "flow_revision_exhausted" else code
            record["state"] = "failed" if failed else "unknown"
            record["error"] = {"code": error_code,
                                "message": str(exc)[:160]}
            if failed:
                raise ControlError(error_code, str(exc))
            raise ControlError("pump_flow_update_unknown", str(exc))
        result = self.pump_flow_snapshot()
        result["request_id"] = request_id
        result["result"] = {"state": record["state"],
                             "native_state": "accepted",
                             "job_id": record.get("job_id")}
        if "error" in record:
            result["result"]["error"] = dict(record["error"])
        return result

    def _pump_flow_calibration_snapshot(self):
        result = getattr(self, "_pump_flow_calibration", None)
        if not isinstance(result, dict):
            return {"state": "idle", "kind": None, "drive_percent": 0,
                    "point_index": 0}
        return {key: result.get(key) for key in
                ("state", "kind", "drive_percent", "point_index", "error")
                if key in result}

    def _pump_flow_calibration_request(self, action):
        self._pump_flow_calibration_sequence += 1
        request_id = "flowcal-%d-%d" % (
            self._pump_flow_calibration_sequence, _ticks_ms() & 0xffff)
        return self.manual_control._manual_command_direct(self.transport.runtime_id,
            "pump-flow-calibration", request_id, action)

    def _pump_flow_calibration_signal(self, signal, value):
        return self._pump_flow_calibration_request({
            "action": "set", "signal": signal, "value": value})

    def _pump_flow_calibration_restore(self, session):
        try:
            self._pump_flow_calibration_signal("brew_path_pump", "off")
            self._pump_flow_calibration_signal("brew_path_valve", "off")
        except Exception:
            pass
        try:
            self._pump_flow_calibration_request({"action": "release"})
        except Exception:
            pass
        try:
            pump = self.transport.pump_strength_status()
            if not pump.get("shot_active") and \
                    pump.get("idle_generation") == session.get("idle_generation"):
                self.transport.pump_strength_override(
                    session["original_percent"], None,
                    session["idle_generation"])
        except Exception:
            pass

    @_serialize_control_api
    def _pump_flow_calibration_start_direct(self, runtime_id, client_id,
                                            request_id, kind):
        if runtime_id != self.transport.runtime_id:
            raise ControlError("stale_runtime",
                               "calibration request targets another runtime")
        client_id = _manual_text(client_id, "client_id")
        request_id = _manual_text(request_id, "request_id")
        if kind not in ("flow", "pressure"):
            raise ControlError("invalid_calibration_kind",
                               "calibration kind must be flow or pressure")
        for old in self._pump_flow_calibration_requests:
            if old["client_id"] == client_id and old["request_id"] == request_id:
                if old["kind"] != kind:
                    raise ControlError("request_id_conflict",
                        "request id was already used for another calibration")
                result = self.pump_flow_snapshot()
                result["duplicate"] = True
                return result
        if self._pump_flow_calibration.get("state") == "running":
            raise ControlError("calibration_busy",
                               "a pump calibration is already running")
        pump = self.transport.pump_strength_status()
        if pump.get("shot_active") is True or \
                pump.get("set_ack_uncertain") is True:
            raise ControlError("calibration_unavailable",
                               "pump calibration requires an idle ready pump")
        if kind == "flow":
            provider = self._pump_flow_scale_provider
            if not callable(provider):
                raise ControlError("scale_unavailable",
                                   "scale readings are unavailable")
            scale = provider()
            if not isinstance(scale, dict) or scale.get("connected") is not True:
                raise ControlError("scale_unavailable",
                                   "connect the selected scale before calibration")
        else:
            pressure = self.transport.pressure_status()
            if not isinstance(pressure, dict) or \
                    pressure.get("connected") is not True:
                raise ControlError("pressure_unavailable",
                                   "pressure readings are unavailable")
        original_percent = pump.get("desired_percent") \
            if pump.get("desired_valid") is True else 100
        if type(original_percent) is not int or not 0 <= original_percent <= 100:
            original_percent = 100
        session = {"state": "running", "kind": kind, "client_id": client_id,
            "request_id": request_id, "drive_percent": 10, "point_index": 0,
            "started_ms": _ticks_ms(), "next_ms": _ticks_ms(),
            "phase": "settling", "original_percent": original_percent,
            "idle_generation": pump.get("idle_generation"),
            "flow_revision": pump.get("flow_revision"),
            "flow_curve_cg_s": [], "pressure_curve_mbar": [],
            "last_lease_renew_ms": _ticks_ms(), "scale_generation": None,
            "peak_pressure_mbar": None, "last_pressure_sequence": None}
        self._pump_flow_calibration = session
        self._pump_flow_calibration_requests.append({
            "client_id": client_id, "request_id": request_id, "kind": kind})
        while len(self._pump_flow_calibration_requests) > 16:
            self._pump_flow_calibration_requests.pop(0)
        try:
            self.transport.pump_strength_override(10, None,
                session["idle_generation"])
            pump = self.transport.pump_strength_status()
            session["idle_generation"] = pump["idle_generation"]
            self._pump_flow_calibration_signal("brew_path_valve", "on")
            self._pump_flow_calibration_signal("brew_path_pump", "on")
            session["next_ms"] = _ticks_add(_ticks_ms(), 1000)
        except Exception as exc:
            self._pump_flow_calibration_restore(session)
            session.update({"state": "failed", "error": str(exc)[:120]})
            raise ControlError(getattr(exc, "code", "calibration_start_failed"),
                               str(exc))
        return self.pump_flow_snapshot()

    def _pump_flow_calibration_set_drive(self, session, drive):
        pump = self.transport.pump_strength_status()
        if pump.get("shot_active") is True or \
                pump.get("idle_generation") != session["idle_generation"] or \
                pump.get("flow_revision") != session["flow_revision"]:
            raise ControlError("calibration_authority_changed",
                               "pump settings or idle ownership changed")
        self.transport.pump_strength_override(drive, None,
            session["idle_generation"])
        pump = self.transport.pump_strength_status()
        session["idle_generation"] = pump["idle_generation"]
        session["drive_percent"] = drive

    def _pump_flow_calibration_finish(self, session, error=None):
        self._pump_flow_calibration_restore(session)
        if error is not None:
            session.update({"state": "failed", "error": str(error)[:120]})
            return
        settings = self.pump_flow_snapshot(include_model=True)["settings"]
        candidate = dict(settings)
        if session["kind"] == "flow":
            candidate["flow_curve_cg_s"] = list(session["flow_curve_cg_s"])
        else:
            candidate["pressure_curve_mbar"] = list(
                session["pressure_curve_mbar"])
        try:
            self._pump_flow_update_direct(self.transport.runtime_id,
                "flow-calibration", session["request_id"] + "-save",
                self.transport.pump_strength_status()["flow_revision"], candidate)
            session.update({"state": "complete", "error": None})
        except Exception as exc:
            session.update({"state": "complete", "error":
                "Calibration complete; settings save failed: " + str(exc)[:80]})

    def _pump_flow_calibration_step(self):
        session = getattr(self, "_pump_flow_calibration", None)
        if not isinstance(session, dict) or session.get("state") != "running":
            return
        now = _ticks_ms()
        if _ticks_diff(now, session["started_ms"]) >= 60000:
            self._pump_flow_calibration_finish(session, "calibration timed out")
            return
        renew_due = _ticks_diff(now, session["last_lease_renew_ms"]) >= 4000
        if not renew_due and _ticks_diff(now, session["next_ms"]) < 0:
            return
        if renew_due:
            try:
                self.manual_control._manual_renew_client("pump-flow-calibration")
                session["last_lease_renew_ms"] = now
            except Exception as exc:
                self._pump_flow_calibration_finish(session, exc)
                return
        try:
            pump = self.transport.pump_strength_status()
            if pump.get("shot_active") is True or \
                    pump.get("idle_generation") != session["idle_generation"] or \
                    pump.get("flow_revision") != session["flow_revision"]:
                raise ControlError("calibration_authority_changed",
                                   "pump settings or idle ownership changed")
            if _ticks_diff(now, session["next_ms"]) < 0:
                return
            if session["phase"] == "settling":
                if session["kind"] == "flow":
                    scale = self._pump_flow_scale_provider()
                    if scale.get("sample_fresh") is not True or \
                            type(scale.get("filtered_weight_cg")) is not int:
                        raise ControlError("scale_stale",
                                           "fresh scale weight is required")
                    session["scale_generation"] = scale.get("sample_generation")
                    session["start_weight_cg"] = scale["filtered_weight_cg"]
                    session["start_weight_us"] = scale.get("sample_received_us")
                    session["phase"] = "measuring_flow"
                    session["next_ms"] = _ticks_add(now, 2000)
                else:
                    session["peak_pressure_mbar"] = None
                    session["last_pressure_sequence"] = None
                    session["phase"] = "measuring_pressure"
                    session["measure_end_ms"] = _ticks_add(now, 1500)
                    session["next_ms"] = _ticks_add(now, 100)
                return
            if session["phase"] == "measuring_flow":
                scale = self._pump_flow_scale_provider()
                if scale.get("sample_fresh") is not True or \
                        scale.get("sample_generation") != session["scale_generation"] or \
                        type(scale.get("filtered_weight_cg")) is not int:
                    raise ControlError("scale_stale",
                                       "scale changed or became stale during calibration")
                start_us = session.get("start_weight_us")
                end_us = scale.get("sample_received_us")
                if not isinstance(start_us, int) or not isinstance(end_us, int) or \
                        end_us <= start_us:
                    raise ControlError("scale_timing_invalid",
                                       "scale timing is unavailable")
                delta_cg = scale["filtered_weight_cg"] - session["start_weight_cg"]
                if delta_cg < 0:
                    raise ControlError("scale_weight_decreased",
                                       "scale weight decreased during calibration")
                flow_cg_s = int((delta_cg * 1000000 +
                    (end_us - start_us) // 2) // (end_us - start_us))
                if flow_cg_s > 2000:
                    raise ControlError("flow_out_of_range",
                                       "measured flow exceeds the table range")
                session["flow_curve_cg_s"].append(flow_cg_s)
                self._pump_flow_calibration_after_point(session, now)
                return
            if session["phase"] == "measuring_pressure":
                pressure = self.transport.pressure_status()
                if pressure.get("sample_fresh") is True and \
                        type(pressure.get("filtered_pressure_millibar")) is int:
                    value = pressure["filtered_pressure_millibar"]
                    peak = session.get("peak_pressure_mbar")
                    session["peak_pressure_mbar"] = value if peak is None else max(
                        peak, value)
                    session["last_pressure_sequence"] = pressure.get(
                        "sample_sequence")
                if _ticks_diff(now, session["measure_end_ms"]) >= 0:
                    peak = session.get("peak_pressure_mbar")
                    if type(peak) is not int:
                        raise ControlError("pressure_stale",
                                           "no fresh pressure sample was received")
                    if peak > 12000:
                        raise ControlError("pressure_out_of_range",
                                           "measured pressure exceeds the table range")
                    session["pressure_curve_mbar"].append(peak)
                    self._pump_flow_calibration_after_point(session, now)
                else:
                    session["next_ms"] = _ticks_add(now, 100)
                return
            if session["phase"] == "venting":
                next_index = session["point_index"]
                if next_index >= 10:
                    self._pump_flow_calibration_finish(session)
                    return
                drive = (next_index + 1) * 10
                self._pump_flow_calibration_set_drive(session, drive)
                self._pump_flow_calibration_signal("brew_path_valve", "on")
                self._pump_flow_calibration_signal("brew_path_pump", "on")
                session["phase"] = "settling"
                session["next_ms"] = _ticks_add(now, 1000)
        except Exception as exc:
            self._pump_flow_calibration_finish(session, exc)

    def _pump_flow_calibration_after_point(self, session, now):
        session["point_index"] += 1
        self._pump_flow_calibration_signal("brew_path_pump", "off")
        self._pump_flow_calibration_signal("brew_path_valve", "off")
        session["phase"] = "venting"
        session["next_ms"] = _ticks_add(now, 500)


class _ControlPumpFlowMixin:
    """ControlService facade and worker admission for PumpFlowControl."""

    def bind_target_flow_settings_store(self, store):
        return self.pump_flow.bind_settings_store(store)

    def restore_target_flow_settings(self):
        return self.pump_flow.restore_settings()

    def pump_flow_snapshot(self, include_requests=True, include_model=None):
        return self.pump_flow.pump_flow_snapshot(
            include_requests, include_model)

    def pump_flow_update(self, runtime_id, client_id, request_id,
                         expected_revision, settings):
        if not self._owner_is_current():
            if self._owner_state not in ("starting", "ready"):
                raise ControlError("control_worker_unavailable",
                                   "control worker is not available")
            request = self.submit_pump_flow_update(
                runtime_id, client_id, request_id, expected_revision,
                settings)
            return self._wait_owner_request(request)
        if self._owner_state == "failed":
            raise ControlError("control_worker_unavailable",
                               "control worker is not available")
        return self.pump_flow._pump_flow_update_direct(
            runtime_id, client_id, request_id, expected_revision, settings)
