"""Live-state and graph projection for the typed controller API."""

_LIVE_MACHINE_FIELDS = (
    "temperature_c", "sensor_temperature_c", "display_offset_c",
    "target_temperature_c", "steam_target_temperature_c",
    "effective_target_temperature_c", "steam_mode",
    "steam_mode_known", "steam_mode_source", "sample_age_ms", "sequence",
    "monotonic_us", "heater_percent", "heater_samples", "timer_state",
    "timer_text", "extraction_windows", "graph_epoch", "graph_sequence",
    "graph_head_us", "scale_flow_epoch", "scale_flow_revision",
)
_LIVE_DATA_PLANE_FIELDS = (
    "shot_history_revision", "active_path", "shot_admission_dropped",
    "shot_live_phase", "shot_live_id",
    "shot_live_has_machine_end", "shot_live_start_monotonic_us",
    "shot_live_machine_end_us", "shot_live_has_cup_onset",
    "shot_live_cup_onset_us",
    "shot_live_has_bloom_start_us", "shot_live_bloom_start_us",
    "shot_live_has_bloom_end_us", "shot_live_bloom_end_us",
    "shot_live_has_normal_brew_start_us",
    "shot_live_normal_brew_start_us",
    "shot_live_preinfusion_failure_reason",
    "shot_live_preinfusion_stop_request_failed",
    "native_request_valid", "native_request_requested_monotonic_us",
    "native_request_shot_id",
    "pressure_input_capacity", "pressure_input_depth",
    "pressure_input_high_water", "pressure_input_dropped",
    "pressure_pending_capacity", "pressure_pending_depth",
    "pressure_pending_high_water", "pressure_pending_dropped",
)
_LIVE_SCALE_FIELDS = (
    "state", "stage", "start_requested", "connected", "sample_valid",
    "sample_fresh", "sample_age_ms", "sample_sequence", "sample_generation",
    "connection_generation", "sample_received_us", "weight_cg",
    "reported_flow_cg_s", "scale_timer_ms", "battery_percent", "smoothing",
    "scan_generation",
)
_LIVE_SCALE_BREW_TIMER_FIELDS = (
    "state",
)
_LIVE_SCALE_DEVICE_FIELDS = ("address", "address_type", "name")
_LIVE_SCALE_CANDIDATE_FIELDS = (
    "candidate_id", "scan_generation", "address", "address_type", "name", "rssi",
    "service_uuid",
)

def _live_scale_json_value(value):
    if not isinstance(value, dict):
        return {}
    result = {name: value[name] for name in _LIVE_SCALE_FIELDS if name in value}
    for name in ("selected_device", "remembered_device"):
        device = value.get(name)
        if isinstance(device, dict):
            result[name] = {field: device[field] for field in _LIVE_SCALE_DEVICE_FIELDS
                            if field in device}
    candidates = value.get("candidates")
    if isinstance(candidates, (list, tuple)):
        result["candidates"] = [
            {field: candidate[field] for field in _LIVE_SCALE_CANDIDATE_FIELDS
             if field in candidate}
            for candidate in candidates[:8] if isinstance(candidate, dict)
        ]
    tare = value.get("tare")
    if isinstance(tare, dict):
        result["tare"] = {name: tare[name] for name in ("request_id", "state")
                           if name in tare}
    brew_timer = value.get("brew_timer")
    if isinstance(brew_timer, dict):
        result["brew_timer"] = {
            name: brew_timer[name] for name in _LIVE_SCALE_BREW_TIMER_FIELDS
            if name in brew_timer
        }
    selection_storage = value.get("selection_storage")
    if isinstance(selection_storage, dict):
        storage = {"state": selection_storage.get("state")}
        error = selection_storage.get("error")
        if isinstance(error, str):
            storage["error"] = error[:80]
        result["selection_storage"] = storage
    return result


def _pump_percent(value, valid=True):
    if valid is True and type(value) is int and 0 <= value <= 100:
        return value
    return None


