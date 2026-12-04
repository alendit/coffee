"""Shared control limits, errors, compilers, and native requests."""

try:
    from . import lcc_protocol
except ImportError:
    import lcc_protocol

DIRECTIONS = ("lcc_to_gicar", "gicar_to_lcc")
ACTION_CODES = {"pass": 0, "patch": 1, "replace": 2, "drop": 3}
MAX_RULES_PER_DIRECTION = 8
MAX_POLL_EVENTS = 16
MAX_NATIVE_RECEIPTS = 16
MIN_HOLD_US = 1000
MAX_HOLD_US = 250000
MIN_LEASE_MS = 10
MAX_LEASE_MS = 60000
MANUAL_CONTROL_LEASE_MS = 10000
MANUAL_CONTROL_REQUESTS = 16
OUTPUT_STOP_REQUESTS = 16
MANUAL_CONTROL_CLIENTS = 8
CONTROL_OWNER_QUEUE_CAPACITY = 8
CONTROL_OWNER_RELEASE_CAPACITY = 8
CONTROL_OWNER_SYNC_WAIT_MS = 2000
MANUAL_HEAT_CYCLE_FRAMES = 20
MANUAL_LIGHT_SIGNALS = ("manometer_light", "top_brew_led",
                        "middle_steam_led", "bottom_hot_water_led")
MANUAL_SIGNALS = MANUAL_LIGHT_SIGNALS + (
    "brew_path_pump", "brew_path_valve", "brew_button", "steam_button",
    "hot_water_button")
MANUAL_CONTROL_SIGNALS = MANUAL_SIGNALS + ("heater_request",)
MIN_INJECTION_DEADLINE_MS = 10
MAX_INJECTION_DEADLINE_MS = 60000
_DIRECTION_INDEX = {name: index for index, name in enumerate(DIRECTIONS)}
_SIGNAL_RULE_IDS = {"lcc_to_gicar": 0xC001, "gicar_to_lcc": 0xC002}

class ControlError(Exception):
    def __init__(self, code, message):
        self.code = code
        self.message = message

    def __str__(self):
        return self.message


def _integer(value, name, minimum, maximum):
    if isinstance(value, bool) or not isinstance(value, int) or \
            value < minimum or value > maximum:
        raise ControlError("invalid_%s" % name, "%s is outside its bound" % name)
    return value


def _manual_text(value, name):
    if not isinstance(value, str) or not 1 <= len(value) <= 64 or \
            any(ord(character) < 33 or ord(character) > 126
                for character in value):
        raise ControlError("invalid_%s" % name,
                           "%s must be 1..64 visible ASCII characters" % name)
    return value


def _serialize_control_api(method):
    """Serialize local/native control transactions, never policy callbacks."""
    def invoke(self, *args, **kwargs):
        self._api_guard.acquire()
        try:
            return method(self, *args, **kwargs)
        finally:
            self._api_guard.release()
    return invoke


def _put_u32(output, value):
    value = _integer(value, "rule_id", 1, 0xffffffff)
    output.extend((value & 0xff, (value >> 8) & 0xff,
                   (value >> 16) & 0xff, (value >> 24) & 0xff))


def _byte_array(length):
    return bytearray(length)


def _compile_match(value, length):
    masks = _byte_array(length)
    values = _byte_array(length)
    for raw_offset, pair in value.items():
        offset = _integer(raw_offset, "match_offset", 0, length - 1)
        if not isinstance(pair, (tuple, list)) or len(pair) != 2:
            raise ControlError("invalid_match", "match entries are (mask, value) pairs")
        mask = _integer(pair[0], "match_mask", 0, 255)
        byte_value = _integer(pair[1], "match_value", 0, 255)
        if byte_value & (0xff ^ mask):
            raise ControlError("invalid_match", "match value sets bits outside its mask")
        masks[offset] = mask
        values[offset] = byte_value
    return masks, values


