const pumpNames = {FLOW: "water_flow", PRESSURE: "pressure", POWER: "drive", DUTY: "drive"};
const limits = {off: 0, drive: 100, water_flow: Infinity, pressure: 12};
const availableCurves = {INSTANT: "hold", LINEAR: "linear", EASE_OUT: "ease_out",
  EASE_IN_OUT: "ease_in_out"};

function quantity(value) {
  if (typeof value === "number" || typeof value === "string" && value.trim()) {
    const number = Number(value);
    if (Number.isFinite(number)) return number;
  }
  return null;
}

function rule(axis, op, value, action = "advance") {
  return {axis, op, value, action};
}

function nameOf(value, fallback) {
  return typeof value === "string" && value.trim() ? value.trim().replace(/[\x00-\x1f\x7f]/g, " ").slice(0, 64)
    : fallback;
}

function adapt(profile, message, stage) {
  profile.adaptations.push({message, accepted: false,
    ...(stage === undefined ? {} : {stage})});
}

function draft(profile, message) {
  profile.draft_reasons.push(message);
}

function stageContext(profile, source, index) {
  const stage = {name: nameOf(source.name, "Stage " + (index + 1)), exits: []};
  return {stage, index, profile,
    unsupported(message) { draft(profile, "Stage " + (index + 1) + " · " + stage.name + " · " + message); },
    adaptation(message) { adapt(profile, message, index); }};
}

function objective(context, target, end) {
  if (!(target in limits) || end === null ||
      typeof end === "number" && (end < 0 || end > limits[target])) {
    context.unsupported("Unsupported pump objective or setpoint.");
    return {target: "off", end: 0};
  }
  return {target, end};
}

function limit(context, value, band) {
  if (!(value > 0)) return;
  const target = context.stage.pump.target === "pressure" ? "water_flow" :
    context.stage.pump.target === "water_flow" ? "pressure" : null;
  if (!target || value > limits[target]) {
    context.unsupported("The pump limit cannot be expressed on Victoria.");
    return;
  }
  context.stage.limit = {target, value};
  if (band) context.adaptation(band);
}

function temperature(context, raw) {
  const value = quantity(raw);
  if (value > 0 && value <= 150) context.stage.temperature_c = value;
  else if (value !== null && value !== 0) context.unsupported("Unsupported temperature setpoint.");
}

function appendPositive(rows, axis, raw, op = "gte", action = "advance", divisor = 1) {
  const value = quantity(raw);
  if (value > 0) rows.push(rule(axis, op, value / divisor, action));
}

function ramp(context, curve, span, source, value = null, axis = "stage_time") {
  if (!curve || !(span > 0) || context.stage.pump.target === "off" ||
      typeof context.stage.pump.end !== "number" ||
      (source === "literal" && (value === null || value < 0 ||
       value > limits[context.stage.pump.target]))) {
    context.unsupported("Unsupported ramp, start value or ramp span.");
    return;
  }
  Object.assign(context.stage.pump, {curve, span, axis,
    start: source === "literal" ? {source, value} : {source}});
}