def _browser_pump_strength(value):
    if not isinstance(value, dict):
        return None
    shot_active = value.get("shot_active") is True
    desired = _pump_percent(value.get("desired_percent"),
                            value.get("desired_valid") is True)
    acknowledged = _pump_percent(value.get("acknowledged_percent"),
                                 value.get("acknowledged_valid") is True)
    reported = _pump_percent(value.get("reported_level_percent"),
                             value.get("reported_level_valid") is True)
    if reported is None:
        reported = _pump_percent(value.get("dimmer_level_percent"),
                                 value.get("dimmer_level_valid") is True)
    recipe = _pump_percent(value.get("shot_recipe_percent") if shot_active else
                           value.get("selected_percent"))
    target = desired if desired is not None else recipe if shot_active else 100
    flow_active = shot_active and value.get("flow_shot_enabled") is True
    manual_override = value.get("override_active") is True
    source = "flow" if flow_active else "manual" if (
        manual_override or not shot_active and value.get("idle_request_valid") is True
    ) else "recipe" if shot_active else "idle"
    readiness = value.get("readiness")
    if not isinstance(readiness, str):
        readiness = "unavailable"
    calibration_ready = value.get("startup_calibration_valid") is True and \
        value.get("startup_calibration_state") == "ready" and \
        value.get("startup_calibration_frequency_valid") is True and \
        value.get("startup_calibration_get_valid") is True and \
        value.get("startup_calibration_get_percent") == 0
    pending = value.get("idle_apply_pending") is True or \
        value.get("override_pending") is True or \
        value.get("flow_change_pending") is True or \
        value.get("interface_transition_pending") is True or \
        value.get("recovery_pending") is True or \
        value.get("pending_percent") is not None or readiness == "waiting"
    if shot_active and desired is not None and acknowledged != desired:
        pending = True
    error = None
    for name in ("interface_error", "startup_calibration_error", "error"):
        candidate = value.get(name)
        if isinstance(candidate, str) and candidate:
            error = candidate
            break
    frequency = value.get("frequency_hz")
    if value.get("frequency_valid") is not True or type(frequency) is not int:
        frequency = None
    recipe_id = value.get("selected_recipe_id")
    if not isinstance(recipe_id, str) or not recipe_id:
        recipe_id = None
    recipe_revision = value.get("selected_recipe_revision")
    if type(recipe_revision) is not int or recipe_revision <= 0:
        recipe_revision = None
    action_context = None
    shot_id = value.get("shot_id")
    if shot_active and isinstance(shot_id, str) and shot_id:
        action_context = {"kind": "shot", "shot_id": shot_id}
        if recipe_id is not None:
            action_context["recipe_id"] = recipe_id
        if recipe_revision is not None:
            action_context["recipe_revision"] = recipe_revision
    else:
        generation = value.get("idle_generation")
        if type(generation) is int and generation > 0 and \
                recipe_id is not None and recipe_revision is not None:
            action_context = {"kind": "idle", "idle_generation": generation,
                              "recipe_id": recipe_id,
                              "recipe_revision": recipe_revision}
    return {
        "target_percent": target,
        "requested_percent": desired,
        "accepted_percent": acknowledged,
        "reported_percent": reported,
        "recipe_percent": recipe,
        "source": source,
        "readiness": readiness,
        "calibration_ready": calibration_ready,
        "connected": value.get("interface_connected") is True,
        "error": error,
        "pending": pending,
        "output_unknown": value.get("set_ack_uncertain") is True,
        "frequency_hz": frequency,
        "manual_override": manual_override,
        "action_context": action_context,
    }


def _trace_byte(values, index, default):
    try:
        value = values[index]
    except (IndexError, TypeError):
        return default
    if type(value) is int and 0 <= value <= 255:
        return value
    return default


