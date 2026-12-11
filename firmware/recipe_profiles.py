"""Version 1 recipe definitions compiled for the native profile program."""
import math
import struct

DEFINITION_VERSION = 1
PROGRAM_VERSION = 2
MAX_STAGES = 16
MAX_EXITS = 6
MAX_PROFILE_BYTES = 24000
PROGRAM_V1_SIZE = 2756

PUMP = ("off", "drive", "water_flow", "pressure", "time")
START = ("literal", "actual", "previous_command")
CURVE = ("hold", "linear", "ease_out", "ease_in_out")
AXIS = (None, "stage_time", "shot_time", "stage_water", "shot_water",
        "water_from_stage", "pressure", "water_flow", "cup_weight", "cup_flow")
COMPARATOR = ("gte", "lte", "gt", "lt")
ACTION = (None, "advance", "finish", "abort")
LIMITS = (0, 100, None, 12, None)


def _object(value, required, optional=()):
    if not isinstance(value, dict) or any(key not in value for key in required) or \
            any(key not in required and key not in optional for key in value):
        raise ValueError("Unexpected recipe profile fields")
    return value


def _number(value, minimum=0, maximum=None):
    if type(value) not in (int, float) or not math.isfinite(value) or \
            value < minimum or (maximum is not None and value > maximum):
        raise ValueError("Invalid recipe profile quantity")
    return value


def _text(value, limit, empty=False):
    if not isinstance(value, str) or len(value.encode("utf-8")) > limit or \
            (not empty and not value):
        raise ValueError("Invalid recipe profile text")
    return value


def _choice(value, options):
    if value is None or value not in options:
        raise ValueError("Unsupported recipe profile operation")
    return options.index(value)


def _pack_exits(rules, stage_count, whole_shot=False):
    if not isinstance(rules, list) or len(rules) > MAX_EXITS:
        raise ValueError("A recipe stage supports up to six alternative exits")
    packed = bytearray()
    yield_target = None
    for rule in rules:
        _object(rule, ("axis", "op", "value", "action"), ("from_stage",))
        axis = _choice(rule["axis"], AXIS)
        comparator = _choice(rule["op"], COMPARATOR)
        action = _choice(rule["action"], ACTION)
        value = _number(rule["value"])
        from_stage = 0
        if rule["axis"] == "water_from_stage":
            from_stage = rule.get("from_stage")
            if type(from_stage) is not int or not 0 <= from_stage < stage_count:
                raise ValueError("Invalid water-count start stage")
        elif "from_stage" in rule:
            raise ValueError("An exit contains an unused start stage")
        if whole_shot:
            if rule["action"] == "advance" or rule["axis"] in ("stage_time", "stage_water"):
                raise ValueError("Invalid whole-shot exit")
            if rule["axis"] == "cup_weight":
                if yield_target is not None or rule["op"] != "gte" or \
                        rule["action"] != "finish" or value <= 0:
                    raise ValueError("Whole-shot yield needs one positive predictive finish")
                yield_target = value
        packed.extend(struct.pack("<IIIIf", axis, comparator, action, from_stage, value))
    packed.extend(bytes(20 * (MAX_EXITS - len(rules))))
    return packed