function decent(source, profile) {
  const definition = profile.definition;
  if (!/^2(?:\.\d+)*$/.test(String(source.version))) draft(profile, "Decent JSON version requires review.");
  if (quantity(source.tank_temperature) > 0) draft(profile, "Separate Decent tank preheat is unavailable.");
  if (source.beverage_type && !["espresso", "manual"].includes(source.beverage_type)) {
    draft(profile, "This Decent beverage or utility mode needs its original water path.");
  }
  definition.stages = source.steps.map((step, index) => {
    const context = stageContext(profile, step, index);
    const {stage} = context;
    const target = step.pump === "flow" ? "water_flow" : step.pump === "pressure" ? "pressure" : null;
    const end = quantity(step[target === "water_flow" ? "flow" : "pressure"]);
    stage.pump = objective(context, target === "water_flow" && end === 0 ? "off" : target, end);
    temperature(context, step.temperature);
    if (["coffee", "water"].includes(step.sensor)) {
      context.adaptation("Use Victoria’s brew temperature reference for the Decent " + step.sensor + " sensor.");
    } else {
      context.unsupported("Unknown Decent temperature sensor.");
    }
    if (step.transition === "smooth") ramp(context, "linear", quantity(step.seconds), "actual");
    else if (step.transition !== "fast") context.unsupported("Unknown Decent transition.");
    appendPositive(stage.exits, "stage_time", step.seconds);
    appendPositive(stage.exits, "stage_water", step.volume);
    appendPositive(stage.exits, "cup_weight", step.weight);
    if (quantity(step.volume) > 0) context.adaptation("Count this frame’s water using Victoria’s calibrated inlet estimate.");
    if (step.exit) {
      const axis = {pressure: "pressure", flow: "water_flow"}[step.exit.type];
      const op = {over: "gt", under: "lt"}[step.exit.condition];
      const value = quantity(step.exit.value);
      if (axis && op && value !== null && value >= 0) {
        stage.exits.push(rule(axis, op, value));
        if (axis === "water_flow") context.adaptation("Compare Victoria’s calibrated inlet flow estimate.");
      } else context.unsupported("Unknown Decent comparison.");
    }
    if (step.limiter && quantity(step.limiter.value) > 0) {
      const band = quantity(step.limiter.range);
      limit(context, quantity(step.limiter.value), band > 0 ?
        "Replace the Decent limiter band (" + band + ") with a fixed Victoria ceiling." : "");
    }
    return stage;
  });
  appendPositive(definition.finish, "cup_weight", source.target_weight, "gte", "finish");
  const volume = quantity(source.target_volume);
  if (volume > 0) {
    const after = quantity(source.target_volume_count_start);
    if (!Number.isInteger(after) || after < 0 || after + 1 >= definition.stages.length) {
      draft(profile, "Decent pour volume refers to an unavailable zero-based frame boundary.");
    } else {
      definition.finish.push({...rule("water_from_stage", "gte", volume, "finish"), from_stage: after + 1});
      adapt(profile, "Estimate the " + volume + " mL pour from stage " + (after + 2) +
        ", following Decent frame " + after + " (zero-based).");
    }
  }
  return {target_output_g: quantity(source.target_weight) || null,
    target_temperature_c: definition.stages[0]?.temperature_c ?? null};
}

function gaggiuino(source, profile) {
  const definition = profile.definition;
  definition.stages = source.phases.filter(phase => phase.skip !== true).map((phase, index) => {
    const context = stageContext(profile, phase, index);
    const {stage} = context;
    const end = quantity(phase.target?.end);
    const curve = availableCurves[phase.target?.curve];
    const target = pumpNames[phase.type];
    if (!phase.name) {
      stage.name = end === 0 && curve === "hold" ? "Pump-off bloom" :
        index === 0 && target === "water_flow" ? "Fill" :
        curve && curve !== "hold" ? "Ramp" :
        target === "water_flow" ? "Extraction" : "Stage " + (index + 1);
    }
    stage.pump = objective(context, end === 0 && curve === "hold" && target ? "off" : target, end);
    if (curve !== "hold") ramp(context, curve, quantity(phase.target?.time) / 1000,
      "literal", quantity(phase.target?.start));
    if (phase.skip !== undefined && typeof phase.skip !== "boolean") context.unsupported("Unknown skip setting.");
    if (phase.valve !== undefined || phase.waterPath !== undefined || phase.sensor !== undefined) {
      context.unsupported("A separate valve path or sensor is unavailable.");
    }
    limit(context, quantity(phase.restriction));
    temperature(context, phase.waterTemperature);
    const exits = phase.stopConditions || {};
    for (const [field, axis, compare] of [
      ["pressureAbove", "pressure", "gt"], ["pressureBelow", "pressure", "lt"],
      ["flowAbove", "water_flow", "gt"], ["flowBelow", "water_flow", "lt"],
      ["weight", "cup_weight", "gte"], ["waterPumpedInPhase", "stage_water", "gte"],
    ]) appendPositive(stage.exits, axis, exits[field], compare);
    appendPositive(stage.exits, "stage_time", exits.time, "gte", "advance", 1000);
    if (quantity(exits.waterPumpedInPhase) > 0) {
      context.adaptation("Estimate water delivered in this stage using Victoria’s calibrated inlet model.");
    }
    if (quantity(exits.flowAbove) > 0 || quantity(exits.flowBelow) > 0) {
      context.adaptation("Compare Victoria’s calibrated inlet flow estimate.");
    }
    const known = ["time", "pressureAbove", "pressureBelow", "flowAbove", "flowBelow",
      "weight", "waterPumpedInPhase"];
    if (Object.keys(exits).some(field => !known.includes(field))) context.unsupported("Unknown stage stop condition.");
    return stage;
  });
  const stops = source.globalStopConditions || {};
  appendPositive(definition.finish, "cup_weight", stops.weight, "gte", "finish");
  appendPositive(definition.finish, "shot_water", stops.waterPumped, "gte", "finish");
  appendPositive(definition.finish, "shot_time", stops.time, "gte", "finish", 1000);
  if (quantity(stops.waterPumped) > 0) adapt(profile, "Estimate whole-shot water delivery using Victoria’s calibrated inlet model.");
  if (Object.keys(stops).some(key => !["waterPumped", "weight", "time"].includes(key))) {
    draft(profile, "Unknown Gaggiuino whole-shot stop condition.");
  }
  return {coffee_weight_g: quantity(source.recipe?.coffeeIn) || null,
    target_output_g: quantity(source.recipe?.coffeeOut) || quantity(stops.weight) || null,
    target_temperature_c: quantity(source.waterTemperature) || null};
}