def _compile_patches(value, descriptor, occupied=None):
    length = descriptor["length"]
    masks = _byte_array(length)
    values = _byte_array(length)
    occupied = occupied or {}
    for raw_offset, pair in value.items():
        offset = _integer(raw_offset, "patch_offset", 0, length - 1)
        if not isinstance(pair, (tuple, list)) or len(pair) != 2:
            raise ControlError("invalid_patch", "patch entries are (mask, value) pairs")
        mask = _integer(pair[0], "patch_mask", 1, 255)
        byte_value = _integer(pair[1], "patch_value", 0, 255)
        allowed = descriptor["editable_mask"][offset]
        if mask & (0xff ^ allowed) or byte_value & (0xff ^ mask):
            raise ControlError("invalid_patch", "patch edits a protected or invalid bit")
        if occupied.get(offset, 0) & mask:
            raise ControlError("override_conflict", "field overrides overlap at byte %d" % offset)
        occupied[offset] = occupied.get(offset, 0) | mask
        masks[offset] = mask
        values[offset] = byte_value
    return masks, values


def _descriptor_equal(left, right):
    keys = ("direction", "length", "header", "checksum_start",
            "checksum_end", "checksum_offset", "checksum_mask", "hold_us",
            "editable_mask")
    return all(left.get(key) == right.get(key) for key in keys)


def _compile_rule(spec, registry, selected_descriptors):
    if not isinstance(spec, dict):
        raise ControlError("invalid_rule", "each rule must be a dictionary")
    direction = spec.get("direction")
    if direction not in DIRECTIONS:
        raise ControlError("invalid_direction", "rule direction is invalid")
    frame_source = spec.get("descriptor", spec.get("frame"))
    if frame_source is None:
        frame_source = selected_descriptors.get(direction)
    if frame_source is None:
        raise ControlError("descriptor_required",
                           "each rule needs an explicit frame descriptor")
    try:
        descriptor = registry.frame_descriptor(frame_source)
    except ValueError as exc:
        raise ControlError("invalid_descriptor", str(exc))
    if descriptor["direction"] != direction:
        raise ControlError("descriptor_direction",
                           "frame descriptor belongs to a different direction")
    current = selected_descriptors.get(direction)
    if current is not None and not _descriptor_equal(current, descriptor):
        raise ControlError("descriptor_conflict",
                           "a plan has one fixed descriptor per direction")
    selected_descriptors[direction] = descriptor
    rule_id = _integer(spec.get("id"), "rule_id", 1, 0xffffffff)
    action = spec.get("action")
    if action not in ACTION_CODES:
        raise ControlError("invalid_action", "rule action is invalid")
    maximum = _integer(spec.get("max_applications", 0),
                       "max_applications", 0, 255)
    match = spec.get("match", {})
    if not isinstance(match, dict):
        raise ControlError("invalid_match", "match must map offsets to (mask, value)")
    match_masks, match_values = _compile_match(match, descriptor["length"])
    edit_masks = _byte_array(descriptor["length"])
    edit_values = _byte_array(descriptor["length"])
    replacement = None
    if action == "patch":
        patch = spec.get("patch", {})
        if not isinstance(patch, dict):
            raise ControlError("invalid_patch", "patch must map offsets to (mask, value)")
        edit_masks, edit_values = _compile_patches(patch, descriptor)
    elif action == "replace":
        replacement = spec.get("replacement")
        if not isinstance(replacement, (bytes, bytearray)) or \
                not registry.validate_frame(descriptor, replacement):
            raise ControlError("invalid_replacement", "replacement must be a valid same-format frame")
        replacement = bytes(replacement)
    elif "patch" in spec or "replacement" in spec:
        raise ControlError("invalid_rule", "pass and drop rules cannot carry byte edits")
    return {"id": rule_id, "direction": direction, "action": action,
            "max_applications": maximum, "descriptor": descriptor,
            "match_mask": bytes(match_masks), "match_value": bytes(match_values),
            "edit_mask": bytes(edit_masks), "edit_value": bytes(edit_values),
            "replacement": replacement}