def _browser_chart_trace(value):
    trace = value.get("trace")
    pump_trace = value.get("pump_trace")
    pressure_trace = value.get("pressure_trace")
    weight_trace = value.get("weight_trace")
    target_pressure_trace = value.get("target_pressure_trace")
    bins = value.get("trace_bins")
    if type(bins) is not int or bins <= 0:
        try:
            bins = len(trace) // 4
        except TypeError:
            bins = 76
    target = value.get("trace_target_s")
    if isinstance(target, bool) or not isinstance(target, (int, float)) or target <= 0:
        target = 40
    revision = value.get("trace_revision")
    if type(revision) is not int or revision < 0:
        revision = 0
    result = {"schema": "coffee-task-trace-v1",
              "units": ["deci_c", "percent", "centi_g_s", "percent", "decibar"],
              "bins": bins, "target_s": target, "revision": revision}
    rows = []
    if weight_trace is not None:
        result["units"].append("half_g")
        if target_pressure_trace is not None:
            result["units"].append("target_decibar")
    for index in range(bins):
        offset = index * 4
        low = _trace_byte(trace, offset, 255)
        high = _trace_byte(trace, offset + 1, 255)
        temperature = low | (high << 8)
        rows.append([
            temperature,
            _trace_byte(trace, offset + 2, 255),
            _trace_byte(trace, offset + 3, 255),
            _trace_byte(pump_trace, index, 255),
            _trace_byte(pressure_trace, index, 254),
        ])
        if weight_trace is not None:
            rows[-1].append(_trace_byte(weight_trace, index, 254))
            if target_pressure_trace is not None:
                rows[-1].append(_trace_byte(target_pressure_trace, index, 254))
    result["rows"] = rows
    return result


def _browser_task_view(value):
    if not isinstance(value, dict):
        return value
    result = dict(value)
    pump = _browser_pump_strength(value.get("pump_strength"))
    result["pump_strength"] = pump
    result["chart_trace"] = _browser_chart_trace(value)
    for name in ("trace", "pump_trace", "pressure_trace", "weight_trace", "target_pressure_trace", "trace_bins",
                 "trace_target_s", "trace_revision"):
        result.pop(name, None)
    return result


def _live_state_json_value(value):
    """Select the compact presentation fields used by the browser poll."""
    if not isinstance(value, dict):
        return value
    result = {}
    for name in ("schema", "runtime_id", "profile_revision", "release_id",
                 "firmware_version"):
        if name in value:
            result[name] = value[name]
    machine = value.get("machine")
    if isinstance(machine, dict):
        result["machine"] = {name: machine[name] for name in _LIVE_MACHINE_FIELDS
                              if name in machine}
    task_view = value.get("task_view")
    if isinstance(task_view, dict):
        result["task_view"] = _browser_task_view(task_view)
    machine_power = value.get("machine_power")
    if isinstance(machine_power, dict):
        result["machine_power"] = dict(machine_power)
    network = value.get("network")
    if isinstance(network, dict) and isinstance(network.get("connected"), bool):
        result["network"] = {"connected": network["connected"]}
    scale = value.get("scale")
    if isinstance(scale, dict):
        result["scale"] = _live_scale_json_value(scale)
    pressure = value.get("pressure")
    if isinstance(pressure, dict):
        result["pressure"] = dict(pressure)
    output_stop = value.get("output_stop")
    if isinstance(output_stop, dict):
        result["output_stop"] = dict(output_stop)
    target_flow = value.get("target_flow")
    if isinstance(target_flow, dict):
        result["target_flow"] = dict(target_flow)
    transport = value.get("transport")
    if isinstance(transport, dict):
        result["transport"] = {
            name: transport[name]
            for name in ("state", "generated_command_available")
            if name in transport
        }
    data_plane = value.get("data_plane")
    if isinstance(data_plane, dict):
        result["data_plane"] = {
            name: data_plane[name]
            for name in _LIVE_DATA_PLANE_FIELDS if name in data_plane
        }
    return result


def _graph_cursor_parse(value):
    if not isinstance(value, str) or len(value) > 128:
        return None
    parts = value.split("~")
    if len(parts) != 6 or parts[0] != "1":
        return None
    runtime_id = parts[1]
    if any(not part or any(char < "0" or char > "9" for char in part)
           for part in parts[2:]):
        return None
    try:
        numbers = tuple(int(part) for part in parts[2:])
    except (TypeError, ValueError):
        return None
    if any(number < 0 for number in numbers):
        return None
    return runtime_id, numbers[0], numbers[1], numbers[2], numbers[3]