function gaggimate(source, profile) {
  const definition = profile.definition;
  const dose = quantity(source.dose);
  if (source.utility === true) draft(profile, "GaggiMate utility water paths are unavailable.");
  if (!["standard", "pro"].includes(source.type)) draft(profile, "Unknown GaggiMate profile type.");
  for (const [index, phase] of source.phases.entries()) {
    const context = stageContext(profile, phase, index);
    const {stage} = context;
    const control = phase.pump;
    const transition = phase.transition || {type: "instant"};
    if (phase.valve !== 1 || !["preinfusion", "brew"].includes(phase.phase)) {
      context.unsupported("This GaggiMate phase requires a separate water path.");
    }
    if (typeof control === "number") {
      stage.pump = objective(context, control === 0 ? "off" : "drive", control);
    } else {
      const target = {flow: "water_flow", pressure: "pressure"}[control?.target];
      const end = quantity(control?.[control?.target]);
      stage.pump = objective(context, target, end === -1 ? {source: "actual"} : end);
      if (target === "water_flow" && end === -1) context.adaptation("Hold the calibrated inlet flow captured at phase entry.");
      const limiter = quantity(control?.[target === "water_flow" ? "pressure" : "flow"]);
      if (limiter === -1) context.unsupported("An entry-captured secondary limit is unavailable.");
      else limit(context, limiter, "Use Victoria’s fixed ceiling for the GaggiMate soft limit.");
      if (transition.type !== "instant") {
        const curve = {linear: "linear", "ease-out": "ease_out", "ease-in-out": "ease_in_out"}[transition.type];
        const previous = definition.stages[definition.stages.length - 1]?.pump.target;
        const start = transition.adaptive === true ? "actual" : "previous_command";
        if (start === "previous_command" && previous !== target) {
          context.unsupported("The requested previous setpoint is from a different pump objective.");
        } else if (transition.target && !["time", "pumped"].includes(transition.target)) {
          context.unsupported("This ramp uses an unavailable progress axis.");
        } else {
          const progress = transition.target === "pumped" ? "stage_water" : "stage_time";
          const span = quantity(transition.duration) || (progress === "stage_time" ? quantity(phase.duration) : 0);
          ramp(context, curve, span, start, null, progress);
          if (curve === "ease_in_out") context.adaptation("Use Victoria’s cubic ease-in-out in place of the GaggiMate quadratic curve.");
          if (progress === "stage_water") context.adaptation("Use Victoria’s calibrated stage-water estimate for ramp progress.");
        }
      }
    }
    temperature(context, phase.temperature);
    let hasWeight = false;
    for (const item of phase.targets || []) {
      const axis = {volumetric: "cup_weight", ratio: "cup_weight", pumped: "stage_water",
        pressure: "pressure", flow: "water_flow"}[item.type];
      const op = item.operator || "gte";
      let value = quantity(item.value);
      if (item.type === "ratio") value = dose > 0 && value !== null ? dose * value : null;
      if (!axis || !["gte", "lte"].includes(op) || value === null || value < 0) {
        context.unsupported("Unsupported GaggiMate phase comparison.");
        continue;
      }
      if (axis === "cup_weight" && value === 0) continue;
      stage.exits.push(rule(axis, op, value));
      if (axis === "cup_weight") {
        hasWeight = true;
        context.adaptation("Use measured cup weight for the " + value +
          " g phase exit. GaggiMate uses a phase-level prediction or cup estimate.");
      }
      if (axis === "stage_water" || axis === "water_flow") context.adaptation("Use Victoria’s calibrated inlet estimate.");
    }
    if (!(source.type === "standard" && hasWeight)) appendPositive(stage.exits, "stage_time", phase.duration);
    definition.stages.push(stage);
  }
  const finalWeight = definition.stages[definition.stages.length - 1]?.exits
    .find(item => item.axis === "cup_weight");
  return {coffee_weight_g: dose || null, target_output_g: finalWeight?.value ?? null,
    target_temperature_c: quantity(source.temperature) || null};
}

