"""Recipe, device, settings, power, wake, and current-state routes."""

try:
    from .connection_core import (
        MAX_CONTROL_BODY_BYTES,
        MAX_RECIPE_BODY_BYTES,
        MAX_TASK_VIEW_BODY_BYTES,
        MAX_WAKE_CONFIG_BODY_BYTES,
        ProtocolError,
        _error,
        _json_body,
        _reply
    )
except ImportError:
    from connection_core import (
        MAX_CONTROL_BODY_BYTES,
        MAX_RECIPE_BODY_BYTES,
        MAX_TASK_VIEW_BODY_BYTES,
        MAX_WAKE_CONFIG_BODY_BYTES,
        ProtocolError,
        _error,
        _json_body,
        _reply
    )

try:
    from .connection_state import (
        _browser_task_view,
        _graph_payload,
        _live_state_json_value
    )
except ImportError:
    from connection_state import (
        _browser_task_view,
        _graph_payload,
        _live_state_json_value
    )

try:
    from .connection_shots import (
        _valid_pump_strength_scope
    )
except ImportError:
    from connection_shots import (
        _valid_pump_strength_scope
    )

async def _handle_public_machine_routes(
        request, stream, writer, path, query, native, state_provider,
        live_state_provider, task_view, wake_service, machine_power_service,
        control_service, preferences_service):
    if request.method == "GET" and path == "/v1/recipes":
        runtime_id = state_provider().get("runtime_id")
        if not runtime_id or query.get("runtime_id") != runtime_id:
            await _reply(writer, 409, _error(
                "stale_runtime", "request targets another runtime"))
            return True
        try:
            if query.get("selected") == "1":
                if set(query) - {"runtime_id", "selected"}:
                    raise ValueError("Unexpected selected recipe query fields")
                await _reply(writer, 200, {"recipe": native.recipe_selected()})
                return True
            if "recipe_id" in query:
                if set(query) - {"runtime_id", "recipe_id", "revision"}:
                    raise ValueError("Unexpected recipe detail query fields")
                receipt = native.recipe_detail(query["recipe_id"],
                    int(query.get("revision", "0")))
            else:
                if set(query) - {"runtime_id", "offset", "limit"}:
                    raise ValueError("Unexpected recipe library query fields")
                receipt = native.recipe_page(int(query.get("offset", "0")),
                    int(query.get("limit", "8")), include_drafts=True)
        except (ValueError, TypeError) as exc:
            raise ProtocolError(str(exc))
        except Exception as exc:
            code = getattr(exc, "code", "recipe_read_failed")
            await _reply(writer, 400 if code.startswith("invalid_") else 503,
                         _error(code, exc))
            return True
        await _reply(writer, 202, receipt)
        return True

    if request.method == "POST" and path == "/v1/recipes":
        body = await _json_body(request, stream, MAX_RECIPE_BODY_BYTES)
        if isinstance(body, dict) and "profile" in body:
            required = {"runtime_id", "action", "recipe_id", "name", "profile"}
            optional = {"coffee_weight_g", "target_output_g", "target_time_s",
                        "target_temperature_c"}
            action = body.get("action")
            if action == "revise":
                required.add("expected_revision")
            if action not in ("create", "revise") or not required.issubset(body) or \
                    set(body) - required - optional or \
                    (action == "revise" and (type(body["expected_revision"]) is not int or
                                             body["expected_revision"] <= 0)):
                raise ProtocolError("invalid stage recipe request fields")
            runtime_id = state_provider().get("runtime_id")
            if not runtime_id or body.get("runtime_id") != runtime_id:
                await _reply(writer, 409, _error(
                    "stale_runtime", "request targets another runtime"))
                return True
            try:
                receipt = native.recipe_profile_save(body["recipe_id"],
                    body.get("expected_revision", 0), body["name"],
                    body.get("coffee_weight_g"), body.get("target_output_g"),
                    body.get("target_time_s"), body.get("target_temperature_c"),
                    body["profile"])
            except Exception as exc:
                code = getattr(exc, "code", "recipe_save_failed")
                await _reply(writer, 400 if code.startswith("invalid_") else 503,
                             _error(code, exc))
                return True
            await _reply(writer, 202, receipt)
            return True
        fields = ("name", "coffee_kind", "coffee_beans", "coffee_weight_g",
                  "grind_number", "grind_letter", "target_time_s",
                  "target_output_g", "target_temperature_c",
                  "pump_strength_percent")
        preinfusion_fields = ("preinfusion_enabled",
                              "preinfusion_start_percent",
                              "preinfusion_target_pressure_mbar",
                              "bloom_duration_s")
        pressurized_bloom_field = "pressurized_bloom_duration_s"
        has_pressurized_bloom = isinstance(body, dict) and \
            pressurized_bloom_field in body
        expected = set(fields) | {"runtime_id", "action", "recipe_id"}
        has_preinfusion = isinstance(body, dict) and any(
            field in body for field in preinfusion_fields) or has_pressurized_bloom
        if has_preinfusion:
            expected.update(preinfusion_fields)
        if has_pressurized_bloom:
            expected.add(pressurized_bloom_field)
        if isinstance(body, dict) and body.get("action") == "revise":
            expected.add("expected_revision")
        if not isinstance(body, dict) or set(body) != expected or \
                body.get("action") not in ("create", "revise"):
            raise ProtocolError("invalid recipe request fields")
        runtime_id = state_provider().get("runtime_id")
        if not runtime_id or body.get("runtime_id") != runtime_id:
            await _reply(writer, 409, _error(
                "stale_runtime", "request targets another runtime"))
            return True
        args = [body["recipe_id"]]
        if body["action"] == "revise":
            args.append(body["expected_revision"])
        args.extend(body[field] for field in fields)
        if has_preinfusion:
            args.extend(body[field] for field in preinfusion_fields)
        if has_pressurized_bloom:
            args.append(body[pressurized_bloom_field])
        try:
            receipt = getattr(native, "recipe_" + body["action"])(*args)
        except Exception as exc:
            code = getattr(exc, "code", "recipe_save_failed")
            await _reply(writer, 400 if code.startswith("invalid_") else 503,
                         _error(code, exc))
            return True
        await _reply(writer, 202, receipt)
        return True

    if request.method == "GET" and path.startswith("/v1/recipes/jobs/"):
        runtime_id = state_provider().get("runtime_id")
        if not runtime_id or query.get("runtime_id") != runtime_id:
            await _reply(writer, 409, _error(
                "stale_runtime", "request targets another runtime"))
            return True
        raw_id = path[len("/v1/recipes/jobs/"):]
        if not raw_id.isdigit() or not 0 < int(raw_id) <= 0xffffffff:
            raise ProtocolError("recipe job id must be a positive integer")
        job = dict(native.shot_job(int(raw_id)))
        job.pop("bytes", None)
        value = job.get("value")
        if query.get("effective") == "1" and isinstance(value, dict) and \
                "name" in value and "revision" in value and not value.get("profile_kind") and \
                callable(getattr(task_view, "legacy_plan", None)):
            value["effective_plan"] = task_view.legacy_plan(value)
        await _reply(writer, 200, job)
        return True

    if request.method == "GET" and path == "/v1/task-view":
        if task_view is None:
            await _reply(writer, 503, _error(
                "task_view_unavailable", "task view is unavailable"))
            return True
        await _reply(writer, 200, _browser_task_view(
            task_view.status(packed_traces=True)))
        return True

    if request.method == "GET" and path == "/v1/pump-interface":
        await _reply(writer, 200, {"status": native.pump_strength_status()})
        return True

    if request.method == "PUT" and path == "/v1/pump-interface":
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        if set(body) != {"mode", "expected_idle_generation"}:
            raise ProtocolError("invalid pump interface request fields")
        mode = body.get("mode")
        expected_idle_generation = body.get("expected_idle_generation")
        if mode not in ("uart", "i2c"):
            raise ProtocolError("mode must be uart or i2c")
        if isinstance(expected_idle_generation, bool) or \
                not isinstance(expected_idle_generation, int) or \
                not 1 <= expected_idle_generation <= 0xffffffff:
            raise ProtocolError("a positive expected_idle_generation is required")
        try:
            native.pump_interface_select(mode, expected_idle_generation)
        except Exception as exc:
            code = getattr(exc, "code", "pump_interface_select_failed")
            status = 409 if code == "pump_interface_busy" else \
                     400 if code.startswith("invalid_") else 503
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 202, {"accepted": True})
        return True

    if request.method in ("GET", "PUT") and path == "/v1/uart-capture":
        enabled = None
        if request.method == "PUT":
            body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
            if not isinstance(body, dict) or set(body) != {"enabled"} or \
                    type(body["enabled"]) is not bool:
                raise ProtocolError("enabled must be boolean")
            enabled = body["enabled"]
        try:
            value = native.uart_capture_settings(enabled)
        except Exception as exc:
            await _reply(writer, 503, _error("uart_capture_settings_failed", exc))
            return True
        await _reply(writer, 200, value)
        return True

    if request.method in ("GET", "PUT") and path == "/v1/flow-debug-capture":
        enabled = None
        if request.method == "PUT":
            body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
            if not isinstance(body, dict) or set(body) != {"enabled"} or \
                    type(body["enabled"]) is not bool:
                raise ProtocolError("enabled must be boolean")
            enabled = body["enabled"]
        try:
            value = native.flow_debug_capture_settings(enabled)
        except Exception as exc:
            await _reply(writer, 503,
                _error("flow_debug_capture_settings_failed", exc))
            return True
        await _reply(writer, 200, value)
        return True

    if request.method == "GET" and path == "/v1/display/settings":
        rotation_status = getattr(
            preferences_service, "display_rotation_status", None)
        if not callable(rotation_status):
            await _reply(writer, 503, _error(
                "display_settings_unavailable",
                "display rotation settings are unavailable"))
            return True
        try:
            result = rotation_status()
        except Exception as exc:
            code = getattr(exc, "code", "display_settings_unavailable")
            await _reply(writer, 503, _error(code, exc))
            return True
        await _reply(writer, 200, result)
        return True

    if request.method == "PUT" and path == "/v1/display/settings":
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        expected = {"runtime_id", "request_id", "expected_revision", "rotation"}
        if not isinstance(body, dict) or set(body) != expected or \
                not isinstance(body.get("runtime_id"), str) or \
                not body.get("runtime_id") or \
                not isinstance(body.get("request_id"), str) or \
                not body.get("request_id") or \
                isinstance(body.get("expected_revision"), bool) or \
                not isinstance(body.get("expected_revision"), int) or \
                body.get("expected_revision") < 0 or \
                isinstance(body.get("rotation"), bool) or \
                not isinstance(body.get("rotation"), int) or \
                not 0 <= body.get("rotation") <= 3:
            await _reply(writer, 400, _error(
                "invalid_display_settings_request",
                "request requires runtime, request id, revision and rotation 0..3"))
            return True
        request_rotation = getattr(
            preferences_service, "display_rotation_request", None)
        if not callable(request_rotation):
            await _reply(writer, 503, _error(
                "display_settings_unavailable",
                "display rotation settings are unavailable"))
            return True
        try:
            receipt = request_rotation(
                body["request_id"], body["rotation"],
                body["expected_revision"], body["runtime_id"])
        except Exception as exc:
            code = getattr(exc, "code", "display_settings_update_failed")
            status = 400 if code.startswith("invalid_") else \
                409 if code in ("stale_runtime",
                                "stale_display_settings_revision",
                                "display_settings_busy",
                                "display_settings_request_id_conflict") else 503
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 202 if receipt.get("state") in
                     ("queued", "running") else 200, receipt)
        return True

    if request.method == "GET" and path == "/v1/graph-settings":
        snapshot = getattr(preferences_service,
                           "graph_settings_snapshot", None)
        if not callable(snapshot):
            await _reply(writer, 503, _error(
                "graph_settings_unavailable",
                "graph settings storage is unavailable"))
            return True
        try:
            result = snapshot()
        except Exception as exc:
            code = getattr(exc, "code", "graph_settings_unavailable")
            await _reply(writer, 503, _error(code, exc))
            return True
        await _reply(writer, 200, result)
        return True

    if request.method == "PUT" and path == "/v1/graph-settings":
        body = await _json_body(request, stream, MAX_CONTROL_BODY_BYTES)
        expected = {"runtime_id", "request_id", "expected_revision", "mask"}
        if not isinstance(body, dict) or set(body) != expected or \
                not isinstance(body.get("runtime_id"), str) or \
                not body.get("runtime_id") or \
                not isinstance(body.get("request_id"), str) or \
                not body.get("request_id") or \
                isinstance(body.get("expected_revision"), bool) or \
                not isinstance(body.get("expected_revision"), int) or \
                body.get("expected_revision") < 0 or \
                isinstance(body.get("mask"), bool) or \
                not isinstance(body.get("mask"), int) or \
                not 0 <= body.get("mask") <= 0x1f:
            await _reply(writer, 400, _error(
                "invalid_graph_settings_request",
                "request requires runtime, request id, revision and a 5-bit mask"))
            return True
        submit = getattr(preferences_service,
                         "submit_graph_mask_update", None)
        if not callable(submit):
            await _reply(writer, 503, _error(
                "graph_settings_unavailable",
                "graph settings storage is unavailable"))
            return True
        try:
            receipt = submit(body["request_id"], body["mask"],
                body["expected_revision"], body["runtime_id"])
        except Exception as exc:
            code = getattr(exc, "code", "graph_settings_update_failed")
            status = 400 if code.startswith("invalid_") else \
                409 if code in ("stale_runtime",
                                "stale_graph_settings_revision",
                                "graph_settings_busy",
                                "graph_settings_request_id_conflict") else 503
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 202 if receipt.get("state") in
                     ("queued", "running") else 200, receipt)
        return True

    if request.method == "POST" and path == "/v1/task-view/actions":
        if task_view is None:
            await _reply(writer, 503, _error(
                "task_view_unavailable", "task view is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_TASK_VIEW_BODY_BYTES)
        if not isinstance(body, dict) or set(body) not in (
                {"runtime_id", "action"},
                {"runtime_id", "action", "enabled"},
                {"runtime_id", "action", "recipe_id", "revision"},
                {"runtime_id", "action", "percent", "expected_shot_id",
                 "expected_idle_generation"},
                {"runtime_id", "action", "expected_shot_id",
                 "expected_idle_generation"}):
            await _reply(writer, 400, _error(
                "invalid_task_view_action",
                "request must contain runtime_id and action"))
            return True
        if body.get("runtime_id") != getattr(task_view, "runtime_id", None):
            await _reply(writer, 409, _error(
                "stale_runtime", "request targets another runtime"))
            return True
        action = body.get("action")
        if action in ("left", "right", "up", "down", "center"):
            valid_action = "enabled" not in body and "recipe_id" not in body
        elif action == "override":
            valid_action = type(body.get("enabled")) is bool and \
                "recipe_id" not in body
        elif action == "select_recipe":
            valid_action = isinstance(body.get("recipe_id"), str) and \
                bool(body.get("recipe_id")) and \
                isinstance(body.get("revision"), int) and \
                not isinstance(body.get("revision"), bool) and \
                body.get("revision") > 0 and "enabled" not in body
        elif action == "pump_strength_override":
            valid_action = type(body.get("percent")) is int and \
                0 <= body.get("percent") <= 100 and \
                _valid_pump_strength_scope(
                    body.get("expected_shot_id"),
                    body.get("expected_idle_generation"))
        elif action == "pump_strength_reset":
            valid_action = _valid_pump_strength_scope(
                body.get("expected_shot_id"),
                body.get("expected_idle_generation"))
        else:
            valid_action = False
        if not valid_action:
            await _reply(writer, 400, _error(
                "invalid_task_view_action", "action is invalid"))
            return True
        if not task_view.action(action, enabled=body.get("enabled"),
                recipe_id=body.get("recipe_id"), revision=body.get("revision"),
                pump_strength_percent=body.get("percent"),
                expected_shot_id=body.get("expected_shot_id"),
                expected_idle_generation=body.get(
                    "expected_idle_generation")):
            await _reply(writer, 409, _error(
                "task_view_action_rejected", "action is not available now"))
            return True
        await _reply(writer, 200, {"accepted": True,
            "task_view": _browser_task_view(
                task_view.status(packed_traces=True))})
        return True

    if request.method == "GET" and path == "/v1/power":
        if machine_power_service is None:
            await _reply(writer, 503, _error(
                "machine_power_unavailable",
                "machine power settings are unavailable"))
            return True
        await _reply(writer, 200, machine_power_service.status())
        return True

    if request.method == "PUT" and path == "/v1/power":
        if machine_power_service is None:
            await _reply(writer, 503, _error(
                "machine_power_unavailable",
                "machine power settings are unavailable"))
            return True
        body = await _json_body(request, stream, MAX_TASK_VIEW_BODY_BYTES)
        expected = {"runtime_id", "revision", "enabled", "host",
                    "expected_device_id", "no_shot_minutes",
                    "after_shot_minutes"}
        if not isinstance(body, dict) or set(body) != expected:
            await _reply(writer, 400, _error(
                "invalid_machine_power_config",
                "request must include the current revision and all settings"))
            return True
        config = {name: body[name] for name in (
            "enabled", "host", "expected_device_id",
            "no_shot_minutes", "after_shot_minutes")}
        try:
            result = machine_power_service.configure(
                body.get("runtime_id"), body.get("revision"), config)
        except Exception as exc:
            code = getattr(exc, "code", "invalid_machine_power_config")
            status = 409 if code in ("stale_runtime", "stale_revision",
                                      "settings_busy") \
                else 503 if code in ("storage_write_failed",
                                      "worker_unavailable") else 400
            await _reply(writer, status, _error(code, exc))
            return True
        await _reply(writer, 200, result)
        return True

    if request.method == "POST" and path == "/v1/power/activity":
        if machine_power_service is None:
            await _reply(writer, 503, _error(
                "machine_power_unavailable",
                "machine power settings are unavailable"))
            return True
        body = await _json_body(request, stream, MAX_TASK_VIEW_BODY_BYTES)
        if not isinstance(body, dict) or set(body) != {"runtime_id"}:
            await _reply(writer, 400, _error(
                "invalid_machine_power_activity",
                "request must contain the current runtime_id"))
            return True
        try:
            result = machine_power_service.note_interaction(
                body.get("runtime_id"), "browser")
        except Exception as exc:
            code = getattr(exc, "code", "invalid_machine_power_activity")
            await _reply(writer, 409 if code == "stale_runtime" else 400,
                         _error(code, exc))
            return True
        await _reply(writer, 200, result)
        return True

    if request.method == "GET" and path == "/v1/wake":
        if wake_service is None:
            await _reply(writer, 503, _error(
                "wake_unavailable", "wake action is unavailable"))
            return True
        await _reply(writer, 200, wake_service.status())
        return True

    if request.method == "PUT" and path == "/v1/wake":
        if wake_service is None:
            await _reply(writer, 503, _error(
                "wake_unavailable", "wake action is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_WAKE_CONFIG_BODY_BYTES)
        if not isinstance(body, dict) or set(body) != {"method", "url"}:
            await _reply(writer, 400, _error(
                "invalid_wake_config", "request must contain method and URL"))
            return True
        if not isinstance(body.get("url"), str):
            await _reply(writer, 400, _error(
                "invalid_wake_config", "URL must be text"))
            return True
        try:
            wake_service.configure(body.get("method"), body.get("url"))
        except Exception as exc:
            code = getattr(exc, "code", "invalid_wake_config")
            await _reply(writer, 400 if code.startswith("invalid") or
                code in ("nonlocal_url", "https_unsupported") else 503,
                _error(code, "wake configuration was rejected"))
            return True
        await _reply(writer, 200, wake_service.status())
        return True

    if request.method == "POST" and path == "/v1/wake":
        if wake_service is None:
            await _reply(writer, 503, _error(
                "wake_unavailable", "wake action is unavailable"))
            return True
        body = await _json_body(request, stream, MAX_TASK_VIEW_BODY_BYTES)
        if not isinstance(body, dict) or set(body) != {"runtime_id", "request_id"}:
            await _reply(writer, 400, _error(
                "invalid_wake_request",
                "request must contain runtime_id and request_id"))
            return True
        try:
            result = wake_service.request(body.get("runtime_id"),
                                          body.get("request_id"))
        except Exception as exc:
            code = getattr(exc, "code", "wake_request_failed")
            status = 409 if code in ("wake_busy", "stale_runtime") else \
                503 if code == "wake_not_configured" else 400
            await _reply(writer, status, _error(code,
                "wake request was rejected"))
            return True
        if machine_power_service is not None:
            try:
                machine_power_service.note_interaction(
                    body.get("runtime_id"), "wake")
            except Exception:
                pass
        await _reply(writer, 202, result)
        return True

    if request.method == "GET" and path == "/v1/state":
        provider = live_state_provider if callable(live_state_provider) else \
            state_provider
        state = provider()
        output_stop_status = getattr(control_service,
                                     "output_stop_snapshot", None)
        pump_flow_status = getattr(control_service,
                                   "pump_flow_snapshot", None)
        if isinstance(state, dict) and (callable(output_stop_status) or
                                         callable(pump_flow_status)):
            state = dict(state)
            if callable(output_stop_status):
                state["output_stop"] = output_stop_status(False)
            if callable(pump_flow_status):
                try:
                    state["target_flow"] = pump_flow_status(False)
                except Exception:
                    state["target_flow"] = {
                        "available": False,
                        "runtime_id": getattr(control_service.transport,
                                               "runtime_id", None),
                        "settings_persistence":
                            "stored across restarts; defaults used when no record exists",
                        "settings_persistence_state": "unavailable",
                        "settings_persistence_error":
                            "target_flow_storage_unavailable"}
        if isinstance(state, dict):
            value = _live_state_json_value(state)
            value["graphs"] = _graph_payload(
                state.get("machine"), state.get("runtime_id"),
                query.get("cursor"))
        else:
            value = state
        await _reply(writer, 200, value)
        return True
    return False