def _graph_payload(machine, runtime_id, cursor_value):
    machine = machine if isinstance(machine, dict) else {}
    runtime_id = runtime_id if isinstance(runtime_id, str) else ""
    if "~" in runtime_id or len(runtime_id) > 64:
        runtime_id = ""
    graph_epoch = machine.get("graph_epoch", 0)
    graph_sequence = machine.get("graph_sequence", 0)
    graph_head_us = machine.get("graph_head_us", 0)
    flow_epoch = machine.get("scale_flow_epoch", 1)
    flow_revision = machine.get("scale_flow_revision", 0)
    if not isinstance(graph_epoch, int) or isinstance(graph_epoch, bool):
        graph_epoch = 0
    if not isinstance(graph_sequence, int) or isinstance(graph_sequence, bool):
        graph_sequence = 0
    if not isinstance(graph_head_us, int) or isinstance(graph_head_us, bool):
        graph_head_us = 0
    if not isinstance(flow_epoch, int) or isinstance(flow_epoch, bool):
        flow_epoch = 1
    if not isinstance(flow_revision, int) or isinstance(flow_revision, bool):
        flow_revision = 0
    base_us = machine.get("monotonic_us", 0)
    if not isinstance(base_us, int) or isinstance(base_us, bool):
        base_us = 0

    temperature_values = machine.get("temperature_graph_60s")
    heater_values = machine.get("heater_graph_60s")
    timestamps = machine.get("temperature_graph_times_us")
    if not isinstance(temperature_values, (list, tuple)):
        temperature_values = ()
    if not isinstance(heater_values, (list, tuple)):
        heater_values = ()
    if not isinstance(timestamps, (list, tuple)):
        timestamps = ()
    count = min(len(temperature_values), len(heater_values), len(timestamps), 60)
    temperature_points = []
    temperature_start = len(temperature_values) - count
    heater_start = len(heater_values) - count
    timestamp_start = len(timestamps) - count
    for offset in range(count):
        at_us = timestamps[timestamp_start + offset]
        if not isinstance(at_us, int) or isinstance(at_us, bool):
            continue
        temperature_points.append([
            (at_us - base_us) // 1000,
            temperature_values[temperature_start + offset],
            heater_values[heater_start + offset]])
    oldest_sequence = max(1, graph_sequence - count + 1)

    flow_points = machine.get("scale_flow_graph_60s")
    if not isinstance(flow_points, (list, tuple)):
        flow_points = ()
    flow_points = flow_points[-60:]
    parsed = _graph_cursor_parse(cursor_value)
    same_runtime = parsed is not None and parsed[0] == runtime_id
    cursor_graph_epoch = parsed[1] if same_runtime else -1
    cursor_graph_sequence = parsed[2] if same_runtime else -1
    cursor_flow_epoch = parsed[3] if same_runtime else -1
    cursor_flow_revision = parsed[4] if same_runtime else -1

    temperature_full = not same_runtime or cursor_graph_epoch != graph_epoch or \
        cursor_graph_sequence > graph_sequence or \
        cursor_graph_sequence < oldest_sequence - 1
    if temperature_full:
        selected_temperature = temperature_points
    else:
        first = max(0, cursor_graph_sequence - oldest_sequence + 1)
        selected_temperature = temperature_points[first:]

    flow_oldest_revision = None
    normalized_flow = []
    for point in flow_points:
        if not isinstance(point, (list, tuple)) or len(point) < 5:
            continue
        at_us, rate, sequence, point_id, point_revision = point[:5]
        if not isinstance(at_us, int) or isinstance(at_us, bool) or \
                not isinstance(point_revision, int) or isinstance(point_revision, bool):
            continue
        flow_oldest_revision = point_revision if flow_oldest_revision is None else \
            min(flow_oldest_revision, point_revision)
        normalized_flow.append([
            (at_us - base_us) // 1000, rate, sequence, point_id,
            point_revision])
    flow_full = not same_runtime or cursor_flow_epoch != flow_epoch or \
        cursor_flow_revision > flow_revision or \
        (flow_oldest_revision is not None and
         cursor_flow_revision < flow_oldest_revision - 1)
    if flow_full:
        selected_flow = normalized_flow
    else:
        selected_flow = [point for point in normalized_flow
                         if point[4] > cursor_flow_revision]

    token = "1~%s~%d~%d~%d~%d" % (
        runtime_id, graph_epoch, graph_sequence, flow_epoch, flow_revision)
    return {
        "cursor": token,
        "base_monotonic_us": base_us,
        "temperature": {
            "epoch": graph_epoch, "sequence": graph_sequence,
            "head_us": graph_head_us, "full": temperature_full,
            "points": selected_temperature,
        },
        "flow": {
            "epoch": flow_epoch, "revision": flow_revision,
            "full": flow_full,
            "points": [point[:4] for point in selected_flow],
        },
    }