def _compile_plan(rules, signals, descriptors=None, registry=None):
    if not isinstance(rules, (list, tuple)):
        raise ControlError("invalid_rules", "rules must be a list or tuple")
    if not isinstance(signals, dict):
        raise ControlError("invalid_signals", "signals must be a dictionary")
    if registry is None:
        registry = lcc_protocol.DEFAULT_REGISTRY
    if descriptors is None:
        descriptors = {}
    if not isinstance(descriptors, dict):
        raise ControlError("invalid_descriptors",
                           "descriptors must map directions to frame names or data")
    selected_descriptors = {}
    for direction, frame_source in descriptors.items():
        if direction not in DIRECTIONS:
            raise ControlError("invalid_direction", "descriptor direction is invalid")
        try:
            descriptor = registry.frame_descriptor(frame_source)
        except ValueError as exc:
            raise ControlError("invalid_descriptor", str(exc))
        if descriptor["direction"] != direction:
            raise ControlError("descriptor_direction",
                               "frame descriptor belongs to a different direction")
        selected_descriptors[direction] = descriptor
    compiled = [_compile_rule(item, registry, selected_descriptors)
                for item in rules]
    if len(compiled) > MAX_RULES_PER_DIRECTION * len(DIRECTIONS):
        raise ControlError("rule_limit", "plan exceeds the total rule capacity")
    by_direction = {direction: [] for direction in DIRECTIONS}
    for rule in compiled:
        by_direction[rule["direction"]].append(rule)

    signal_masks = {direction: {} for direction in DIRECTIONS}
    signal_values = {direction: {} for direction in DIRECTIONS}
    for name, value in signals.items():
        try:
            descriptor = registry.signal_descriptor(name)
            offset, mask, encoded = registry.encode_signal(name, value)
        except ValueError as exc:
            raise ControlError("invalid_signal", str(exc))
        direction = descriptor["direction"]
        frame = descriptor["frame_descriptor"]
        current = selected_descriptors.get(direction)
        if current is not None and not _descriptor_equal(current, frame):
            raise ControlError("descriptor_conflict",
                               "signal uses a different direction descriptor")
        selected_descriptors[direction] = frame
        if signal_masks[direction].get(offset, 0) & mask:
            raise ControlError("override_conflict", "named field overrides overlap")
        signal_masks[direction][offset] = signal_masks[direction].get(offset, 0) | mask
        signal_values[direction][offset] = (
            signal_values[direction].get(offset, 0) & (0xff ^ mask)) | encoded

    for direction in DIRECTIONS:
        if signal_masks[direction]:
            descriptor = selected_descriptors[direction]
            length = descriptor["length"]
            masks = _byte_array(length)
            values = _byte_array(length)
            for offset, mask in signal_masks[direction].items():
                masks[offset] = mask
                values[offset] = signal_values[direction][offset]
            fallback_id = _SIGNAL_RULE_IDS[direction]
            for rule in by_direction[direction]:
                if rule["id"] == fallback_id:
                    raise ControlError("rule_id_conflict",
                                       "explicit rule uses the named-signal rule ID")
                if rule["action"] != "patch":
                    raise ControlError("override_conflict",
                                       "named signals cannot overlap replace, drop, or pass rules")
                merged_masks = bytearray(rule["edit_mask"])
                merged_values = bytearray(rule["edit_value"])
                for offset, mask in signal_masks[direction].items():
                    if rule["edit_mask"][offset] & mask or \
                            rule["match_mask"][offset] & mask:
                        raise ControlError("override_conflict",
                            "named field overlaps explicit rule %d" % rule["id"])
                    merged_masks[offset] |= mask
                    merged_values[offset] = (
                        (merged_values[offset] & (0xff ^ mask)) |
                        (signal_values[direction][offset] & mask))
                rule["edit_mask"] = bytes(merged_masks)
                rule["edit_value"] = bytes(merged_values)
            by_direction[direction].append({
                "id": fallback_id, "direction": direction,
                "action": "patch", "max_applications": 0,
                "descriptor": descriptor, "match_mask": bytes(length),
                "match_value": bytes(length), "edit_mask": bytes(masks),
                "edit_value": bytes(values), "replacement": None})
        if len(by_direction[direction]) > MAX_RULES_PER_DIRECTION:
            raise ControlError("rule_limit", "%s exceeds eight rules" % direction)

    output = bytearray(b"CCP1")
    for direction in DIRECTIONS:
        direction_rules = by_direction[direction]
        descriptor = selected_descriptors.get(direction)
        if descriptor is None:
            if direction_rules:
                raise ControlError("descriptor_required",
                                   "%s rules require a descriptor" % direction)
            output.append(0)
            continue
        output.append(1)
        output.extend((descriptor["length"], descriptor["header"],
                       descriptor["checksum_start"], descriptor["checksum_end"],
                       descriptor["checksum_offset"], descriptor["checksum_mask"]))
        hold = descriptor["hold_us"]
        output.extend((hold & 0xff, (hold >> 8) & 0xff,
                       (hold >> 16) & 0xff, (hold >> 24) & 0xff))
        output.extend(bytes(descriptor["editable_mask"]))
        output.append(len(direction_rules))
        for rule in direction_rules:
            _put_u32(output, rule["id"])
            output.extend((ACTION_CODES[rule["action"]],
                           rule["max_applications"]))
            output.extend(rule["match_mask"])
            output.extend(rule["match_value"])
            if rule["action"] == "patch":
                output.extend(rule["edit_mask"])
                output.extend(rule["edit_value"])
            elif rule["action"] == "replace":
                output.extend(rule["replacement"])
    if len(output) > 4608:
        raise ControlError("plan_limit", "encoded plan exceeds native byte bound")
    return bytes(output), by_direction, selected_descriptors