def compile_definition(definition):
    _object(definition, ("version", "stages", "finish"))
    if type(definition["version"]) is not int or definition["version"] != DEFINITION_VERSION:
        raise ValueError("Unsupported recipe profile version")
    stages = definition["stages"]
    if not isinstance(stages, list) or not 1 <= len(stages) <= MAX_STAGES:
        raise ValueError("A recipe needs between one and sixteen stages")
    finish = _pack_exits(definition["finish"], len(stages), True)
    program = bytearray(struct.pack("<III", PROGRAM_VERSION, len(stages), len(definition["finish"])))
    program.extend(finish)
    count_time_from = [0] * MAX_STAGES
    previous = None
    for index, stage in enumerate(stages):
        try:
            _object(stage, ("name", "pump", "exits"), ("limit", "temperature_c"))
            name = _text(stage["name"], 64)
            if any(ord(character) < 32 for character in name):
                raise ValueError("Invalid stage name")
            objective = stage["pump"]
            if isinstance(objective, dict) and objective.get("target") == "time":
                _object(objective, ("target", "output_g", "duration_s"),
                        ("count_time_from",))
                references = objective.get("count_time_from", [])
                if not isinstance(references, list) or any(
                        type(reference) is not int or not 0 <= reference < index
                        for reference in references) or len(set(references)) != len(references):
                    raise ValueError("Invalid count-time stage references")
                count_time_from[index] = sum(1 << reference for reference in references)
                target = _choice(objective["target"], PUMP)
                curve = _choice("hold", CURVE)
                source, start, axis = 0, 0, _choice("stage_time", AXIS)
                end = _number(objective["output_g"], minimum=0.000001)
                span = _number(objective["duration_s"], minimum=0.000001)
            else:
                objective = _object(objective, ("target", "end"),
                                    ("start", "curve", "axis", "span"))
                target = _choice(objective["target"], PUMP)
                curve = _choice(objective.get("curve", "hold"), CURVE)
                source, start, axis, span = 0, 0, 0, 0
                endpoint = objective["end"]
                if endpoint == {"source": "actual"} and curve == 0 and target != 0:
                    source, end = 1, 0
                else:
                    end = _number(endpoint, maximum=LIMITS[target])
                if curve:
                    start_value = _object(objective.get("start"), ("source",), ("value",))
                    source = _choice(start_value["source"], START)
                    if source == 0:
                        start = _number(start_value.get("value"), maximum=LIMITS[target])
                    elif "value" in start_value:
                        raise ValueError("An entry capture has no literal value")
                    if source == 2 and previous != target:
                        raise ValueError("Previous command requires the same objective")
                    axis = _choice(objective.get("axis"), AXIS[:5])
                    span = _number(objective.get("span"), minimum=0.000001)
                elif any(key in objective for key in ("start", "axis", "span")):
                    raise ValueError("A fixed target has no ramp")
            if target == 0 and curve:
                raise ValueError("A pump-off stage has no ramp")
            limit = stage.get("limit")
            limit_value = 0
            if limit is not None:
                _object(limit, ("target", "value"))
                other = 3 if target in (2, 4) else 2 if target == 3 else None
                if other is None or limit["target"] != PUMP[other]:
                    raise ValueError("A limit must apply to the other pump quantity")
                limit_value = _number(limit["value"], 0.000001, LIMITS[other])
            temperature = stage.get("temperature_c")
            temperature = 0 if temperature is None else _number(temperature, 1, 150)
            rules = _pack_exits(stage["exits"], index + 1)
            program.extend(struct.pack("<IIIIIIfffff", target, source, curve, axis,
                                       int(limit is not None), len(stage["exits"]),
                                       start, end, span, limit_value, temperature))
            program.extend(rules)
            previous = target
        except (TypeError, ValueError, OverflowError) as error:
            raise ValueError("Stage %d: %s" % (index + 1, error))
    program.extend(bytes(164 * (MAX_STAGES - len(stages))))
    program.extend(struct.pack("<16H", *count_time_from))
    return bytes(program)


def prepare_profile(profile):
    _object(profile, ("definition",), ("origin", "original", "notes",
                                      "adaptations", "draft_reasons"))
    _text(profile.get("origin", "manual"), 64)
    _text(profile.get("original", ""), MAX_PROFILE_BYTES, empty=True)
    _text(profile.get("notes", ""), MAX_PROFILE_BYTES, empty=True)
    adaptations = profile.get("adaptations", [])
    reasons = profile.get("draft_reasons", [])
    if not isinstance(adaptations, list) or not isinstance(reasons, list):
        raise ValueError("Invalid recipe adaptation list")
    for adaptation in adaptations:
        _object(adaptation, ("message", "accepted"), ("stage",))
        _text(adaptation["message"], 1000)
        if type(adaptation["accepted"]) is not bool:
            raise ValueError("An adaptation needs an explicit acceptance state")
        if "stage" in adaptation and (type(adaptation["stage"]) is not int or
                                       adaptation["stage"] < 0):
            raise ValueError("Invalid adaptation stage")
    for reason in reasons:
        _text(reason, 1000)
    definition = profile["definition"]
    draft = definition is None or bool(reasons) or any(not item["accepted"] for item in adaptations)
    if draft:
        return 2, b""
    return 1, compile_definition(definition)