export function importRecipe(original, filename = "") {
  if (typeof original !== "string" || !original.trim()) throw new Error("Choose or paste a recipe profile.");
  let source;
  const profile = {origin: "", original, notes: "", adaptations: [], draft_reasons: [],
    definition: {version: 1, stages: [], finish: []}};
  try { source = JSON.parse(original.replace(/^\uFEFF/, "")); } catch (_error) {
    if (/^\s*(?:set\s+)?(?:profile_title|profile_type|settings_profile_type|espresso_profile|advanced_shot)\b/m.test(original)) {
      profile.origin = "Decent Tcl";
      profile.definition = null;
      draft(profile, "Legacy Decent Tcl requires manual stage review.");
      const title = original.match(/^\s*(?:set\s+)?profile_title\s+(?:\{([^}\r\n]*)\}|"([^"\r\n]*)"|([^\r\n]*))/m);
      return {name: nameOf(title?.slice(1).find(value => value !== undefined) ||
        filename.replace(/\.tcl$/i, ""), "Decent Tcl profile"), profile};
    }
    throw new Error("Profile text is malformed JSON or unrecognized Tcl.");
  }
  if (!source || typeof source !== "object" || Array.isArray(source)) throw new Error("Unrecognized profile structure.");
  const stages = source.steps || source.phases;
  if (Array.isArray(stages) && stages.some(stage => !stage || typeof stage !== "object" || Array.isArray(stage))) {
    throw new Error("The profile contains a malformed stage.");
  }
  let metadata, name;
  if (Array.isArray(source.steps) && typeof source.title === "string" && source.version !== undefined) {
    profile.origin = "Decent v2";
    name = source.title;
    profile.notes = typeof source.notes === "string" ? source.notes : "";
    metadata = decent(source, profile);
  } else if (Array.isArray(source.phases) && typeof source.label === "string") {
    profile.origin = "GaggiMate";
    name = source.label;
    profile.notes = typeof source.description === "string" ? source.description : "";
    metadata = gaggimate(source, profile);
  } else if (Array.isArray(source.phases) && typeof source.name === "string" &&
      (source.globalStopConditions || source.phases.some(phase => phase?.stopConditions))) {
    profile.origin = "Gaggiuino";
    name = source.name;
    metadata = gaggiuino(source, profile);
  } else throw new Error("Unrecognized profile structure.");
  if (!profile.definition.stages.length || profile.definition.stages.length > 16) {
    draft(profile, "The controller accepts from one to sixteen active stages.");
  }
  for (const [index, stage] of profile.definition.stages.entries()) {
    if (stage.exits.length > 6) draft(profile, "Stage " + (index + 1) + " has more than six alternative exits.");
  }
  return {name: nameOf(name, "Imported recipe"), ...metadata, profile};
}
