"use strict";

const CAPTURE_SCHEMA_REVISION = 3;
const MAX_EVENTS = 2000;
const MAX_POINTS = 20000;
const MIN_SHOT_SECONDS = 7;
const GAP = "capture gap";
const LCC_PUMP_EXIT_SOURCE = "inferred_lcc_control_b_0x10_pump_exit";
const APP_SOURCE_REFS = Object.freeze(/* @app-source-refs */ []);
function hexBytes(bytes) {
  return Array.from(bytes, value => value.toString(16).padStart(2, "0")).join("");
}

function checksum(frame) {
  let sum = 0;
  for (let i = 0; i < frame.length - 1; i++) sum += frame[i];
  return (sum & 0x7f) === frame[frame.length - 1];
}

function adcValue(bytes) {
  if (bytes.length !== 3 || bytes[0] > 127 || bytes[1] > 127 ||
      (bytes[2] !== 0 && bytes[2] !== 127)) return null;
  return (bytes[0] << 8) + bytes[1] + (bytes[2] === 127 ? 128 : 0);
}

function sensorTemperature(adc) {
  if (adc === null || !(1.56789 < adc && adc < 1018.15)) return null;
  const resistance = 7181.23 * Math.pow((1018.15 - adc) / (adc - 1.56789), 8000 / 8043);
  if (!(resistance > 0)) return null;
  const value = 1 / (Math.log(resistance / 50000) / 4018 + 1 / 298.15) - 273.15;
  return Number.isFinite(value) ? value : null;
}

function decodeGicar(frame, time, steamMode = false) {
  if (frame.length !== 18 || frame[0] !== 0x81 || !checksum(frame)) return null;
  const adc = adcValue(frame.slice(8, 11));
  const sensorC = sensorTemperature(adc);
  if (sensorC === null) return null;
  const flags = frame[1];
  const displayOffset = steamMode ? 0 : 10;
  return {
    time_s: time,
    source: "gicar",
    raw_hex: hexBytes(frame),
    flags,
    temperature_c: sensorC - displayOffset,
    sensor_temperature_c: sensorC,
    display_offset_c: displayOffset,
    channel_c_adc: adc,
    signals: [
      {id: "brew_top_press", active: Boolean(flags & 0x08), confidence: "medium"},
      {id: "steam_middle_press", active: Boolean(flags & 0x10), confidence: "medium"},
      {id: "hot_water_bottom_press", active: Boolean(flags & 0x20), confidence: "low"},
      {id: "tank_empty", active: Boolean(flags & 0x40), confidence: "low"},
    ],
  };
}

function decodeLcc(frame, time) {
  if (frame.length !== 5 || frame[0] !== 0x80 ||
      frame.slice(1, 4).some(value => value > 0x7f) || !checksum(frame)) return null;
  const [controlA, controlB, panel] = frame.slice(1, 4);
  return {
    time_s: time,
    source: "lcc",
    raw_hex: hexBytes(frame),
    control_a: controlA,
    control_b: controlB,
    panel,
    heater_demand: Boolean(controlB & 0x08),
    pump_command: Boolean(controlB & 0x10),
    pump_command_source: "LCC control B bit 0x10; confirmed by isolated pump pulse on Victoria",
    valve_command: Boolean(controlB & 0x20),
    control_word_00_17_00: controlA === 0 && controlB === 0x17 && panel === 0,
    signals: [
      {id: "manometer_light", active: Boolean(controlA & 0x01), confidence: "medium"},
      {id: "top_brew_led", active: Boolean(controlB & 0x01), confidence: "confirmed"},
      {id: "bottom_hot_water_led", active: Boolean(controlB & 0x02), confidence: "confirmed"},
      {id: "middle_steam_led", active: Boolean(controlB & 0x04), confidence: "confirmed"},
      {id: "boiler_heater", active: Boolean(controlB & 0x08), confidence: "medium"},
      {id: "brew_path_pump", active: Boolean(controlB & 0x10), confidence: "confirmed"},
      {id: "brew_path_valve", active: Boolean(controlB & 0x20), confidence: "confirmed"},
    ],
  };
}

