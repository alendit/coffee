"""Output-stop settings, persistence, and publication."""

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

class _ControlOutputStopMixin:
    def bind_output_stop_scale_provider(self, provider):
        """Resolve output-stop code and publish its scale provider."""
        if not callable(provider):
            return False
        if not hasattr(self, "_output_stop_requests"):
            self._output_stop_requests = []
        if not hasattr(self, "_output_stop_public"):
            self._output_stop_public = {
                "available": False, "runtime_id": self.transport.runtime_id,
                "enabled": True, "target_g": None,
                "revision": 0, "state": "waiting_for_idle", "reason": None,
                "shot_id": None, "output_g": None,
                "last_stop": {"state": "none", "shot_id": None,
                              "reason": None}, "requests": []}
        if not hasattr(self, "_output_stop"):
            self._output_stop = None
        if not hasattr(self, "_output_stop_policy_class"):
            self._output_stop_policy_class = None
        if not hasattr(self, "_output_stop_load_failed"):
            self._output_stop_load_failed = False
        provider_changed = getattr(self, "_output_stop_scale_provider", None) is None
        if provider_changed:
            self._output_stop_scale_provider = provider
        class_loaded = False
        if not self._output_stop_load_failed and not callable(
                self._output_stop_policy_class):
            try:
                try:
                    from . import shot_output
                except ImportError:
                    import shot_output
                policy_class = getattr(shot_output, "OutputStopPolicy", None)
                if not callable(policy_class):
                    raise ImportError("OutputStopPolicy is unavailable")
                self._output_stop_policy_class = policy_class
                class_loaded = True
            except Exception as exc:
                self._output_stop_load_failed = True
                current = dict(self._output_stop_public)
                current.update({"available": False, "state": "unavailable",
                                "reason": "Stop policy import failed: " +
                                    type(exc).__name__})
                self._output_stop_public = current
        if provider_changed or class_loaded or self._output_stop_load_failed:
            self._publish_output_stop()
            self._notify_owner_work()
        return self._output_stop_scale_provider is not None

    def bind_output_stop_settings_store(self, store):
        """Bind the startup-loaded record and bounded off-owner save queue."""
        snapshot = getattr(store, "output_stop_settings_snapshot", None)
        submit = getattr(store, "submit_output_stop_settings", None)
        if not callable(snapshot) or not callable(submit):
            self._output_stop_persistence_state = "unavailable"
            self._output_stop_persistence_error = \
                "output_stop_storage_unavailable"
            self._output_stop_settings_snapshot = None
            self._submit_output_stop_settings = None
            self._publish_output_stop()
            return False
        try:
            loaded = snapshot()
        except Exception as exc:
            loaded = {"state": "unavailable", "error": type(exc).__name__}
        state = loaded.get("state") if isinstance(loaded, dict) else None
        values = loaded.get("settings") if isinstance(loaded, dict) else None
        if not isinstance(values, dict):
            values = {"enabled": True, "runout_cg": 0, "delay_ms": 500}
        enabled = values.get("enabled")
        runout_cg = values.get("runout_cg")
        delay_ms = values.get("delay_ms")
        valid_values = type(enabled) is bool and \
            type(runout_cg) is int and 0 <= runout_cg <= 1000 and \
            runout_cg % 10 == 0 and type(delay_ms) is int and \
            0 <= delay_ms <= 5000
        if not valid_values:
            values = {"enabled": True, "runout_cg": 0, "delay_ms": 500}
            state = "corrupt"
        if state not in ("default", "valid", "corrupt", "unavailable",
                         "unknown", "saved_pending"):
            state = "unavailable"
        self._output_stop_settings_snapshot = snapshot
        self._submit_output_stop_settings = submit
        self._output_stop_initial_settings = dict(values)
        self._output_stop_persistence_state = state
        self._output_stop_persistence_error = loaded.get("error") \
            if isinstance(loaded, dict) else "invalid_output_stop_storage_state"
        output_stop = getattr(self, "_output_stop", None)
        if output_stop is not None:
            if output_stop.revision != 0:
                self._output_stop_persistence_state = "unavailable"
                self._output_stop_persistence_error = \
                    "output_stop_settings_store_bound_after_updates"
                return False
            try:
                output_stop.restore_settings(values)
            except Exception as exc:
                self._output_stop_persistence_state = "corrupt"
                self._output_stop_persistence_error = type(exc).__name__
                return False
        self._publish_output_stop()
        self._notify_owner_work()
        return True

    def _ensure_output_stop(self):
        output_stop = getattr(self, "_output_stop", None)
        if output_stop is not None:
            return output_stop
        if getattr(self, "_output_stop_load_failed", False):
            return None
        provider = getattr(self, "_output_stop_scale_provider", None)
        policy_class = getattr(self, "_output_stop_policy_class", None)
        if not callable(provider) or not callable(policy_class):
            return None
        try:
            output_stop = policy_class(
                self.transport, provider,
                initial_settings=getattr(
                    self, "_output_stop_initial_settings", None),
                publish_snapshot=self._publish_output_stop)
        except Exception as exc:
            self._output_stop_load_failed = True
            current = dict(getattr(self, "_output_stop_public", {}))
            current.update({"available": False, "state": "unavailable",
                            "reason": "Stop policy initialization failed: " +
                                type(exc).__name__})
            self._output_stop_public = current
            return None
        self._output_stop = output_stop
        self._publish_output_stop()
        return output_stop

    def _publish_output_stop(self):
        output_stop = getattr(self, "_output_stop", None)
        if output_stop is None:
            current = dict(getattr(self, "_output_stop_public", {}))
            current["available"] = callable(
                getattr(self, "_output_stop_scale_provider", None)) and \
                callable(getattr(self, "_output_stop_policy_class", None)) and \
                not getattr(self, "_output_stop_load_failed", False)
            current["runtime_id"] = self.transport.runtime_id
            initial_settings = getattr(self, "_output_stop_initial_settings", {})
            current["enabled"] = initial_settings.get("enabled", True)
            current["runout_g"] = initial_settings.get("runout_cg", 0) / 100.0
            current["delay_ms"] = initial_settings.get("delay_ms", 500)
            current["state"] = "waiting_for_idle" if current["enabled"] else \
                "disabled"
        else:
            current = output_stop.snapshot()
        current["settings_persistence"] = \
            "stored across restarts; defaults used when no record exists"
        current["settings_persistence_state"] = getattr(
            self, "_output_stop_persistence_state", "unavailable")
        persistence_error = getattr(
            self, "_output_stop_persistence_error", None)
        if persistence_error:
            current["settings_persistence_error"] = persistence_error
        else:
            current.pop("settings_persistence_error", None)
        pending_update = getattr(self, "_output_stop_pending", None)
        if pending_update is None:
            current.pop("pending_update", None)
        else:
            current["pending_update"] = {
                "client_id": pending_update["client_id"],
                "request_id": pending_update["request_id"],
                "enabled": pending_update["enabled"],
                "runout_g": pending_update["runout_cg"] / 100.0,
                "delay_ms": pending_update["delay_ms"],
            }
        requests = []
        for record in reversed(getattr(self, "_output_stop_requests", ())):
            item = {"client_id": record["client_id"],
                    "request_id": record["request_id"],
                    "state": record["state"]}
            if "error" in record:
                item["error"] = dict(record["error"])
            requests.append(item)
        current["requests"] = requests
        self._output_stop_public = current

    def _append_output_stop_request(self, record):
        self._output_stop_requests.append(record)
        pending = getattr(self, "_output_stop_pending", None)
        while len(self._output_stop_requests) > OUTPUT_STOP_REQUESTS:
            removable = None
            for index, item in enumerate(self._output_stop_requests):
                if pending is None or item.get("client_id") != \
                        pending.get("client_id") or item.get("request_id") != \
                        pending.get("request_id"):
                    removable = index
                    break
            if removable is None:
                break
            self._output_stop_requests.pop(removable)

    def output_stop_snapshot(self, include_requests=True):
        current = dict(getattr(self, "_output_stop_public", {}))
        current["last_stop"] = dict(current.get("last_stop", {}))
        if isinstance(current.get("pending_update"), dict):
            current["pending_update"] = dict(current["pending_update"])
        completion = getattr(self, "_output_stop_persist_completion", None)
        if include_requests:
            current["requests"] = [dict(item) for item in
                                    current.get("requests", ())]
        else:
            current.pop("requests", None)
        if completion is not None and self._owner_state not in (
                "starting", "ready"):
            token = completion[0]
            completion_state = completion[1].get("state")
            exposed_state = "saved_pending" if completion_state == "saved" \
                else "unknown" if completion_state == "unknown" else "failed"
            current["settings_persistence_state"] = exposed_state
            completion_error = completion[1].get("error")
            completion_error = completion_error if isinstance(
                completion_error, dict) else {}
            current["settings_persistence_error"] = \
                "control_owner_unavailable" if completion_state == "saved" \
                else completion_error.get("code")
            for item in current.get("requests", ()):
                if item.get("client_id") == token[1] and \
                        item.get("request_id") == token[2]:
                    item["state"] = exposed_state
                    if completion_error:
                        item["error"] = dict(completion_error)
            if exposed_state == "saved_pending" and \
                    current.get("pending_update") is None:
                pending = getattr(self, "_output_stop_pending", None)
                if pending is not None:
                    current["pending_update"] = {
                        "client_id": pending["client_id"],
                        "request_id": pending["request_id"],
                        "enabled": pending["enabled"],
                        "runout_g": pending["runout_cg"] / 100.0,
                        "delay_ms": pending["delay_ms"],
                    }
            elif exposed_state != "saved_pending":
                current.pop("pending_update", None)
        storage_snapshot = self._output_stop_settings_snapshot
        pending = getattr(self, "_output_stop_pending", None)
        if callable(storage_snapshot) and pending is not None:
            try:
                storage_state = storage_snapshot()
            except Exception:
                storage_state = None
            job = storage_state.get("job") if isinstance(
                storage_state, dict) else None
            if isinstance(job, dict) and job.get("request_id") == \
                    pending.get("request_id"):
                job_state = job.get("state")
                exposed_state = None
                owner_unavailable = self._owner_state not in (
                    "starting", "ready")
                if job_state == "failed" and owner_unavailable:
                    exposed_state = "failed"
                elif job_state == "unknown" and owner_unavailable:
                    exposed_state = "unknown"
                elif job_state == "saved" and (
                        owner_unavailable or
                        storage_state.get("state") == "saved_pending"):
                    exposed_state = "saved_pending"
                if exposed_state is not None:
                    current["settings_persistence_state"] = exposed_state
                    job_error = job.get("error")
                    job_error = job_error if isinstance(job_error, dict) else {}
                    current["settings_persistence_error"] = \
                        storage_state.get("error") or job_error.get("code")
                    if include_requests:
                        for item in current["requests"]:
                            if item.get("client_id") == pending.get("client_id") and \
                                    item.get("request_id") == pending.get("request_id"):
                                item["state"] = exposed_state
                                if job_error:
                                    item["error"] = dict(job_error)
                    if exposed_state in ("failed", "unknown"):
                        current.pop("pending_update", None)
        return current

    def output_stop_update(self, runtime_id, client_id, request_id,
                           expected_revision, enabled, runout_g=None,
                           delay_ms=None, reset_learning=False):
        if not self._owner_is_current():
            if self._owner_state not in ("starting", "ready"):
                raise ControlError("control_worker_unavailable",
                                   "control worker is not available")
            request = self.submit_output_stop_update(
                runtime_id, client_id, request_id, expected_revision,
                enabled, runout_g, delay_ms, reset_learning)
            return self._wait_owner_request(request)
        if self._owner_state == "failed":
            raise ControlError("control_worker_unavailable",
                               "control worker is not available")
        return self._output_stop_update_direct(
            runtime_id, client_id, request_id, expected_revision,
            enabled, runout_g, delay_ms, reset_learning)

    def _output_stop_update_direct(self, runtime_id, client_id, request_id,
                                   expected_revision, enabled, runout_g=None,
                                   delay_ms=None, reset_learning=False):
        self._acquire_control_api()
        try:
            prepared = self._prepare_output_stop_update(
                runtime_id, client_id, request_id, expected_revision, enabled,
                runout_g, delay_ms, reset_learning)
        finally:
            self._release_control_api()
        if prepared["kind"] == "duplicate":
            result = self.output_stop_snapshot()
            result["request_id"] = prepared["request_id"]
            result["duplicate"] = True
            result["result"] = {"state": prepared["state"]}
            if prepared.get("error"):
                result["result"]["error"] = dict(prepared["error"])
            return result
        if prepared["kind"] == "reset_learning":
            record = prepared["record"]
            try:
                if not prepared["policy"].reset_learning():
                    record["learning_reset_error"] = \
                        "learning reset could not be queued"
            except Exception as exc:
                record["learning_reset_error"] = type(exc).__name__
            self._acquire_control_api()
            try:
                record["state"] = "accepted"
                self._publish_output_stop()
            finally:
                self._release_control_api()
            result = self.output_stop_snapshot()
            result["request_id"] = prepared["request_id"]
            result["result"] = {"state": "accepted"}
            return result
        return self._submit_output_stop_update(prepared)

    def _prepare_output_stop_update(self, runtime_id, client_id, request_id,
                                    expected_revision, enabled, runout_g=None,
                                    delay_ms=None, reset_learning=False):
        if runtime_id != self.transport.runtime_id:
            raise ControlError("stale_runtime",
                               "output-stop request targets another runtime")
        client_id = _manual_text(client_id, "client_id")
        request_id = _manual_text(request_id, "request_id")
        expected_revision = _integer(expected_revision, "expected_revision",
                                     0, 0x7fffffff)
        if type(enabled) is not bool:
            raise ControlError("invalid_enabled", "enabled must be a boolean")
        if type(reset_learning) is not bool:
            raise ControlError("invalid_reset_learning",
                               "reset_learning must be a boolean")
        output_stop = self._ensure_output_stop()
        if output_stop is None:
            raise ControlError("output_stop_unavailable",
                               "selected-scale status is unavailable")
        reset_only_request = reset_learning and runout_g is None and \
            delay_ms is None and enabled == output_stop.enabled
        fingerprint = (runtime_id, expected_revision, enabled, runout_g,
                       delay_ms, reset_learning)
        for old in self._output_stop_requests:
            if old["client_id"] == client_id and \
                    old["request_id"] == request_id:
                if old["fingerprint"] != fingerprint:
                    raise ControlError("request_id_conflict",
                        "request id was already used for another output-stop update")
                duplicate = {"kind": "duplicate", "request_id": request_id,
                             "state": old["state"]}
                if "error" in old:
                    duplicate["error"] = dict(old["error"])
                return duplicate
        if self._output_stop_pending is not None and not reset_only_request:
            raise ControlError("output_stop_update_pending",
                "another output-stop settings update is still being saved")
        if self._output_stop_persistence_state in ("unknown", "saved_pending") and \
                not reset_only_request:
            raise ControlError("output_stop_settings_unknown",
                "stored stop settings need restart or reconciliation")
        if expected_revision != output_stop.revision:
            raise ControlError("stale_revision",
                               "output-stop settings changed; refresh before applying")
        if enabled and not callable(output_stop.scale_status_provider):
            raise ControlError("output_stop_unavailable",
                               "selected-scale status is unavailable")
        try:
            runout_cg = output_stop.runout_cg if runout_g is None else \
                output_stop.normalize_runout(runout_g)
            delay_ms = output_stop.delay_ms if delay_ms is None else \
                output_stop.normalize_delay(delay_ms)
        except ValueError as exc:
            raise ControlError("invalid_output_stop_settings", str(exc))
        baseline_changed = runout_cg != output_stop.runout_cg or \
            delay_ms != output_stop.delay_ms
        if reset_only_request:
            record = {"client_id": client_id, "request_id": request_id,
                      "fingerprint": fingerprint, "state": "unknown"}
            self._append_output_stop_request(record)
            self._publish_output_stop()
            return {"kind": "reset_learning", "request_id": request_id,
                    "record": record, "policy": output_stop}
        if output_stop.revision >= 0x7ffffffe:
            raise ControlError("output_stop_revision_exhausted",
                               "output-stop revision is exhausted")
        submit = self._submit_output_stop_settings
        if not callable(submit):
            raise ControlError("output_stop_storage_unavailable",
                               "durable output-stop settings are unavailable")
        record = {"client_id": client_id, "request_id": request_id,
                  "fingerprint": fingerprint, "state": "pending"}
        self._append_output_stop_request(record)
        token = (runtime_id, client_id, request_id, expected_revision,
                 fingerprint)
        previous_persistence_state = self._output_stop_persistence_state
        previous_persistence_error = self._output_stop_persistence_error
        pending = {"token": token, "client_id": client_id,
                   "request_id": request_id,
                   "expected_revision": expected_revision,
                   "enabled": enabled, "runout_cg": runout_cg,
                   "delay_ms": delay_ms, "reset_learning": reset_learning,
                   "baseline_changed": baseline_changed, "state": "pending",
                   "previous_persistence_state": previous_persistence_state,
                   "previous_persistence_error": previous_persistence_error}
        self._output_stop_pending = pending
        self._output_stop_persistence_state = "pending"
        self._output_stop_persistence_error = None
        self._publish_output_stop()
        return {"kind": "persist", "submit": submit, "record": record,
                "pending": pending, "request_id": request_id,
                "settings": {"enabled": enabled, "runout_cg": runout_cg,
                             "delay_ms": delay_ms}, "token": token}

    def _submit_output_stop_update(self, prepared):
        pending = prepared["pending"]
        record = prepared["record"]
        try:
            receipt = prepared["submit"](
                prepared["request_id"], prepared["settings"],
                prepared["token"], self.output_stop_persisted)
            if not isinstance(receipt, dict) or receipt.get("state") not in (
                    "queued", "running", "pending"):
                raise ControlError("output_stop_storage_unavailable",
                    "output-stop settings worker did not accept the write")
        except Exception as exc:
            error_code = getattr(exc, "code", "output_stop_storage_unavailable")
            self._acquire_control_api()
            try:
                if self._output_stop_pending is pending:
                    self._output_stop_pending = None
                record["state"] = "failed"
                record["error"] = {"code": error_code,
                                    "message": str(exc)[:160]}
                self._output_stop_persistence_state = \
                    pending["previous_persistence_state"]
                self._output_stop_persistence_error = error_code if \
                    pending["previous_persistence_state"] in (
                        "unavailable", "corrupt", "unknown") else \
                    pending["previous_persistence_error"]
                self._publish_output_stop()
            finally:
                self._release_control_api()
            if isinstance(exc, ControlError):
                raise
            raise ControlError(error_code, str(exc))
        self._acquire_control_api()
        try:
            if self._output_stop_pending is pending:
                pending["job_id"] = receipt.get("job_id")
            self._publish_output_stop()
        finally:
            self._release_control_api()
        result = self.output_stop_snapshot()
        result["request_id"] = prepared["request_id"]
        result["result"] = {"state": "pending",
                             "job_id": pending.get("job_id")}
        return result

    @_serialize_control_api
    def _output_stop_persist_complete_direct(self, token, completion):
        pending = getattr(self, "_output_stop_pending", None)
        if pending is None or pending.get("token") != token:
            return False
        record = None
        for item in self._output_stop_requests:
            if item.get("client_id") == pending["client_id"] and \
                    item.get("request_id") == pending["request_id"]:
                record = item
                break
        if record is None:
            pending["state"] = "saved_pending" \
                if completion.get("state") == "saved" else "unknown"
            self._output_stop_persistence_state = pending["state"]
            self._output_stop_persistence_error = "output_stop_request_evicted"
            self._publish_output_stop()
            return False
        state = completion.get("state")
        if state != "saved":
            record["state"] = "unknown" if state == "unknown" else "failed"
            record["error"] = dict(completion.get("error", {
                "code": "output_stop_settings_write_failed",
                "message": "output-stop settings were not saved"}))
            self._output_stop_pending = None
            self._output_stop_persistence_state = \
                "unknown" if state == "unknown" else pending.get(
                    "previous_persistence_state", "valid")
            self._output_stop_persistence_error = record["error"].get("code")
            self._publish_output_stop()
            return False
        output_stop = self._ensure_output_stop()
        if not self._owner_is_current() or output_stop is None or \
                output_stop.revision != pending["expected_revision"]:
            record["state"] = "saved_pending"
            record["error"] = {"code": "control_owner_unavailable",
                               "message": "saved settings await control-owner application"}
            pending["state"] = "saved_pending"
            self._output_stop_persistence_state = "saved_pending"
            self._output_stop_persistence_error = "control_owner_unavailable"
            self._publish_output_stop()
            return False
        try:
            output_stop.configure(pending["enabled"],
                pending["runout_cg"] / 100.0, pending["delay_ms"])
            if pending["reset_learning"] and \
                    not pending["baseline_changed"] and \
                    not output_stop.reset_learning():
                record["learning_reset_error"] = \
                    "learning reset could not be queued"
        except Exception as exc:
            record["state"] = "saved_pending"
            record["error"] = {"code": "output_stop_apply_failed",
                                "message": str(exc)[:160]}
            pending["state"] = "saved_pending"
            self._output_stop_persistence_state = "saved_pending"
            self._output_stop_persistence_error = "output_stop_apply_failed"
            self._publish_output_stop()
            return False
        record["state"] = "accepted"
        record.pop("error", None)
        self._output_stop_pending = None
        self._output_stop_persistence_state = "valid"
        self._output_stop_persistence_error = None
        self._publish_output_stop()
        return True