_PUMP_UNITS = {"drive": "%", "water_flow": "mL/s", "pressure": "bar"}
_AXIS_DISPLAY = {
    "stage_time": ("Stage time", "s"), "shot_time": ("Shot time", "s"),
    "stage_water": ("Stage water", "mL"), "shot_water": ("Shot water", "mL"),
    "water_from_stage": ("Water since", "mL"), "pressure": ("Pressure", "bar"),
    "water_flow": ("Inlet flow", "mL/s"), "cup_weight": ("Cup", "g"),
    "cup_flow": ("Cup flow", "g/s"),
}
_EXIT_SYMBOL = {"gte": ">=", "lte": "<=", "gt": ">", "lt": "<"}
_EXIT_ACTION = {"advance": "Advance", "finish": "Finish", "abort": "Abort"}
_CURVE_DISPLAY = {"linear": "Linear", "ease_out": "Ease-out", "ease_in_out": "Ease-in-out"}


def _lcd_text(value):
    while len(value.encode("utf-8")) > 23:
        value = value[:-1]
    return value


def _target_text(pump, value):
    if pump == "off":
        return "Pump off"
    if pump == "time":
        return "Cup %g g by %g s" % (value["output_g"], value["duration_s"])
    if isinstance(value, dict):
        return {"drive": "Hold entry drive", "water_flow": "Hold inlet at entry",
                "pressure": "Hold entry pressure"}[pump]
    unit = _PUMP_UNITS[pump]
    return "%g%s" % (value, "%" if unit == "%" else " " + unit)


def _exit_text(rule, whole_shot=False):
    axis, unit = _AXIS_DISPLAY[rule["axis"]]
    if rule["axis"] == "water_from_stage":
        axis = "Water from %d" % (rule["from_stage"] + 1)
    if whole_shot and rule["axis"] == "cup_weight":
        return "%g g predicted" % rule["value"]
    return "%s %s %g%s%s" % (
        axis, _EXIT_SYMBOL[rule["op"]], rule["value"],
        " " if unit == "bar" else "", unit)


def staged_plan_pages(definition, recipe_temperature):
    stages = definition["stages"]
    finish = definition["finish"]
    finish_rows = tuple((_EXIT_ACTION[rule["action"]], _lcd_text(_exit_text(rule, True)))
                        for rule in finish)
    stage_stop = bool(stages[-1]["exits"]) or any(
        rule["action"] != "advance" for stage in stages for rule in stage["exits"])
    stop = (("Stop", finish_rows[0][1] if len(finish_rows) == 1 else
             "See finish rules" if finish_rows else
             "See stage exits" if stage_stop else "Manual stop"),)
    overview_rows = []
    stage_pages = []
    for stage in stages:
        objective = stage["pump"]
        pump = objective["target"]
        target = _target_text(pump, objective if pump == "time" else objective["end"])
        heading = _lcd_text(stage["name"])
        overview_rows.append((heading, target))
        rows = [("Target", target)]
        if pump == "time" and objective.get("count_time_from"):
            rows.extend(("Count time", _lcd_text("%d %s" %
                (index + 1, stages[index]["name"])))
                for index in objective["count_time_from"])
        curve = objective.get("curve", "hold")
        if curve != "hold":
            start = objective["start"]
            from_value = {"actual": "Measured at entry",
                          "previous_command": "Previous target"}.get(start["source"])
            if from_value is None:
                from_value = _target_text(pump, start["value"])
            rows.extend((("Start", from_value), ("Curve", _CURVE_DISPLAY[curve]),
                (_AXIS_DISPLAY[objective["axis"]][0], "%g %s" %
                 (objective["span"], _AXIS_DISPLAY[objective["axis"]][1]))))
        limit = stage.get("limit")
        if limit:
            rows.append(("Limit", _target_text(limit["target"], limit["value"])))
        temperature = stage.get("temperature_c") or recipe_temperature
        rows.append(("Brew ref", "%g C" % temperature if temperature else "Machine setting"))
        rows.extend((_EXIT_ACTION[rule["action"]], _lcd_text(_exit_text(rule)))
                    for rule in stage["exits"])
        for offset in range(0, len(rows), 7):
            stage_pages.append((heading, tuple(rows[offset:offset + 7])))
    overview_pages = [("", tuple(overview_rows[offset:offset + 4]) + stop)
                      for offset in range(0, len(overview_rows), 4)]
    if finish_rows:
        stage_pages.append(("Shot finish", finish_rows))
    return tuple(overview_pages + stage_pages)