function average(rows, from, to, key) {
  const selected = rows.filter(row => row.time_s >= from && row.time_s <= to);
  if (!selected.length) return null;
  return selected.reduce((sum, row) => sum + row[key], 0) * 100 / selected.length;
}

function makeAnalyzer() {
  let state;
  let replacement = "return {records: state.records, valid_frames: state.valid_frames, shots: state.shots};";

  function reset(filename, targetC) {
    state = {
      filename,
      target_temperature_c: Number.isFinite(targetC) ? targetC : 94,
      capture_schema_revision: CAPTURE_SCHEMA_REVISION,
      records: 0,
      mirrored_records: 0,
      generated_records: 0,
      control_records: 0,
      control_injections: 0,
      capture_gaps: 0,
      valid_frames: {gicar: 0, lcc: 0},
      signal_events: [],
      temperature_series: [],
      temperature_history: [],
      heater_series: [],
      applied_heater_series: [],
      applied_heater_window: [],
      shots: [],
      gicar_buffer: [],
      lcc_buffer: [],
      last_sequence: null,
      last_record_time_s: null,
      last_temperature_c: null,
      latest_gicar_frame: null,
      last_gicar_button: null,
      steam_mode: false,
      steam_mode_known: true,
      steam_mode_source: "assumed_brew_baseline",
      steam_button_armed: false,
      lcc_pump_edge_armed: false,
      steam_rearm_after_s: 0,
      last_gicar_time_s: null,
      last_heater_percent: null,
      heater_window: [],
      active_shot: null,
      partial_line: "",
      bytes_read: 0,
      error: null,
    };
    return state;
  }

  function pushBounded(array, value, max) {
    array.push(value);
    if (array.length > max) array.shift();
  }

  function event(value) {
    pushBounded(state.signal_events, value, MAX_EVENTS);
  }

  function clearModeGraphHistory() {
    state.temperature_series = [];
    state.heater_series = [];
    state.latest_gicar_frame = null;
  }

  function setSteamMode(steamMode, source) {
    if (state.steam_mode !== steamMode || state.steam_mode_source !== source) {
      clearModeGraphHistory();
    }
    state.steam_mode = steamMode;
    state.steam_mode_known = true;
    state.steam_mode_source = source;
  }

  function resetSteamModeAfterGap(cutoffTime = state.last_record_time_s) {
    state.gicar_buffer = [];
    state.lcc_buffer = [];
    setSteamMode(false, "assumed_brew_baseline");
    state.steam_button_armed = false;
    state.lcc_pump_edge_armed = false;
    state.steam_rearm_after_s = Number.isFinite(cutoffTime) ? cutoffTime : 0;
    state.last_gicar_time_s = null;
  }

  function resetSteamModeIfStale(time) {
    if (state.last_gicar_time_s !== null && Number.isFinite(time) &&
        time - state.last_gicar_time_s > 5) {
      resetSteamModeAfterGap(time);
    }
  }

  function decodeGicarWithMode(frame, time) {
    let decoded = decodeGicar(frame, time, state.steam_mode);
    if (decoded === null) return null;
    const pressed = Boolean(decoded.flags & 0x10);
    let changed = false;
    const afterRearmCutoff = Number.isFinite(time) &&
      time >= state.steam_rearm_after_s;
    if (afterRearmCutoff && !pressed) {
      state.steam_button_armed = true;
    } else if (afterRearmCutoff && state.steam_button_armed) {
      setSteamMode(!state.steam_mode, "inferred_gicar_0x10_toggle");
      state.steam_button_armed = false;
      decoded = decodeGicar(frame, time, state.steam_mode);
      changed = true;
    }
    decoded.steam_mode = state.steam_mode;
    decoded.steam_mode_known = state.steam_mode_known;
    decoded.steam_mode_source = state.steam_mode_source;
    if (changed) {
      event({time_s: time, source: "gicar", type: "steam-mode-inferred",
        detail: state.steam_mode ? "Steam inferred from button toggle" :
          "Brew inferred from button toggle", frame: decoded});
    }
    state.last_gicar_time_s = Number.isFinite(time) ?
      Math.max(state.last_gicar_time_s ?? time, time) : state.last_gicar_time_s;
    return decoded;
  }

  function observeLccPumpCommand(frame) {
    if (!frame.pump_command) {
      if (Number.isFinite(frame.time_s) &&
          frame.time_s >= state.steam_rearm_after_s) {
        state.lcc_pump_edge_armed = true;
      }
      return false;
    }
    if (!Number.isFinite(frame.time_s) ||
        frame.time_s < state.steam_rearm_after_s) return false;
    if (!state.lcc_pump_edge_armed) return false;
    state.lcc_pump_edge_armed = false;
    if (!state.steam_mode_known || !state.steam_mode) return false;
    setSteamMode(false, LCC_PUMP_EXIT_SOURCE);
    // Keep a release already observed before this pump edge; a held press has
    // already disarmed itself and cannot re-enter without a later release.
    event({time_s: frame.time_s, source: "lcc", type: "steam-mode-inferred",
      detail: "Brew inferred from LCC control B bit 0x10 pump-command edge",
      frame});
    return true;
  }

  function addTemperature(frame) {
    state.last_temperature_c = frame.temperature_c;
    state.latest_gicar_frame = {raw_hex: frame.raw_hex, flags: frame.flags,
      time_s: frame.time_s, steam_mode: frame.steam_mode,
      steam_mode_known: frame.steam_mode_known,
      steam_mode_source: frame.steam_mode_source,
      display_offset_c: frame.display_offset_c};
    const point = [frame.time_s, frame.temperature_c, frame.sensor_temperature_c];
    pushBounded(state.temperature_series, point, MAX_POINTS);
    pushBounded(state.temperature_history, point, MAX_POINTS);
    const pressed = Boolean(frame.flags & 0x08);
    if (state.last_gicar_button === false && pressed) {
      if (state.active_shot === null) {
        state.active_shot = {
          start_s: frame.time_s,
          target_temperature_c: state.target_temperature_c,
          start_temperature_c: frame.temperature_c,
        };
        event({time_s: frame.time_s, source: "gicar", type: "shot-start",
               detail: "Brew button press"});
      } else {
        const shot = state.active_shot;
        shot.stop_s = frame.time_s;
        shot.duration_s = Math.max(0, frame.time_s - shot.start_s);
        shot.temperature_points = state.temperature_history.filter(
          point => point[0] >= shot.start_s && point[0] <= shot.stop_s);
        const values = shot.temperature_points.map(point => point[1]);
        shot.minimum_c = values.length ? Math.min(...values) : null;
        shot.maximum_c = values.length ? Math.max(...values) : null;
        shot.drop_c = shot.minimum_c === null ? null :
          shot.start_temperature_c - shot.minimum_c;
        shot.heater_during_percent = average(state.heater_window,
          shot.start_s, shot.stop_s, "active");
        shot.heater_before_percent = average(state.heater_window,
          shot.start_s - 60, shot.start_s, "active");
        shot.heater_after_percent = average(state.heater_window,
          shot.stop_s, shot.stop_s + 60, "active");
        shot.recovery_s = null;
        shot.recovery_streak = 0;
        shot.pid_band_active_at_start = Math.abs(
          shot.start_temperature_c - shot.target_temperature_c) <= 16.7;
        if (shot.duration_s >= MIN_SHOT_SECONDS) {
          state.shots.push(shot);
        } else {
          event({time_s: frame.time_s, source: "gicar", type: "short-activation",
                 detail: "Ignored " + shot.duration_s.toFixed(1) + " s activation"});
        }
        state.active_shot = null;
        event({time_s: frame.time_s, source: "gicar", type: "shot-stop",
               detail: "Brew button press"});
      }
    }
    for (const shot of state.shots) {
      if (shot.recovery_s !== null || frame.time_s <= shot.stop_s) continue;
      if (frame.temperature_c >= shot.target_temperature_c - 0.5) {
        shot.recovery_streak += 1;
        if (shot.recovery_streak >= 3) {
          shot.recovery_s = frame.time_s - shot.stop_s;
        }
      } else {
        shot.recovery_streak = 0;
      }
    }
    state.last_gicar_button = pressed;
    event({time_s: frame.time_s, source: "gicar", type: "temperature",
           detail: frame.temperature_c.toFixed(1) + " °C", frame});
  }

  function addHeater(frame) {
    const sample = {time_s: frame.time_s, active: frame.heater_demand ? 1 : 0};
    pushBounded(state.heater_window, sample, MAX_POINTS);
    while (state.heater_window.length &&
           frame.time_s - state.heater_window[0].time_s > 60) {
      state.heater_window.shift();
    }
    const percent = average(state.heater_window, frame.time_s - 5,
                            frame.time_s, "active");
    state.last_heater_percent = percent;
    if (percent !== null) {
      pushBounded(state.heater_series, [frame.time_s, percent], MAX_POINTS);
    }
    for (const shot of state.shots) {
      if (frame.time_s > shot.stop_s && frame.time_s <= shot.stop_s + 60) {
        shot.heater_after_percent = average(state.heater_window,
          shot.stop_s, frame.time_s, "active");
      }
    }
    event({time_s: frame.time_s, source: "lcc", type: "control-frame",
           detail: frame.heater_demand ? "heater bit set" :
             "heater bit clear", frame});
  }

  function addAppliedHeater(record, time) {
    if (record.source !== "lcc" || !Number.isFinite(time)) return;
    const unknown = () =>
      pushBounded(state.applied_heater_series, [time, null], MAX_POINTS);
    if (!record.egress) {
      unknown();
      return;
    }
    if (record.egress.dropped) {
      unknown();
      return;
    }
    if (!Number.isInteger(record.egress.length) || record.egress.length <= 0 ||
        !Number.isInteger(record.egress.tx_fifo_enqueued) ||
        record.egress.tx_fifo_enqueued !== record.egress.length ||
        record.egress.flags !== 0) {
      unknown();
      return;
    }
    if (typeof record.egress.hex !== "string" ||
        record.egress.hex.length !== 10 ||
        !/^[0-9a-f]{10}$/i.test(record.egress.hex)) {
      unknown();
      return;
    }
    const bytes = Array.from(record.egress.hex.match(/../g), value =>
      parseInt(value, 16));
    const applied = decodeLcc(bytes, time);
    if (!applied) {
      unknown();
      return;
    }
    const sample = {time_s: time,
                    active: applied.heater_demand ? 1 : 0};
    pushBounded(state.applied_heater_window, sample, MAX_POINTS);
    while (state.applied_heater_window.length &&
           time - state.applied_heater_window[0].time_s > 60) {
      state.applied_heater_window.shift();
    }
    const percent = average(state.applied_heater_window, time - 5,
                            time, "active");
    if (percent !== null) {
      pushBounded(state.applied_heater_series, [time, percent], MAX_POINTS);
    }
  }

  function feedFrames(bufferName, bytes, time, decoder, source) {
    const buffer = state[bufferName];
    buffer.push(...bytes);
    const frameLength = source === "gicar" ? 18 : 5;
    const header = source === "gicar" ? 0x81 : 0x80;
    while (buffer.length >= frameLength) {
      while (buffer.length && buffer[0] !== header) buffer.shift();
      if (buffer.length < frameLength) break;
      const frameBytes = buffer.slice(0, frameLength);
      const decoded = decoder(frameBytes, time);
      if (decoded === null) {
        buffer.shift();
        continue;
      }
      buffer.splice(0, frameLength);
      ++state.valid_frames[source];
      if (source === "gicar") addTemperature(decoded);
      else {
        observeLccPumpCommand(decoded);
        addHeater(decoded);
      }
    }
  }

  function processLine(line) {
    if (!line) return;
    let record;
    try { record = JSON.parse(line); }
    catch (_) {
      ++state.capture_gaps;
      resetSteamModeAfterGap();
      return;
    }
    ++state.records;
    const recordTime = Number.isFinite(record.elapsed_us) ?
      record.elapsed_us / 1000000 : null;
    if (recordTime !== null) {
      state.last_record_time_s = Math.max(state.last_record_time_s ?? recordTime,
        recordTime);
    }
    if (Number.isInteger(record.sequence) && record.sequence >= 0 &&
        record.sequence <= 0xffffffff) {
      const sequence = record.sequence >>> 0;
      if (state.last_sequence !== null &&
          sequence !== ((state.last_sequence + 1) >>> 0)) {
        ++state.capture_gaps;
        state.gicar_buffer = [];
        state.lcc_buffer = [];
        resetSteamModeAfterGap(state.last_record_time_s);
        event({time_s: recordTime, source: "capture",
               type: "gap", detail: GAP});
      }
      state.last_sequence = sequence;
    }
    if (record.origin === "generated") {
      ++state.generated_records;
      event({time_s: record.elapsed_us / 1000000, source: record.source,
             type: record.record_type === "control_injection" ?
               "control-injection" : "generated-command",
             detail: record.record_type === "control_injection" ?
               "request " + record.request_id + " after frame " +
                 record.boundary_frame_id + " · " +
                 (record.egress?.hex || "") : (record.hex || "")});
      if (record.record_type === "control_injection") {
        ++state.control_injections;
      }
      return;
    }
    if (record.origin !== "mirrored") return;
    ++state.mirrored_records;
    if (recordTime !== null && recordTime < state.steam_rearm_after_s) {
      state.gicar_buffer = [];
      state.lcc_buffer = [];
      return;
    }
    if (typeof record.hex !== "string" || record.hex.length % 2 ||
        !/^[0-9a-f]*$/i.test(record.hex)) {
      ++state.capture_gaps;
      resetSteamModeAfterGap(state.last_record_time_s);
      return;
    }
    const bytes = Array.from(record.hex.match(/../g) || [], value => parseInt(value, 16));
    const time = Number(record.elapsed_us) / 1000000;
    if (record.source === "gicar") {
      resetSteamModeIfStale(time);
      feedFrames("gicar_buffer", bytes, time, decodeGicarWithMode, "gicar");
    } else if (record.source === "lcc") {
      resetSteamModeIfStale(time);
      feedFrames("lcc_buffer", bytes, time, decodeLcc, "lcc");
    }
    if (record.record_type === "control_frame") {
      ++state.control_records;
      const egress = record.egress && record.egress.dropped ? "drop" :
        record.egress?.hex || "";
      addAppliedHeater(record, time);
      event({time_s: time, source: record.source, type: "control-frame",
             detail: record.action + " rule " + record.rule_id +
               " generation " + record.generation + " · output " + egress});
    }
  }

  function feedBase64(encoded) {
    const binary = atob(encoded);
    const bytes = new Uint8Array(binary.length);
    for (let i = 0; i < binary.length; i++) bytes[i] = binary.charCodeAt(i);
    state.bytes_read += bytes.length;
    const text = new TextDecoder("utf-8").decode(bytes);
    const lines = (state.partial_line + text).split("\n");
    state.partial_line = lines.pop();
    for (const line of lines) processLine(line.trim());
    return {bytes_read: state.bytes_read, records: state.records,
            valid_frames: {...state.valid_frames}, capture_gaps: state.capture_gaps};
  }

  function finish() {
    const tail = state.partial_line.trim();
    if (tail) {
      try {
        JSON.parse(tail);
        processLine(tail);
        state.partial_line = "";
      } catch (_) {
        // The capture writer may be between writes. Keep the fragment so the
        // next incremental page can complete it without recording a false gap.
      }
    }
    const temperatures = state.temperature_history.map(point => point[1]);
    const summary = {
      filename: state.filename,
      capture_schema_revision: state.capture_schema_revision,
      records: state.records,
      mirrored_records: state.mirrored_records,
      generated_records: state.generated_records,
      control_records: state.control_records,
      control_injections: state.control_injections,
      capture_gaps: state.capture_gaps,
      valid_frames: {...state.valid_frames},
      temperature_series: state.temperature_series,
      heater_series: state.heater_series,
      applied_heater_series: state.applied_heater_series,
      signal_events: state.signal_events,
      shots: state.shots,
      target_temperature_c: state.target_temperature_c,
      effective_target_temperature_c: state.steam_mode ? 140 :
        state.target_temperature_c,
      steam_mode: state.steam_mode,
      steam_mode_known: state.steam_mode_known,
      steam_mode_source: state.steam_mode_source,
      steam_mode_limitation: "Brew is assumed at capture start and after signal gaps. Steam entry uses validated Gicar button edges; an LCC control B bit 0x10 OFF-to-ON pump-command edge can end inferred steam mode. A held button must release before another entry, and a mid-session capture may begin in steam.",
      temperature_minimum_c: temperatures.length ? Math.min(...temperatures) : null,
      temperature_maximum_c: temperatures.length ? Math.max(...temperatures) : null,
      active_shot: state.active_shot,
      latest_gicar_frame: state.latest_gicar_frame,
      bytes_read: state.bytes_read,
    };
    return summary;
  }

  function replace(source) {
    if (typeof source !== "string" || source.length > 4000) {
      throw new Error("Worker analysis must be at most 4000 characters");
    }
    // User-authored analysis runs only in this dedicated worker.
    const compiled = new Function("state", "return (function(){" + source + "}).call(null);");
    replacement = source;
    return compiled;
  }

  function runReplacement() {
    const run = new Function("state", "return (function(){" + replacement + "}).call(null);");
    const result = run(finish());
    const json = JSON.stringify(result);
    if (json.length > 16000) throw new Error("Worker result exceeds 16000 characters");
    return JSON.parse(json);
  }

  return {reset, feedBase64, finish, replace, runReplacement,
    workspace: makeWorkspaceCodeMode()};
}