def _append_u32(output, value, name):
    value = _integer(value, name, 0, 0xffffffff)
    output.extend((value & 0xff, (value >> 8) & 0xff,
                   (value >> 16) & 0xff, (value >> 24) & 0xff))


def _append_service_descriptor(output, descriptor):
    output.extend((descriptor["length"], descriptor["header"],
                   descriptor["checksum_start"], descriptor["checksum_end"],
                   descriptor["checksum_offset"], descriptor["checksum_mask"]))
    _append_u32(output, descriptor["hold_us"], "hold_us")
    output.extend(bytes(descriptor["editable_mask"]))


def _service_prefix(operation, owner_id):
    output = bytearray(b"CSG1")
    output.append(_integer(operation, "service_operation", 1, 5))
    _append_u32(output, owner_id, "owner_id")
    return output


def _compile_service_claim_request(owner_id, signals, lease_ms, registry):
    if not isinstance(signals, (list, tuple)) or not signals:
        raise ControlError("invalid_signals", "claim signals must be a nonempty list")
    lease_ms = _integer(lease_ms, "lease_ms", MIN_LEASE_MS, MAX_LEASE_MS)
    groups = {direction: None for direction in DIRECTIONS}
    names = []
    for name in signals:
        if not isinstance(name, str) or not name:
            raise ControlError("invalid_signal", "claim signal names must be strings")
        try:
            descriptor = registry.signal_descriptor(name)
        except ValueError as exc:
            raise ControlError("invalid_signal", str(exc))
        direction = descriptor["direction"]
        frame = descriptor["frame_descriptor"]
        group = groups[direction]
        if group is None:
            group = {"descriptor": frame,
                     "masks": bytearray(frame["length"]), "signals": []}
            groups[direction] = group
        elif not _descriptor_equal(group["descriptor"], frame):
            raise ControlError("descriptor_conflict",
                               "one direction has one frame descriptor")
        offset = descriptor["offset"]
        mask = descriptor["mask"]
        group["masks"][offset] |= mask
        if name not in group["signals"]:
            group["signals"].append(name)
        if name not in names:
            names.append(name)

    output = _service_prefix(1, owner_id)
    _append_u32(output, lease_ms, "lease_ms")
    for direction in DIRECTIONS:
        group = groups[direction]
        output.append(1 if group is not None else 0)
        if group is not None:
            _append_service_descriptor(output, group["descriptor"])
            output.extend(group["masks"])
    if len(output) > 1024:
        raise ControlError("service_request_limit",
                           "encoded claim exceeds native byte bound")
    return bytes(output), groups, tuple(names)


