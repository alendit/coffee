  const ANALYSIS_KEY = "coffee.controller.analysis.v1";
  const SCALE_CLIENT_KEY = "coffee.scale.client.v1";
  const DEFAULT_ANALYSIS = "return {records: state.records, valid_frames: state.valid_frames, shots: state.shots};";
  const LCC_PUMP_EXIT_SOURCE = "inferred_lcc_control_b_0x10_pump_exit";
  const COMMAND_ACTIONS = {
    brew_toggle: {label: "Brew button", flag: 0x08},
    steam_toggle: {label: "Steam button", flag: 0x10},
  };
  const PUMP_STRENGTH_DEBOUNCE_MS = 200;
  const GRAPH_SERIES = [
    {key: "temperature", bit: 0x01}, {key: "heat", bit: 0x02},
    {key: "pump", bit: 0x04}, {key: "flow", bit: 0x08},
    {key: "pressure", bit: 0x10},
  ];
  // Canvas plots and PNGs share these colors without reading layout on redraw.
  const chartColors = {
    ink: "#0c1d32", muted: "#50647a", grid: "#d7e1eb", target: "#576c84",
    paper: "#ffffff", highlight: "#eff6fc", stage: "#009987", outside: "#8196ab",
    pressure: "#0068d6", pump: "#752ac9", weight: "#007f70",
    flow: "#416784", temperature: "#a33660", heater: "#965307",
  };
  export const chartGrid = {stroke: chartColors.grid, width: 1};
  export const targetStyle = {stroke: chartColors.target, dash: [5, 4]};
  const BREW_SETTING_FIELDS = [
    {key: "target_temperature_c", label: "Brew reference target", unit: "°C", step: 0.1, min: 0, max: 150},
    {key: "kp", label: "Kp · normalized duty / °C", unit: "", step: 0.01, min: 0, max: 5},
    {key: "ki", label: "Ki · normalized duty / °C·s", unit: "", step: 0.01, min: 0, max: 2},
    {key: "kd", label: "Kd · normalized duty / (°C/s)", unit: "", step: 0.5, min: 0, max: 120},
    {key: "b_f", label: "B reference", unit: "°F difference", step: 1, min: 0, max: 100},
    {key: "e_c", label: "E · boiler offset", unit: "°C", step: 0.5, min: 0, max: 30},
    {key: "f01", label: "F01 reference", unit: "", step: 1, min: 0, max: 10},
    {key: "f02_s", label: "F02 reference", unit: "s", step: 1, min: 1, max: 600},
    {key: "flow_ml_s", label: "Pump-on flow estimate", unit: "ml/s · estimate", step: 0.1, min: 0.1, max: 20},
    {key: "steam_target_c", label: "Raw steam target", unit: "°C · no offset", step: 0.1, min: 0, max: 150},
    {key: "steam_kp", label: "Steam Kp · normalized duty / °C", unit: "", step: 0.01, min: 0, max: 5},
    {key: "steam_ki", label: "Steam Ki · normalized duty / °C·s", unit: "", step: 0.01, min: 0, max: 2},
    {key: "steam_kd", label: "Steam Kd · normalized duty / (°C/s)", unit: "", step: 0.5, min: 0, max: 120},
    {key: "preheat_kp", label: "Preheat Kp · normalized duty / °C", unit: "", step: 0.001, min: 0, max: 5},
    {key: "preheat_ki", label: "Preheat Ki · normalized duty / °C·s", unit: "", step: 0.000005, min: 0, max: 2},
    {key: "preheat_kd", label: "Preheat Kd · normalized duty / (°C/s)", unit: "", step: 0.5, min: 0, max: 120},
    {key: "sound_volume", label: "Volume", min: 0, max: 255, integer: true, inputId: "sound-volume"},
    {key: "sound_muted", label: "Mute sounds", min: 0, max: 1, integer: true, inputId: "sound-muted"},
    {key: "display_idle_sleep", label: "Turn off when idle", min: 0, max: 1, integer: true, inputId: "display-idle-sleep"},
    {key: "display_sleep_schedule", label: "Limit to a schedule", min: 0, max: 1, integer: true, inputId: "display-sleep-schedule"},
    {key: "display_sleep_start_minute", label: "Allow shutoff from", min: 0, max: 1439, integer: true, inputId: "display-sleep-start"},
    {key: "display_sleep_end_minute", label: "Keep awake from", min: 0, max: 1439, integer: true, inputId: "display-sleep-end"},
  ];

  function storedScaleClientId(storage) {
    try {
      const existing = storage.getItem(SCALE_CLIENT_KEY);
      if (typeof existing === "string" && /^[A-Za-z0-9_-]{1,64}$/.test(existing)) return existing;
    } catch (_) {}
    const created = "web-" + Date.now().toString(36) + "-" +
      Math.random().toString(36).slice(2, 10);
    try { storage.setItem(SCALE_CLIENT_KEY, created); } catch (_) {}
    return created;
  }

  function mergeBrewTemperatureConfig(state, config) {
    state.server = config;
    if (!state.dirty && !state.pending) {
      state.draft = {...(config.settings || {})};
      state.rawDraft = {};
      state.enabledDraft = config.enabled === true;
      state.steamEnabledDraft = config.steam_enabled === true;
      state.preheatEnabledDraft = config.preheat_enabled === true;
      state.baseRevision = config.revision;
      state.baseRuntimeId = config.runtime_id;
      state.conflict = false;
    } else if (state.dirty && !state.pending) {
      state.conflict = state.baseRevision !== config.revision ||
        state.baseRuntimeId !== config.runtime_id;
    }
    return state;
  }

  function buildBrewTemperatureRequest(config, settings, enabled, requestId,
                                       expectedRevision, runtimeId,
                                       steamEnabled, preheatEnabled) {
    expectedRevision = expectedRevision === undefined ? config && config.revision :
      expectedRevision;
    runtimeId = runtimeId === undefined ? config && config.runtime_id : runtimeId;
    if (!config || typeof runtimeId !== "string" || !runtimeId ||
        !Number.isInteger(expectedRevision) || !requestId ||
        typeof settings !== "object" || settings === null ||
        BREW_SETTING_FIELDS.some(field => !Number.isFinite(settings[field.key]))) {
      throw new Error("Current settings or a complete numeric draft is unavailable.");
    }
    const complete = {};
    for (const field of BREW_SETTING_FIELDS) complete[field.key] = settings[field.key];
    if (steamEnabled === undefined) steamEnabled = config.steam_enabled === true;
    if (preheatEnabled === undefined)
      preheatEnabled = config.preheat_enabled === true;
    return {runtime_id: runtimeId, expected_revision: expectedRevision,
      request_id: requestId, settings: complete, enabled: enabled === true,
      steam_enabled: steamEnabled === true,
      preheat_enabled: preheatEnabled === true};
  }

  function prepareBrewTemperatureRequest(state, requestId) {
    if (state.pending) return state.pending.request;
    const request = buildBrewTemperatureRequest(state.server, state.draft,
      state.enabledDraft, requestId, state.baseRevision, state.baseRuntimeId,
      state.steamEnabledDraft, state.preheatEnabledDraft);
    // Device preferences share the save job without reapplying heater enablement.
    if (state.enabledDraft === state.server.enabled &&
        state.steamEnabledDraft === state.server.steam_enabled &&
        state.preheatEnabledDraft === state.server.preheat_enabled &&
        BREW_SETTING_FIELDS.every(field => field.inputId ||
          state.draft[field.key] === state.server.settings[field.key])) {
      delete request.enabled;
      delete request.steam_enabled;
      delete request.preheat_enabled;
    }
    state.pending = {request, uncertain: false, configJobId: null};
    return request;
  }

  function bytesFromHex(value) {
    if (typeof value !== "string" || value.length % 2 || !/^[0-9a-f]+$/i.test(value)) {
      throw new Error("A current Gicar frame is unavailable.");
    }
    return Array.from(value.match(/../g), item => parseInt(item, 16));
  }

  function checksumValid(bytes) {
    if (bytes.length < 2) return false;
    return (bytes.slice(0, -1).reduce((sum, value) => sum + value, 0) & 0x7f) ===
      bytes[bytes.length - 1];
  }

  function latestGicarFrameFromCapture(text) {
    const bytes = [];
    for (const line of String(text || "").split("\n")) {
      let record;
      try { record = JSON.parse(line); } catch (_) { continue; }
      if (record.origin !== "mirrored" || record.source !== "gicar" ||
          typeof record.hex !== "string") continue;
      try { bytes.push(...bytesFromHex(record.hex)); } catch (_) {}
    }
    let latest = null;
    for (let offset = 0; offset + 18 <= bytes.length; offset++) {
      const frame = bytes.slice(offset, offset + 18);
      if (frame[0] === 0x81 && checksumValid(frame)) latest = frame;
    }
    if (!latest) throw new Error("No complete Gicar frame is available in the current log tail.");
    return latest;
  }

  function buildSemanticCommand(actionId, frame) {
    const action = COMMAND_ACTIONS[actionId];
    if (!action || !Array.isArray(frame) || frame.length !== 18 ||
        frame[0] !== 0x81 || !checksumValid(frame)) {
      throw new Error("The selected command cannot be generated from current machine data.");
    }
    if ((frame[1] & action.flag) !== 0) {
      throw new Error(action.label + " is already reported as pressed.");
    }
    const payload = frame.slice();
    payload[1] |= action.flag;
    payload[17] = payload.slice(0, 17).reduce((sum, value) => sum + value, 0) & 0x7f;
    return {label: action.label, direction: "gicar_to_lcc",
      payload_hex: payload.map(value => value.toString(16).padStart(2, "0")).join("")};
  }

export {ANALYSIS_KEY, SCALE_CLIENT_KEY, DEFAULT_ANALYSIS, LCC_PUMP_EXIT_SOURCE, COMMAND_ACTIONS, PUMP_STRENGTH_DEBOUNCE_MS, GRAPH_SERIES, chartColors, BREW_SETTING_FIELDS, storedScaleClientId, mergeBrewTemperatureConfig, buildBrewTemperatureRequest, prepareBrewTemperatureRequest, bytesFromHex, checksumValid, latestGicarFrameFromCapture, buildSemanticCommand};