function makeWorkspaceCodeMode() {
  const MAX_CODE_BYTES = 4096;
  const MAX_OUTPUT = 2048;
  const MAX_VALUE = 512;
  const MAX_JOURNAL = 16;
  const MAX_HANDLES = 8;
  const journal = new Map();
  const handles = new Map();
  let nextHandle = 1;
  let output = null;
  const runtimeId = "browser-" + Date.now().toString(36) + "-" +
    Math.random().toString(36).slice(2, 10);
  const root = {
    workspace_id: "browser",
    runtime_id: runtimeId,
    language: {name: "JavaScript", runtime: "Web Worker"},
    state: {},
    analysis: {},
    selection: {user: {shot_index: null}, agent: {shot_index: null}},
    presentation: {current: null, title: ""},
    describe(section) {
      if (section === "identity") return {workspace_id: this.workspace_id,
        runtime_id: this.runtime_id, language: this.language};
      if (section === "areas") return this.areas();
      if (section === "api") return {methods: ["describe", "areas", "area", "source"],
        code_bytes: MAX_CODE_BYTES, worker_execution: true};
      return {framework: {id: "coffee-workspace", version: "1.0.0"},
        root_binding: "workspace", runtime_id: this.runtime_id,
        area_names: ["controller", "analysis", "selection", "presentation"],
        source_refs: ["app.js", "analysis-worker.js", ...APP_SOURCE_REFS]};
    },
    areas() {
      return ["controller", "analysis", "selection", "presentation"].map(id =>
        ({id, title: id, summary: "Browser-owned workspace area"}));
    },
    area(name) {
      const area = this._areas && this._areas[name];
      if (!area || typeof area.describe !== "function") throw new Error("Unknown workspace area.");
      return area;
    },
    async source(reference, offset, limit) {
      if (!["app.js", "analysis-worker.js", "style.css", "index.html",
          ...APP_SOURCE_REFS].includes(reference)) {
        throw new Error("Source reference is not published.");
      }
      const response = await fetch(reference);
      if (!response.ok) throw new Error("Workspace source is unavailable.");
      const text = await response.text();
      if (new TextEncoder().encode(text).length > 65536) throw new Error("Workspace source limit exceeded.");
      const start = Math.max(0, Number(offset) || 0);
      const count = Math.max(1, Math.min(Number(limit) || 256, 256));
      let hash = 2166136261;
      for (let index = 0; index < text.length; index++) {
        hash = Math.imul(hash ^ text.charCodeAt(index), 16777619);
      }
      return {source_ref: reference, offset: start,
        revision: (hash >>> 0).toString(16).padStart(8, "0"),
        next_offset: Math.min(text.length, start + count),
        has_more: start + count < text.length,
        text: text.slice(start, start + count)};
    },
  };
  root.controller = {
    describe() { return {id: "controller", operations: ["state"]}; },
    get_state() { return root.state; },
  };
  root.analysis_area = {
    describe() { return {id: "analysis", operations: ["summary"]}; },
    summary() { return root.analysis; },
  };
  root.selection = Object.assign(root.selection, {
    describe() { return {id: "selection", objects: ["user", "agent"]}; },
    select_agent(index) {
      if (index !== null && (!Number.isInteger(index) || index < 0)) {
        throw new Error("Agent shot selection must be a nonnegative integer or null.");
      }
      this.agent.shot_index = index;
      return this.agent;
    },
  });
  root.presentation.describe = function () {
    return {id: "presentation", operations: ["present"]};
  };
  root.presentation.present = function (value, title) {
    this.current = value;
    this.title = typeof title === "string" ? title.slice(0, 120) : "";
    return {title: this.title};
  };
  root.print = (...values) => { if (output) output(...values); };
  root._areas = {controller: root.controller, analysis: root.analysis_area,
    selection: root.selection, presentation: root.presentation};

  function serialize(value, limit) {
    let text;
    try { text = JSON.stringify(value); }
    catch (_) { text = String(value); }
    if (text === undefined) text = String(value);
    return {text: text.slice(0, limit), truncated: text.length > limit};
  }

  function view() {
    const selected = {user: root.selection.user, agent: root.selection.agent};
    const rendered = serialize(root.presentation.current, 4000);
    let current = rendered.text;
    try { current = JSON.parse(rendered.text); } catch (_) {}
    return {selection: JSON.parse(JSON.stringify(selected)),
      presentation: {current, title: String(root.presentation.title || "").slice(0, 120),
        truncated: rendered.truncated}};
  }

  function update(message) {
    if (message.state && typeof message.state === "object") root.state = message.state;
    if (message.analysis && typeof message.analysis === "object") root.analysis = message.analysis;
    if (message.user_selection && Number.isInteger(message.user_selection.shot_index)) {
      root.selection.user.shot_index = message.user_selection.shot_index;
    }
    return {type: "workspace.updated", runtime_id: runtimeId};
  }

  async function execute(message) {
    const requestId = message.workspace_request_id;
    const code = message.code;
    if (typeof requestId !== "string" || !requestId || requestId.length > 128) {
      throw new Error("Workspace request id is invalid.");
    }
    if (typeof code !== "string" || !code || new TextEncoder().encode(code).length > MAX_CODE_BYTES) {
      throw new Error("Workspace code must contain 1 to 4096 UTF-8 bytes.");
    }
    if (journal.has(requestId)) {
      const existing = journal.get(requestId);
      return {...existing, duplicate: true};
    }
    const entry = {request_id: requestId, runtime_id: runtimeId, state: "running"};
    journal.set(requestId, entry);
    while (journal.size > MAX_JOURNAL) journal.delete(journal.keys().next().value);
    const captured = [];
    let capturedLength = 0;
    const priorOutput = output;
    output = (...values) => {
      const text = values.map(value => String(value)).join(" ") + "\n";
      const remaining = MAX_OUTPUT - capturedLength;
      if (remaining > 0) {
        const part = text.slice(0, remaining);
        captured.push(part);
        capturedLength += part.length;
      }
    };
    const priorConsole = typeof self !== "undefined" ? self.console : null;
    if (typeof self !== "undefined" && priorConsole) {
      self.console = {...priorConsole, log: (...values) => output(...values),
        info: (...values) => output(...values), warn: (...values) => output(...values),
        error: (...values) => output(...values)};
    }
    let value;
    let error = null;
    try {
      const scope = new Proxy(Object.create(null), {
        has(_target, key) { return key !== Symbol.unscopables; },
        get(_target, key) {
          if (key === Symbol.unscopables) return undefined;
          if (key === "workspace") return root;
          if (key in root) return root[key];
          return typeof globalThis !== "undefined" ? globalThis[key] : undefined;
        },
        set(_target, key, next) { root[key] = next; return true; },
      });
      const expression = new Function("scope",
        "with (scope) { return eval(" + JSON.stringify(code) + "); }");
      try {
        value = expression(scope);
      } catch (expressionError) {
        if (!(expressionError instanceof SyntaxError)) throw expressionError;
        const block = new Function("scope",
          "with (scope) { return (async function(){\\n" + code + "\\n}).call(scope); }");
        value = block(scope);
      }
      if (value && typeof value.then === "function") value = await value;
    } catch (caught) {
      error = {type: caught && caught.name || "Error",
        message: String(caught && caught.message || caught).slice(0, MAX_VALUE)};
    } finally {
      output = priorOutput;
      if (typeof self !== "undefined" && priorConsole) self.console = priorConsole;
    }
    let handle = null;
    let resultValue = null;
    let valueTruncated = false;
    if (!error && value !== undefined) {
      handle = "js-h-" + nextHandle++;
      const serialized = serialize(value, MAX_VALUE);
      resultValue = serialized.text;
      valueTruncated = serialized.truncated;
      handles.set(handle, value);
      while (handles.size > MAX_HANDLES) handles.delete(handles.keys().next().value);
    }
    const result = {status: error ? "error" : "ok", completion: "complete",
      request_id: requestId, runtime_id: runtimeId,
      output: captured.join(""), output_truncated: capturedLength >= MAX_OUTPUT,
      value: resultValue, value_truncated: valueTruncated, handle,
      error, workspace: view()};
    Object.assign(entry, {state: "completed", result});
    return result;
  }

  function inspect(handle, maxChars) {
    if (!handles.has(handle)) throw new Error("Workspace result handle expired.");
    const value = handles.get(handle);
    const rendered = serialize(value, Math.max(1, Math.min(maxChars || 512, 512)));
    return {status: "ok", handle, type: value === null ? "null" : typeof value,
      value: rendered.text, truncated: rendered.truncated};
  }

  function reconcile(requestId, expectedRuntime) {
    if (expectedRuntime && expectedRuntime !== runtimeId) {
      return {status: "unknown", reason: "runtime_changed", runtime_id: runtimeId};
    }
    const entry = journal.get(requestId);
    if (!entry) return {status: "unknown", reason: "not_retained",
      request_id: requestId, runtime_id: runtimeId};
    return {status: entry.state === "running" ? "pending" : "recorded",
      request_id: requestId, runtime_id: runtimeId, result: entry.result || null};
  }

  return {root, update, execute, inspect, reconcile};
}