def _compile_service_program_request(owner_id, direction, signal_names,
                                     descriptors, steps, after_frames=0,
                                     repeat=False, hold=False, registry=None,
                                     auto_stop_context=None):
    if registry is None:
        registry = lcc_protocol.DEFAULT_REGISTRY
    if direction not in DIRECTIONS:
        raise ControlError("invalid_direction", "program direction is invalid")
    selected = []
    descriptor = None
    for name in signal_names:
        entry = descriptors.get(name)
        if entry is None or entry["direction"] != direction:
            continue
        current = entry["frame_descriptor"]
        if descriptor is None:
            descriptor = current
        elif not _descriptor_equal(descriptor, current):
            raise ControlError("descriptor_conflict",
                               "program fields have different descriptors")
        selected.append(name)
    if not selected or descriptor is None:
        raise ControlError("no_claimed_signals",
                           "program direction has no claimed signals")
    if not isinstance(steps, (list, tuple)) or not 1 <= len(steps) <= 8:
        raise ControlError("invalid_steps", "program needs one to eight steps")
    after_frames = _integer(after_frames, "after_frames", 0, 0xffffffff)
    if type(repeat) is not bool or type(hold) is not bool:
        raise ControlError("invalid_program_flags", "repeat and hold must be booleans")
    if hold and (repeat or len(steps) != 1):
        raise ControlError("invalid_program_flags",
                           "hold requires one nonrepeating step")

    compiled_steps = []
    expected = set(selected)
    for step in steps:
        if not isinstance(step, dict) or not isinstance(step.get("values"), dict):
            raise ControlError("invalid_step", "each step needs a values mapping")
        if set(step["values"].keys()) != expected:
            raise ControlError("incomplete_step",
                               "each step must set every claimed signal in its direction")
        duration = _integer(step.get("duration_frames"),
                            "duration_frames", 1, 0xffffffff)
        values = bytearray(descriptor["length"])
        seen = bytearray(descriptor["length"])
        for name in selected:
            try:
                field_offset, mask, encoded = registry.encode_signal(
                    name, step["values"][name])
            except ValueError as exc:
                raise ControlError("invalid_signal", str(exc))
            overlap = seen[field_offset] & mask
            if (values[field_offset] & overlap) != (encoded & overlap):
                raise ControlError("signal_value_conflict",
                    "overlapping aliases in one claim encode different values")
            values[field_offset] = (values[field_offset] & (0xff ^ mask)) | encoded
            seen[field_offset] |= mask
        compiled_steps.append((duration, bytes(values)))

    auto_stop = None
    if auto_stop_context is not None:
        if direction != "gicar_to_lcc" or selected != ["brew_button"] or \
                len(steps) != 1 or repeat or hold or \
                compiled_steps[0][0] != 1 or \
                steps[0]["values"].get("brew_button") is not True:
            raise ControlError("invalid_auto_stop_program",
                "auto-stop context requires one brew-button pulse frame")
        if not isinstance(auto_stop_context, dict):
            raise ControlError("invalid_auto_stop_context",
                               "auto-stop context must be a mapping")
        shot_id = auto_stop_context.get("shot_id")
        if not isinstance(shot_id, str):
            raise ControlError("invalid_auto_stop_context",
                               "auto-stop shot identity must be text")
        try:
            shot_id_bytes = shot_id.encode("ascii")
        except Exception:
            raise ControlError("invalid_auto_stop_context",
                               "auto-stop shot identity must be ASCII")
        if not 1 <= len(shot_id_bytes) <= 32:
            raise ControlError("invalid_auto_stop_context",
                               "auto-stop shot identity is out of range")
        run_generation = _integer(auto_stop_context.get("run_generation"),
            "auto-stop run generation", 1, 0xffffffff)
        lifecycle_epoch = _integer(auto_stop_context.get("lifecycle_epoch"),
            "auto-stop lifecycle epoch", 1, 0xffffffff)
        auto_stop = (shot_id_bytes, run_generation, lifecycle_epoch)

    output = _service_prefix(2, owner_id)
    output.append(_DIRECTION_INDEX[direction])
    _append_u32(output, after_frames, "after_frames")
    output.append((1 if repeat else 0) | (2 if hold else 0) |
                  (4 if auto_stop is not None else 0))
    output.append(len(compiled_steps))
    _append_service_descriptor(output, descriptor)
    for duration, values in compiled_steps:
        _append_u32(output, duration, "duration_frames")
        output.extend(values)
    if auto_stop is not None:
        shot_id_bytes, run_generation, lifecycle_epoch = auto_stop
        _append_u32(output, run_generation, "auto-stop run generation")
        _append_u32(output, lifecycle_epoch, "auto-stop lifecycle epoch")
        output.append(len(shot_id_bytes))
        output.extend(shot_id_bytes)
    if len(output) > 1024:
        raise ControlError("service_request_limit",
                           "encoded program exceeds native byte bound")
    return bytes(output)


def _compile_simple_service_request(operation, owner_id, lease_ms=None):
    output = _service_prefix(operation, owner_id)
    if operation == 4:
        lease_ms = _integer(lease_ms, "lease_ms", MIN_LEASE_MS, MAX_LEASE_MS)
        _append_u32(output, lease_ms, "lease_ms")
    elif lease_ms is not None:
        raise ControlError("invalid_service_request",
                           "only renewal carries a lease duration")
    return bytes(output)