async function handleMessage(analyzer, message) {
  if (message.type === "workspace.update") return analyzer.workspace.update(message);
  if (message.type === "workspace.execute") return analyzer.workspace.execute(message);
  if (message.type === "workspace.inspect") return analyzer.workspace.inspect(
    message.handle, message.max_chars);
  if (message.type === "workspace.reconcile") return analyzer.workspace.reconcile(
    message.workspace_request_id, message.runtime_id);
  if (message.type === "reset") {
    analyzer.reset(message.filename, message.target_temperature_c);
    return {type: "reset", filename: message.filename};
  }
  if (message.type === "page") {
    return {type: "progress", ...analyzer.feedBase64(message.data_base64)};
  }
  if (message.type === "finish") {
    const summary = analyzer.finish();
    analyzer.workspace.update({analysis: summary});
    return {type: "summary", summary};
  }
  if (message.type === "replace") {
    analyzer.replace(message.source);
    return {type: "replacement", ready: true};
  }
  if (message.type === "run") {
    return {type: "custom-result", result: analyzer.runReplacement()};
  }
  throw new Error("Unknown analysis worker message");
}

function createWorkerDispatcher(analyzer, postMessage) {
  let pending = Promise.resolve();
  return function dispatch(message) {
    pending = pending.then(() => handleMessage(analyzer, message)).then(result => {
      postMessage({...result, request_id: message.request_id,
                   worker_request_id: message.worker_request_id});
    }).catch(error => {
      postMessage({type: "error", message: String(error.message || error),
        request_id: message.request_id,
        worker_request_id: message.worker_request_id});
    });
    return pending;
  };
}

if (typeof module !== "undefined" && module.exports) {
  module.exports = {makeAnalyzer, makeWorkspaceCodeMode, decodeGicar, decodeLcc,
    handleMessage, createWorkerDispatcher};
} else {
  const analyzer = makeAnalyzer();
  self.workspace = analyzer.workspace.root;
  const dispatch = createWorkerDispatcher(analyzer, message => self.postMessage(message));
  self.onmessage = event => { dispatch(event.data); };
}
