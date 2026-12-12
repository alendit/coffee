"use strict";

const assert = require("node:assert/strict");
const {spawnSync} = require("node:child_process");
const fs = require("node:fs");
const path = require("node:path");
const {pathToFileURL} = require("node:url");
const {loadBrowserApp} = require("./browser_app_loader");
const loadedBrowserApp = loadBrowserApp(process.env.COFFEE_BROWSER_APP_PATH || null);
const shippedIndexHtml = fs.readFileSync(path.join(__dirname, "../web/index.html"), "utf8");
const htmlIdParser = [
  "import json, sys",
  "from html.parser import HTMLParser",
  "class Ids(HTMLParser):",
  "    def __init__(self):",
  "        super().__init__()",
  "        self.values = set()",
  "    def handle_starttag(self, _tag, attributes):",
  "        self.values.update(value for name, value in attributes",
  "                           if name == 'id' and value)",
  "parser = Ids()",
  "parser.feed(sys.stdin.read())",
  "print(json.dumps(sorted(parser.values)))",
].join("\n");
const htmlIdResult = spawnSync("python3", ["-c", htmlIdParser], {
  input: shippedIndexHtml,
  encoding: "utf8",
  timeout: 3000,
  maxBuffer: 1024 * 1024,
});
if (htmlIdResult.error) throw htmlIdResult.error;
if (htmlIdResult.status !== 0)
  throw new Error("Could not read shipped HTML IDs: " + htmlIdResult.stderr);
const shippedHtmlIds = new Set(JSON.parse(htmlIdResult.stdout));
const {createAnalysisWorker, latestGicarFrameFromCapture, buildSemanticCommand, drawSeries,
  captureModeDisplay, liveTemperatureProfile, createDirectControlClient, decodeTaskTrace,
  createGraphSettingsClient, createDisplayRotationClient, createTargetFlowClient,
  expandColumnRecording, berlinMidnightUtcUs, createShotStatistics,
  groupStatistics, normalizeStatisticsShot, statisticsPeriodRange,
  summarizeStatistics, createConnectionOperations,
  DIRECT_SIGNALS,
  BREW_SETTING_FIELDS, mergeBrewTemperatureConfig,
  buildBrewTemperatureRequest, prepareBrewTemperatureRequest, boot} =
  loadedBrowserApp.exports;

class FakeUPlot {
  static join(series) { return series; }
  static paths = {stepped: () => "stepped"};
  static pxRatio = 1;
  constructor(options, data, host) {
    this.options = options; this.data = data; this.host = host;
    this.cursor = {idx: null}; this.scales = Object.fromEntries(
      Object.entries(options.scales).map(([name, scale]) => [name, {...scale}]));
    this.bbox = {left: 0, top: 0, width: 480, height: 260};
    this.labels = [];
    this.fillRects = [];
    this.fillColors = [];
    this.ctx = {save() {}, beginPath() {}, rect() {}, clip() {}, restore() {},
      fillRect: (...args) => { this.fillRects.push(args); this.fillColors.push(this.ctx.fillStyle); },
      setLineDash() {}, moveTo() {}, lineTo() {}, stroke() {},
      measureText: () => ({width: 0}),
      fillText: (text, x, y) => this.labels.push([text, x, y])};
  }
  batch(callback) { callback(); }
  setData(data) { this.data = data; }
  setScale(name, value) { Object.assign(this.scales[name], value); }
  setSize() {}
  destroy() {}
  valToPos(value) { return value; }
}

function testColumnRecordingExpansion() {
  const sampleColumns = ["sample_index", "interval_start_us",
    "interval_end_us", "cycle_count", "temperature_mean_c",
    "display_offset_c", "temperature_observations", "heat_percent",
    "heater_observations", "pump_strength_percent", "quality_flags"];
  const scaleColumns = {
    sample: ["event_sequence", "received_us", "connection_generation",
      "scale_sequence", "address_type", "address", "quality_flags",
      "loss_first_received_us", "loss_last_received_us", "weight_cg",
      "filtered_weight_cg", "reported_flow_cg_s", "scale_timer_ms",
      "display_unit_code", "battery_percent", "smoothing", "raw_byte_18"],
    quality: ["event_sequence", "received_us", "connection_generation",
      "scale_sequence", "address_type", "address", "quality_flags",
      "loss_first_received_us", "loss_last_received_us", "reason", "count",
      "request_id", "detail_status"],
  };
  const pressureColumns = {
    sample: ["event_sequence", "received_us", "generation", "sequence",
      "quality_flags", "pressure_valid", "adc_code", "sensor_voltage_uv",
      "raw_pressure_millibar", "filtered_pressure_millibar",
      "calibration_version", "has_filtered_pressure"],
    quality: ["event_sequence", "received_us", "generation", "sequence",
      "quality_flags", "reason", "count", "loss_first_received_us",
      "loss_last_received_us", "calibration_version"],
  };
  const sample = {sample_index: 2, interval_start_us: 1000,
    interval_end_us: 2000, cycle_count: 5, temperature_mean_c: null,
    display_offset_c: 0, temperature_observations: 0, heat_percent: null,
    heater_observations: 2, pump_strength_percent: null, quality_flags: 1};
  const scaleSample = {event_sequence: 5, kind: "sample", received_us: 2000,
    connection_generation: 3, scale_sequence: 8, address_type: 1,
    address: "01:02:03:04:05:06", quality_flags: 0,
    loss_first_received_us: null, loss_last_received_us: null, weight_cg: 0,
    filtered_weight_cg: 0, reported_flow_cg_s: 0, scale_timer_ms: 0,
    display_unit_code: 0, battery_percent: 0, smoothing: 0, raw_byte_18: 0};
  const scaleQuality = {event_sequence: 6, kind: "quality", received_us: 3000,
    connection_generation: 3, scale_sequence: 0, address_type: 1,
    address: "01:02:03:04:05:06", quality_flags: 8,
    loss_first_received_us: null, loss_last_received_us: null, reason: "gap",
    count: 2, request_id: 0, detail_status: -1};
  const pressureSample = {event_sequence: 7, kind: "sample", received_us: 2500,
    generation: 1, sequence: 4, quality_flags: 0, pressure_valid: true,
    adc_code: 6000, sensor_voltage_uv: 2287500,
    raw_pressure_millibar: 7150, filtered_pressure_millibar: 7150,
    calibration_version: 1, has_filtered_pressure: true};
  const pressureQuality = {event_sequence: 8, kind: "quality", received_us: 2600,
    generation: 1, sequence: 5, quality_flags: 2, reason: "i2c_error",
    count: 1, loss_first_received_us: 2600, loss_last_received_us: 2600,
    calibration_version: 1};
  const wire = {format: "columns-v1", shot: {id: "shot-one"},
    samples: {columns: sampleColumns,
      items: [sampleColumns.map(name => sample[name])]},
    scale_events: {columns: scaleColumns, items: [
      ["sample", ...scaleColumns.sample.map(name => scaleSample[name])],
      ["quality", ...scaleColumns.quality.map(name => scaleQuality[name])],
    ]}, pressure_events: {columns: pressureColumns, items: [
      ["sample", ...pressureColumns.sample.map(name => pressureSample[name])],
      ["quality", ...pressureColumns.quality.map(name => pressureQuality[name])],
    ]}, thermal_samples: {columns: ["at_us", "sensor_temperature_milli_c"],
      items: [[1500, 93000]]}, error: null};
  const expanded = expandColumnRecording(wire);
  assert.deepEqual(expanded.samples.items, [sample]);
  assert.deepEqual(expanded.samples.thermal_samples,
    [{at_us: 1500, sensor_temperature_milli_c: 93000}]);
  assert.deepEqual(expanded.scale_events.items, [scaleSample, scaleQuality]);
  assert.deepEqual(expanded.pressure_events.items,
    [pressureSample, pressureQuality]);
  assert.equal(expanded.samples.items[0].temperature_mean_c, null,
    "column expansion preserves explicit null sample values");
  assert.equal(expanded.scale_events.items[0].loss_first_received_us, null,
    "column expansion preserves explicit null scale values");
  assert.equal(Object.prototype.hasOwnProperty.call(
    expanded.scale_events.items[1], "weight_cg"), false,
    "quality rows keep sample-only keys omitted");
  const legacy = {shot: {id: "shot-one"}, samples: {items: [sample]}};
  const legacyExpanded = expandColumnRecording(legacy);
  assert.deepEqual(legacyExpanded.samples, legacy.samples,
    "object responses from older firmware retain machine samples");
  assert.deepEqual(legacyExpanded.pressure_events,
    {offset: 0, next_offset: 0, eof: true, items: []},
    "older shots expose no inferred pressure series");
  for (const invalidKind of ["other", "toString", ["sample"]]) {
    assert.throws(() => expandColumnRecording({...wire, scale_events: {
      ...wire.scale_events, items: [[invalidKind, 1]]}}),
    /invalid scale event kind/);
  }
}
global.uPlot = FakeUPlot;
global.ResizeObserver = class { observe() {} };

class FakeWorker {
  constructor(url) { this.url = url; this.listeners = {}; this.sent = []; }
  addEventListener(name, fn) { this.listeners[name] = fn; }
  postMessage(message) {
    this.sent.push(message);
    queueMicrotask(() => this.listeners.message({data: {
      type: message.type, worker_request_id: message.worker_request_id,
      workspace: {}}}));
  }
  terminate() { this.terminated = true; }
  deliver(value) { this.listeners.message({data: value}); }
}

class FakeElement {
  constructor(document, tagName = "div") {
    this.document = document;
    this.tagName = tagName.toLowerCase();
    this.children = [];
    this.listeners = {};
    this.dataset = {};
    this.style = {};
    this.value = "";
    this.checked = false;
    this.disabled = false;
    this.hidden = false;
    this.textContent = "";
    this.width = this.tagName === "canvas" ? 960 : 0;
    this.height = this.tagName === "canvas" ? 180 : 0;
    this.clientWidth = 480;
  }
  set id(value) { this._id = value; this.document.elements.set(value, this); }
  get id() { return this._id; }
  append(...items) { for (const item of items) this.appendChild(item); }
  appendChild(item) {
    this.children.push(item);
    if (this.tagName === "select" && item.tagName === "option" &&
        this.value === "" && item.value !== "") this.value = item.value;
    return item;
  }
  replaceChildren(...items) { this.children = []; this.value = ""; this.append(...items); }
  addEventListener(name, handler) { this.listeners[name] = handler; }
  dispatch(name, extra = {}) {
    const handler = this.listeners[name];
    if (!handler) return undefined;
    return handler({...extra, target: extra.target || this,
      preventDefault() { this.defaultPrevented = true; }});
  }
  focus() { this.document.activeElement = this; }
  setAttribute(name, value) { this[name] = value; }
  querySelector(selector) {
    if (selector === "button") return this.children.find(item => item.tagName === "button") ||
      new FakeElement(this.document, "button");
    return null;
  }
  querySelectorAll(selector) {
    if (selector !== "input[data-count-time-stage]") return [];
    const matches = [];
    const visit = element => {
      for (const child of element.children) {
        if (child.tagName === "input" && child.dataset.countTimeStage !== undefined)
          matches.push(child);
        visit(child);
      }
    };
    visit(this);
    return matches;
  }
  get options() { return this.children.filter(item => item.tagName === "option"); }
  set selectedIndex(value) {
    this._selectedIndex = value;
    if (this.options[value]) this.value = this.options[value].value;
  }
  get selectedIndex() { return this._selectedIndex || 0; }
  getContext() {
    return new Proxy({measureText: () => ({width: 0})}, {
      get: (target, name) => target[name] || (() => {}),
      set: () => true,
    });
  }
  getBoundingClientRect() { return {left: 0, width: 480}; }
}

class FakeDocument {
  constructor(shippedIds = null) {
    this.shippedIds = shippedIds;
    this.elements = new Map();
    this.activeElement = null;
    this.hidden = false;
    this.listeners = {};
    for (const id of shippedIds || []) {
      const element = new FakeElement(this, id.endsWith("-chart") ? "canvas" : "div");
      element.id = id;
    }
  }
  addEventListener(name, handler) { this.listeners[name] = handler; }
  dispatch(name, extra = {}) {
    const handler = this.listeners[name];
    if (!handler) return undefined;
    return handler({...extra, target: extra.target || this});
  }
  getElementById(id) {
    if (this.elements.has(id)) return this.elements.get(id);
    if (this.shippedIds) return null;
    const element = new FakeElement(this);
    element.id = id;
    if (id.endsWith("-chart")) {
      element.tagName = "canvas"; element.width = 960; element.height = 180;
    }
    return element;
  }
  createElement(tagName) { return new FakeElement(this, tagName); }
}

function makeBrowserRoot(hash = "") {
  const root = Object.create(globalThis), listeners = new Map();
  root.location = new URL("http://controller/?fixture=1" + hash);
  const entries = [root.location.href];
  let index = 0;
  root.addEventListener = (name, listener) => listeners.set(name, listener);
  root.history = {
    pushState(_state, _title, url) {
      root.location = new URL(url, root.location);
      entries.splice(++index, entries.length, root.location.href);
    },
    replaceState(_state, _title, url) {
      root.location = new URL(url, root.location);
      entries[index] = root.location.href;
    },
  };
  root.traverse = delta => {
    index += delta;
    root.location = new URL(entries[index]);
    return listeners.get("hashchange")();
  };
  root.openHash = hash => {
    root.history.pushState(null, "", hash);
    return listeners.get("hashchange")();
  };
  return root;
}

function makeStatisticsItem(id, day, timeIndex, recipeId, dose, yieldCg) {
  const recipeName = {morning: "Morning Espresso", pinoro: "Pinoro",
    decaf: "Decaf"}[recipeId];
  return {id, start_utc_us: berlinMidnightUtcUs(2026, 11, day) +
      12 * 60 * 60 * 1000000 + timeIndex * 1000000,
    recipe_id: recipeId, recipe_revision: 2, recipe_name: recipeName,
    dry_dose_g: dose, final_yield_cg: yieldCg};
}

function testShotStatisticsCalendarAndCoverage() {
  for (const [day, expected] of [
    ["2026-01-01", 1767222000000000],
    ["2026-03-29", 1774738800000000],
    ["2026-10-25", 1792879200000000],
    ["2026-11-01", 1793487600000000],
    ["2026-11-21", 1795215600000000],
    ["2026-11-30", 1795993200000000],
    ["2026-12-01", 1796079600000000],
  ]) {
    const [year, month, date] = day.split("-").map(Number);
    assert.equal(berlinMidnightUtcUs(year, month, date), expected, day);
  }
  const range = statisticsPeriodRange("month", Date.UTC(2026, 10, 21, 22));
  assert.equal(range.fromUtcUs, 1793487600000000);
  assert.equal(range.todayDay, normalizeStatisticsShot(
    makeStatisticsItem("today", 21, 0, "pinoro", 19, 0)).dayOrdinal);

  const zeroYield = normalizeStatisticsShot(makeStatisticsItem(
    "zero", 21, 1, "morning", 18, 0));
  const unknown = normalizeStatisticsShot(makeStatisticsItem(
    "unknown", 21, 2, "decaf", 0, null));
  const summary = summarizeStatistics([zeroYield, unknown]);
  assert.equal(summary.count, 2);
  assert.equal(summary.doseG, 18);
  assert.equal(summary.doseCount, 1);
  assert.equal(summary.yieldCount, 1);
  assert.equal(summary.averageYieldG, 0);
  assert.deepEqual(summarizeStatistics([]),
    {count: 0, doseCg: 0, doseCount: 0, doseG: 0,
      yieldCount: 0, averageYieldG: null});
  assert.equal(summarizeStatistics([unknown]).doseG, null);
  console.log("PASS Berlin statistics boundaries, missing values, and measured zero yield");

  const rows = [
    normalizeStatisticsShot(makeStatisticsItem("week-1", 1, 0, "pinoro", 19, 3800)),
    normalizeStatisticsShot(makeStatisticsItem("week-2", 3, 0, "morning", 18, 3600)),
    normalizeStatisticsShot(makeStatisticsItem("week-3", 11, 0, "decaf", 16, 3300)),
    normalizeStatisticsShot(makeStatisticsItem("week-4", 21, 0, "morning", 18, 3500)),
  ];
  const bins = groupStatistics(rows, range, "week");
  assert.deepEqual(bins.map(bin => bin.label),
    ["1 Nov", "2–8", "9–15", "16–21"]);
  assert.deepEqual(bins.map(bin => bin.summary.count), [1, 1, 1, 1]);
}

async function testShotStatisticsConsumer() {
  const nowMs = {value: Date.UTC(2026, 10, 21, 22)};
  const rows = [
    makeStatisticsItem("nov-1", 1, 0, "pinoro", 19, 0),
    ...Array.from({length: 5}, (_, index) =>
      makeStatisticsItem("early-" + index, 6 + index, index + 1,
        index % 2 ? "morning" : "decaf", index === 3 ? null : 18,
        index === 2 ? null : 3600)),
    ...Array.from({length: 3}, (_, index) =>
      makeStatisticsItem("today-" + index, 21, index + 20,
        ["pinoro", "morning", "pinoro"][index],
        [18, 19, 19][index], [0, null, 4200][index])),
  ];
  const calls = [];
  const document = new FakeDocument();
  document.getElementById("shots-view").hidden = false;
  document.getElementById("shot-statistics-pane").hidden = false;
  const state = {shotHistory: {subview: "statistics"}, shotStatistics: {
    items: [], loaded: false, loading: false, error: "", sequence: 0,
    snapshotRowid: null, cacheFromUtcUs: null, cacheToUtcUs: null,
    lastUpdatedMs: null, pendingRefresh: false, period: "month",
    grain: "week", measure: "count", recipeId: "all", chartBack: 0,
    selectedBucket: null, tablePage: 0, dayKey: null, monthKey: null,
  }};
  const controller = {connected: true};
  const routes = [];
  const operations = createConnectionOperations({
    api: async path => {
      routes.push(path);
      const query = new URL(path, "http://controller").searchParams;
      const from = Number(query.get("from_utc_us"));
      const to = Number(query.get("to_utc_us"));
      const beforeStart = query.has("before_start_utc_us") ?
        Number(query.get("before_start_utc_us")) : null;
      const beforeId = query.get("before_id");
      const limit = Number(query.get("limit"));
      let eligible = rows.filter(row =>
        row.start_utc_us >= from && row.start_utc_us < to);
      if (beforeStart !== null) {
        eligible = eligible.filter(row =>
          row.start_utc_us < beforeStart ||
          row.start_utc_us === beforeStart && row.id < beforeId);
      }
      eligible.sort((a, b) =>
        b.start_utc_us - a.start_utc_us || b.id.localeCompare(a.id));
      const items = eligible.slice(0, limit);
      const last = items[items.length - 1];
      return {value: {snapshot_rowid: 77, items,
        next_cursor: eligible.length > limit && last ?
          {start_utc_us: last.start_utc_us, id: last.id} : null}};
    },
    byId: id => document.getElementById(id), controller, document,
    loadMachinePower: () => {}, loadWakeStatus: () => {}, logState: {},
    monotonicNow: () => nowMs.value, pollState: () => {}, renderState: () => {},
    setInterval: () => 1, setStatus: () => {}, setTimeout: () => 1,
  });
  const view = createShotStatistics({
    byId: id => document.getElementById(id), controller, document,
    shotState: state, now: () => nowMs.value,
    setTimeout: () => 1, clearTimeout: () => {},
    runShotOperation: operations.runShotOperation,
  });

  await view.enter();
  assert.equal(state.shotStatistics.loaded, true);
  assert.equal(state.shotStatistics.items.length, 9);
  assert.equal(routes.length, 2);
  const firstRequest = new URL(routes[0], "http://controller").searchParams;
  const continuation = new URL(routes[1], "http://controller").searchParams;
  const monthRange = statisticsPeriodRange("month", nowMs.value);
  assert.equal(firstRequest.get("from_utc_us"),
    String(monthRange.monthStartUtcUs),
    "initial load covers the selected month and its Today/month headlines");
  assert.equal(firstRequest.get("to_utc_us"), String(monthRange.toUtcUs));
  assert.equal(firstRequest.get("snapshot_rowid"), null);
  assert.equal(continuation.get("snapshot_rowid"), "77");
  assert.ok(continuation.has("before_start_utc_us"));
  assert.ok(continuation.has("before_id"));
  assert.equal(document.getElementById("shot-statistics-today-count").textContent,
    "3 shots");
  assert.equal(document.getElementById("shot-statistics-today-dose").textContent,
    "~56 g coffee");
  assert.equal(document.getElementById("shot-statistics-month-count").textContent,
    "9 shots");
  assert.equal(document.getElementById("shot-statistics-month-coverage").textContent,
    "8/9 doses known");
  assert.equal(document.getElementById("shot-statistics-today-coverage").textContent,
    "3/3 doses known");
  assert.equal(document.getElementById("shot-statistics-chart").children.length, 4);

  const callsBeforeFilter = routes.length;
  const recipe = document.getElementById("shot-statistics-recipe");
  recipe.value = "pinoro";
  recipe.dispatch("change");
  assert.equal(routes.length, callsBeforeFilter,
    "recipe filtering stays in the bounded in-memory window");
  assert.equal(document.getElementById("shot-statistics-today-count").textContent,
    "2 shots");
  const monthCountBeforeRange = document.getElementById(
    "shot-statistics-month-count").textContent;
  const period = document.getElementById("shot-statistics-period");
  period.value = "year";
  await period.dispatch("change");
  assert.equal(routes.length, callsBeforeFilter + 1,
    "extending the range fetches only the missing older interval");
  const extension = new URL(routes[routes.length - 1],
    "http://controller").searchParams;
  assert.equal(extension.get("from_utc_us"),
    String(statisticsPeriodRange("year", nowMs.value).fromUtcUs));
  assert.equal(extension.get("to_utc_us"), String(monthRange.monthStartUtcUs));
  period.value = "today";
  await period.dispatch("change");
  assert.equal(document.getElementById("shot-statistics-month-count").textContent,
    monthCountBeforeRange, "chart range does not change the month summary");
  assert.equal(document.getElementById("shot-statistics-chart").children.length, 1);

  recipe.value = "all";
  recipe.dispatch("change");
  period.value = "month";
  await period.dispatch("change");
  document.getElementById("shot-statistics-chart").children[0].dispatch("click");
  const detailRows = document.getElementById("shot-statistics-table-body").children;
  assert.equal(detailRows.length, 1);
  assert.equal(detailRows[0].children[2].textContent, "19 g");
  assert.equal(detailRows[0].children[3].textContent, "0 g",
    "a measured zero yield remains distinct from unavailable yield");
  document.getElementById("shot-statistics-detail-back").dispatch("click");

  rows.push(makeStatisticsItem("today-late", 21, 40, "morning", 18, null));
  await view.shotCompleted();
  assert.equal(document.getElementById("shot-statistics-today-count").textContent,
    "4 shots");
  assert.equal(document.getElementById("shot-statistics-month-count").textContent,
    "10 shots");

  nowMs.value = Date.UTC(2026, 10, 21, 23, 5);
  await view.onVisibilityChanged();
  assert.equal(document.getElementById("shot-statistics-today-count").textContent,
    "0 shots", "Berlin midnight rolls Today without changing the month total");
  assert.equal(document.getElementById("shot-statistics-month-count").textContent,
    "10 shots");
  const routesBeforeHiddenCompletion = routes.length;
  document.hidden = true;
  await view.shotCompleted();
  assert.equal(routes.length, routesBeforeHiddenCompletion,
    "a hidden statistics view defers the completion refresh");
  document.hidden = false;
  await view.onVisibilityChanged();
  assert.ok(routes.length > routesBeforeHiddenCompletion,
    "the visible statistics view refreshes pending completion data");
  view.leave();
  console.log("PASS statistics pages, shared filter, detail return, shot refresh, and midnight rollover");
}

async function testFlowFitDisclosure() {
  const document = new FakeDocument(), browser = makeBrowserRoot();
  browser.setInterval = () => 1;
  const byId = id => document.getElementById(id);
  const model = {runtime_id: "fit", revision: 3, available: true,
    flow_model_revision: 1, flow_model_flow_valid: true, flow_model_pressure_valid: true,
    settings: {max_pressure_mbar: 2500, delay_ms: 1000, drive_exponent: 2,
      pressure_coefficient_per_bar: Math.log(2), flow_curve_cg_s: [0,0,0,0,200,400,400,400,400,300],
      pressure_curve_mbar: Array(10).fill(3000)}};
  const shots = Array.from({length: 11}, (_, i) =>
    ({id: "shot-" + i, start_monotonic_us: 0, end_monotonic_us: 6000000, cup_onset_us: 1000000,
      normal_brew_start_us: i === 0 ? 500000 : null, bloom_end_us: i < 2 ? 500000 : null,
      recipe: i < 3 ? {target_output_g: i === 0 ? 4 : 2, target_time_s: 2, preinfusion_enabled: i < 2} : null}));
  const readings = (items) => ({items, offset: 0, next_offset: items.length, eof: true});
  const pressure = [1000, 2500, 2501, 0].map((value, i) => ({kind: "sample",
    received_us: (i + 1) * 1000000, filtered_pressure_millibar: value, pressure_valid: true,
    has_filtered_pressure: true, quality_flags: 0}));
  const scale = [0, 100, 500, 100].map((flow, i) => ({kind: "sample",
    received_us: (i + 2) * 1000000, reported_flow_cg_s: flow, quality_flags: 0}));
  scale.unshift({kind: "sample", received_us: 250000, reported_flow_cg_s: 900},
    {kind: "sample", received_us: 500000, reported_flow_cg_s: 300});
  function decision(sequence, at, flow, flags, length = 76) {
    const bytes = Buffer.alloc(length);
    bytes.writeUInt16LE(1, 0);
    bytes.writeUInt16LE(flags, 2);
    bytes.writeUInt32LE(sequence, 4);
    bytes.writeBigUInt64LE(BigInt(at), 36);
    bytes.writeInt32LE(flow, 52);
    return {sequence, version: 1, kind: 2, payload_hex: bytes.toString("hex")};
  }
  const capture = [{sequence: 0, version: 1, kind: 1},
    decision(1, 2000000, 900, 2 | 32), // Valid context without an update.
    decision(2, 2100000, 500, 64),     // Update with an invalid scale reading.
    decision(3, 3000000, 100, 2 | 64, 74),
    decision(4, 4000000, 500, 2 | 64), // Delayed pressure exceeds the limit.
    decision(5, 5000000, 123, 2 | 8 | 64),
    {sequence: 6, version: 1, kind: 4}];
  const listed = [], fetched = [], debug = [];
  let release, started;
  const reading = new Promise(resolve => { started = resolve; });
  const held = new Promise(resolve => { release = resolve; });
  const fetch = async url => {
    const {pathname, searchParams} = new URL(url, "http://controller");
    let value = {};
    if (pathname === "/v1/state") value = {runtime_id: "fit", target_flow: model, data_plane: {shot_history_revision: 1}};
    if (pathname === "/v1/auto-flow") value = model;
    if (pathname === "/v1/shots") {
      const offset = +searchParams.get("offset"), limit = +searchParams.get("limit");
      listed.push([offset, limit]);
      const items = shots.slice(offset, offset + limit);
      value = {items, offset, next_offset: offset + items.length, eof: offset + items.length >= shots.length};
    }
    if (pathname.endsWith("/recording")) {
      const id = pathname.split("/")[3];
      fetched.push(id);
      if (fetched.length === 1) { started(); await held; }
      if (id === shots[1].id) {
        assert.ok(byId("flow-target-time").chart && byId("flow-fit-absolute").chart,
          "show the first shot while the remaining recordings load");
      }
      value = {shot: shots.find(s => s.id === id), samples: readings([
        {interval_start_us: 0, interval_end_us: 6000000, pump_strength_percent: 50}]),
        scale_events: readings(scale), pressure_events: readings(shots.slice(0, 3).some(s => s.id === id) ? pressure : [])};
      if (id === shots[9].id) value.samples.eof = false;
    }
    if (pathname.endsWith("/flow-debug")) {
      const id = pathname.split("/")[3], offset = +searchParams.get("offset");
      debug.push([id, offset]);
      assert.equal(searchParams.get("limit"), "4");
      assert.equal(searchParams.get("batch"), "1");
      if (debug.length === 1) return {ok: false, status: 503, json: async () => ({error: "Shot store busy"})};
      const size = id === shots[0].id ? 32 : 4;
      const records = id === shots[1].id ? [] : capture.slice(offset, offset + size);
      value = {shot_id: id, records, offset, next_offset: offset + records.length, eof: records.length < size};
      if (id === shots[2].id && offset === 4) value.shot_id = "wrong-shot";
    }
    return {ok: true, status: 200, json: async () => value};
  };
  const app = boot(document, fetch, FakeWorker, {getItem: () => null, setItem() {}}, null, browser);
  const parent = byId("target-flow-settings"), section = byId("flow-fit-settings");
  const absolute = byId("flow-fit-absolute"), relative = byId("flow-fit-relative"), timed = byId("flow-target-time");
  await app.showView("settings");
  parent.open = true;
  await parent.dispatch("toggle");
  assert.deepEqual(listed, []);
  assert.deepEqual(debug, []);
  section.open = true;
  const opening = section.dispatch("toggle");
  await reading;
  parent.open = false;
  await parent.dispatch("toggle");
  release();
  await opening;
  assert.deepEqual(fetched, ["shot-0"]);
  assert.deepEqual(debug, []);
  assert.equal(absolute.chart, undefined);
  assert.equal(timed.chart, undefined);
  parent.open = true;
  await parent.dispatch("toggle");
  assert.deepEqual(listed.slice(-2), [[0, 8], [8, 2]]);
  assert.deepEqual(fetched.slice(1), shots.slice(0, 10).map(s => s.id));
  assert.deepEqual(debug, [["shot-0", 0], ["shot-0", 0], ["shot-1", 0], ["shot-2", 0], ["shot-2", 4]]);
  assert.deepEqual(absolute.chart.data[0][0], [0.5, 1.5, 2.25]);
  assert.deepEqual(absolute.chart.data[0][1].map(v => v === null ? null : +v.toFixed(2)), [0.23, null, 0.82]);
  assert.deepEqual(relative.chart.data[0][1].map(v => v === null ? null : +v.toFixed(1)), [18.7, null, 82.3]);
  assert.deepEqual(timed.chart.data[0], [[0, 1.5, 2.5, 3.5, 4.5], [1, -2, -1, 3, -1]]);
  assert.deepEqual(timed.chart.data[1][1], [2, -1, 0, 4, 0], "keep startup when the shot has no flow capture");
  assert.equal(timed.chart.data[2][0][0], 0.25, "without bloom the target starts at shot start, even if a capture fails");
  assert.match(byId("flow-fit-status").textContent,
    /2 scale readings at decisions reporting learner updates · 1 of 10 shots.*Could not read 1 recording.*No flow capture for 1 shot.*Could not read 1 flow capture/);
}

async function testGraphSettingsClientCoalescesAndUsesControllerReadback() {
  let server = {runtime_id: "runtime-graph", mask: 0x1f, revision: 0,
    state: "default", error: null};
  const requests = [];
  let releaseFirst;
  let staleNext = false;
  const api = async (path, options = {}) => {
    if (path === "/v1/graph-settings" && !options.method) {
      return {status: 200, value: {...server,
        job: server.job && {...server.job}}};
    }
    assert.equal(path, "/v1/graph-settings");
    const request = JSON.parse(options.body);
    requests.push(request);
    if (request.mask === 14) {
      return await new Promise(resolve => { releaseFirst = resolve; });
    }
    if (request.mask === 8) {
      server = {...server, state: "unknown", job: {
        request_id: request.request_id, state: "unknown"}};
      throw new Error("reply lost");
    }
    if (request.mask === 4 && staleNext) {
      staleNext = false;
      server = {...server, mask: 3, revision: server.revision + 1,
        state: "valid", error: null};
      const error = new Error("another browser saved first");
      error.status = 409;
      error.code = "stale_graph_settings_revision";
      throw error;
    }
    const revision = server.revision + 1;
    server = {...server, mask: request.mask, revision, state: "valid",
      error: null, job: {request_id: request.request_id, state: "completed"}};
    return {status: 200, value: {request_id: request.request_id,
      mask: request.mask, revision, state: "completed"}};
  };
  const client = createGraphSettingsClient(api, () => 1000);
  client.observe(server);
  assert.equal(client.state().mask, 0x1f, "the default shows all five series");

  const first = client.setMask(14);
  client.setMask(12);
  assert.equal(requests.length, 1,
    "a second checkbox change coalesces behind the in-flight PUT");
  assert.equal(requests[0].mask, 14);
  assert.equal(client.observe({runtime_id: "runtime-graph", mask: 0x1f,
    revision: 0, state: "pending", job: {request_id: requests[0].request_id,
      state: "running", mask: 14, expected_revision: 0}}), true,
    "same-revision job status updates remain observable");
  assert.equal(client.state().snapshot.job.state, "running");
  assert.equal(client.state().mask, 12,
    "the newer local choice survives the same-revision pending snapshot");
  releaseFirst({status: 202, value: {request_id: requests[0].request_id,
    mask: 14, state: "queued"}});
  await first;
  server = {...server, mask: 14, revision: 1, state: "valid",
    job: {request_id: requests[0].request_id, state: "completed"}};
  client.observe(server);
  assert.equal(client.state().pending.mask, 12,
    "the latest local checkbox target remains pending after the first receipt");
  const staleStateAccepted = client.observe({runtime_id: "runtime-graph",
    mask: 0x1f, revision: 0, state: "default"});
  assert.equal(staleStateAccepted, false,
    "a late same-runtime snapshot with an older revision is ignored");
  assert.equal(client.state().mask, 12);
  assert.equal(client.state().snapshot.revision, 1);
  assert.equal(client.state().pending.mask, 12,
    "a stale response cannot replace a queued checkbox choice");
  for (let attempt = 0; attempt < 20 && requests.length < 2; attempt++) {
    await new Promise(resolve => setImmediate(resolve));
  }
  assert.equal(requests.length, 2,
    "the newest mask is sent only after the first committed receipt");
  assert.equal(requests[1].mask, 12);
  assert.equal(requests[1].expected_revision, 1);
  for (let attempt = 0; attempt < 30 &&
       (client.state().busy || client.state().pending ||
        client.state().snapshot.mask !== 12); attempt++) {
    await new Promise(resolve => setImmediate(resolve));
  }
  assert.equal(client.state().snapshot.mask, 12);
  assert.equal(client.state().busy, false);

  await client.setMask(0);
  assert.equal(server.mask, 0, "zero is a persisted selection, not a default sentinel");
  assert.equal(client.state().busy, false,
    "the previous durable write has settled before testing stale revisions");
  assert.equal(client.state().snapshot.mask, 0);
  const reloaded = createGraphSettingsClient(api, () => 2000);
  await reloaded.refresh();
  assert.equal(reloaded.state().mask, 0,
    "a newly loaded browser hydrates the saved zero mask from the controller");
  staleNext = true;
  const beforeStale = requests.length;
  await client.setMask(4);
  assert.equal(requests.length, beforeStale + 2,
    "a definite stale-revision rejection refreshes and rebases one latest choice: " +
      JSON.stringify({beforeStale, requests, server, client: client.state()}));
  assert.equal(requests.at(-1).mask, 4);
  assert.equal(requests.at(-1).expected_revision, 4);
  assert.equal(server.mask, 4);
  const corrupt = createGraphSettingsClient(api, () => 3000);
  corrupt.observe({...server, mask: 0x1f, state: "corrupt",
    error: "invalid_graph_mask"});
  assert.equal(corrupt.state().mask, 0x1f,
    "corrupt storage falls back to all five series while retaining local diagnosis");
  assert.match(corrupt.state().message, /invalid_graph_mask/);
  const unknownReload = createGraphSettingsClient(api, () => 4000);
  unknownReload.observe({...server, state: "unknown",
    error: "graph_mask_outcome_unknown"});
  assert.match(unknownReload.state().message, /outcome unknown/,
    "a reloaded browser retains the controller's uncertainty diagnosis");
  const runtimeClient = createGraphSettingsClient(api, () => 5000);
  runtimeClient.observe({runtime_id: "runtime-before", mask: 0,
    revision: 5, state: "valid"});
  assert.equal(runtimeClient.observe({runtime_id: "runtime-before", mask: 0x1f,
    revision: 4, state: "valid"}), false,
    "same-runtime revision rollback is rejected");
  assert.equal(runtimeClient.observe({runtime_id: "runtime-after", mask: 3,
    revision: 0, state: "valid"}), true,
    "a new runtime may start with a lower revision");
  assert.equal(runtimeClient.state().mask, 3);

  await client.setMask(8);
  assert.equal(client.state().pending.mask, 8,
    "an unconfirmed write stays latched after a lost reply");
  const count = requests.length;
  client.observe(server);
  assert.equal(requests.length, count,
    "unknown persistence never causes an automatic retry");
  assert.match(client.state().message, /not resent/);
}

async function testTargetFlowLoadsCalibrationAfterCompactStartupPolls() {
  const compact = {available: true, runtime_id: "runtime-calibration",
    flow_model_revision: 1, settings: {enabled: true}};
  let full = {...compact, settings: {...compact.settings,
    flow_curve_cg_s: [0, 0, 0, 0, 299, 706, 931, 960, 1053, 995],
    pressure_curve_mbar: [887, 655, 439, 1331, 1251, 1110, 830,
      4934, 11170, 11193]}};
  let reads = 0;
  const client = createTargetFlowClient(async route => {
    assert.equal(route, "/v1/auto-flow");
    reads += 1;
    return {value: full};
  }, "browser-calibration");
  // On the monitor view, repeated compact polls precede opening settings.
  client.observe(compact);
  client.observe(compact);
  assert.equal(client.needsModelRefresh(), true,
    "omitted calibration tables must remain unknown after repeated polls");
  assert.equal(client.state().modelRefreshNeeded, true);
  assert.equal(client.state().snapshot.settings.flow_curve_cg_s, undefined);
  await client.refresh();
  client.observe(compact);
  assert.deepEqual(client.state().snapshot.settings, full.settings,
    "compact polls preserve calibration fetched from the full settings endpoint");
  assert.equal(client.needsModelRefresh(), false);
  assert.equal(reads, 1);

  client.observe({...compact, flow_model_revision: 2});
  client.observe({...compact, flow_model_revision: 2});
  assert.equal(client.needsModelRefresh(), true,
    "model changes still require a full read even after another compact poll");
  full = {...full, flow_model_revision: 2, settings: {...compact.settings,
    flow_curve_cg_s: [], pressure_curve_mbar: []}};
  await client.refresh();
  client.observe({...compact, flow_model_revision: 2});
  assert.equal(client.needsModelRefresh(), false,
    "explicit empty tables from the controller are a known uncalibrated model");
  assert.equal(reads, 2);
}

async function testTargetFlowRetiresPreviousRuntimeWrite() {
  const settings = {enabled: true, delay_ms: 1000, drive_exponent: 1,
    pressure_coefficient_per_bar: 0.1, delay_learning_rate: 0.1,
    log_flow_observation_noise_sd: 0.1, learning_window_shots: 10,
    max_pressure_mbar: 9000, handoff_pressure_mbar: 4000,
    flow_curve_cg_s: [], pressure_curve_mbar: []};
  const frame = (runtime_id, revision, value = settings) => ({available: true,
    runtime_id, revision, flow_model_revision: 1, settings: {...value}, requests: []});
  let current = frame("boot-B", 12);
  const posts = [];
  let resolveOldWrite;
  const api = async (route, options) => {
    assert.equal(route, "/v1/auto-flow");
    assert.ok(options, "only the explicit settings updates should be sent");
    const request = JSON.parse(options.body);
    posts.push(request);
    if (request.runtime_id === "boot-A")
      return new Promise(resolve => { resolveOldWrite = resolve; });
    current = frame("boot-B", 13, request.settings);
    current.requests = [{request_id: request.request_id,
      client_id: request.client_id, state: "saved"}];
    return {value: current};
  };
  const client = createTargetFlowClient(api, "browser", () => 10);
  client.observe(frame("boot-A", 4));
  const oldWrite = client.apply({...settings, enabled: false});
  assert.equal(posts.length, 1);
  assert.equal(client.state().busy, true);

  client.observe(frame("boot-B", 12));
  assert.equal(client.state().pending, null,
    "a request from the previous runtime is retired as unknown");
  assert.equal(client.state().busy, false,
    "a restarted controller releases the old in-flight write gate");
  assert.equal(client.state().dirty, false,
    "the renderer can load the current runtime settings");
  assert.match(client.state().message, /outcome is unknown/i);
  assert.equal(client.needsReconcile(), false,
    "the old receipt is no longer polled");

  const nextSettings = {...current.settings, delay_ms: 1500};
  assert.equal(await client.apply(nextSettings), true,
    "an explicit new edit can save against the current runtime");
  assert.equal(posts.length, 2);
  assert.equal(posts[1].runtime_id, "boot-B");
  assert.equal(posts[1].expected_revision, 12);
  assert.equal(posts[1].settings.delay_ms, 1500);
  assert.notEqual(posts[1].request_id, posts[0].request_id);

  resolveOldWrite({value: {...frame("boot-A", 5, posts[0].settings),
    requests: [{request_id: posts[0].request_id,
      client_id: posts[0].client_id, state: "saved"}]}});
  assert.equal(await oldWrite, false,
    "a late reply cannot reclaim the retired write");
  assert.equal(client.state().snapshot.runtime_id, "boot-B");
  assert.equal(client.state().snapshot.revision, 13);
  assert.equal(client.state().snapshot.settings.delay_ms, 1500);
  assert.equal(client.state().pending, null);
  assert.equal(client.needsReconcile(), false);
  client.observe(frame("boot-A", 6));
  const acknowledgedWrite = client.apply(settings);
  const acknowledged = posts.at(-1);
  const receipt = {...frame("boot-A", 7), requests: [{
    request_id: acknowledged.request_id, client_id: acknowledged.client_id,
    state: "saved"}]};
  client.observe(receipt);
  assert.equal(client.state().pending, null);
  client.observe(frame("boot-B", 12));
  assert.equal(await client.apply(nextSettings), true,
    "a receipt arriving before its POST response cannot block the next runtime");
  resolveOldWrite({value: receipt});
  assert.equal(await acknowledgedWrite, false);
  assert.equal(client.state().snapshot.runtime_id, "boot-B");
  console.log("PASS target-flow restart retires old write and uses current revision");
}

async function testRecipeDraftRestartAndConnectionFence() {
  const {createRecipeLibrary} = await import(pathToFileURL(path.resolve(__dirname,
    "../web/app-source/recipe-library.js")).href);
  const recipe = {id: "recipe-a", revision: 5, name: "Pinoro",
    coffee_kind: "espresso", coffee_beans: "House", coffee_weight_g: 18,
    grind_number: 9, grind_letter: "E", target_time_s: 30,
    target_output_g: 40, target_temperature_c: 94,
    pump_strength_percent: 70, preinfusion_enabled: false,
    preinfusion_start_percent: 30,
    preinfusion_target_pressure_mbar: 3000, bloom_duration_s: 5,
    pressurized_bloom_duration_s: 0, is_unspecified: false};

  function makeHarness(controller, onPost = async () => {}, onRead = null) {
    const document = new FakeDocument();
    const records = new Map();
    const jobs = new Map();
    let nextJob = 1;
    const posts = [];
    const api = async (path, options) => {
      const url = new URL(path, "http://controller");
      const runtimeId = url.searchParams.get("runtime_id");
      if (options?.method === "POST") {
        const body = JSON.parse(options.body);
        posts.push(body);
        return onPost(body, {jobs, records, nextJob: () => nextJob++});
      }
      if (onRead) {
        const result = await onRead(path, {jobs, records,
          nextJob: () => nextJob++});
        if (result !== undefined) return result;
      }
      const jobMatch = /^\/v1\/recipes\/jobs\/(\d+)$/.exec(url.pathname);
      if (jobMatch) {
        const job = Number(jobMatch[1]);
        return {value: jobs.get(job) || {state: "failed", error: "missing job"}};
      }
      if (url.pathname === "/v1/recipes" && url.searchParams.has("offset")) {
        const id = nextJob++;
        jobs.set(id, {state: "completed", value: {items: records.get(runtimeId) || [], eof: true}});
        return {value: {job_id: id}};
      }
      if (url.pathname === "/v1/recipes" && url.searchParams.get("selected") === "1") {
        return {value: {recipe: (records.get(runtimeId) || [])[0] || null}};
      }
      if (url.pathname === "/v1/recipes" && url.searchParams.has("recipe_id")) {
        const id = url.searchParams.get("recipe_id");
        const revision = Number(url.searchParams.get("revision"));
        const detail = (records.get(runtimeId) || []).find(item =>
          item.id === id && item.revision === revision);
        if (!detail) {
          const error = new Error("Recipe revision was not found.");
          error.status = 404;
          throw error;
        }
        const jobId = nextJob++;
        jobs.set(jobId, {state: "completed", value: detail});
        return {value: {job_id: jobId}};
      }
      throw new Error("Unexpected recipe request: " + path);
    };
    const byId = id => document.getElementById(id);
    const library = createRecipeLibrary({api, byId, controller,
      delay: async () => {}, document, sendTaskAction: async () => {}});
    return {api, byId, controller, document, jobs, library, posts, records};
  }

  async function startNewDraft(harness, name) {
    await harness.library.enter();
    harness.byId("recipe-new").dispatch("click");
    harness.byId("recipe-new-victoria").dispatch("click");
    harness.byId("recipe-name").value = name;
    harness.byId("recipe-beans").value = "House";
    harness.byId("recipe-dose").value = "18";
  }

  const controller = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  const successful = makeHarness(controller, async (body, context) => {
    const id = body.recipe_id;
    const revision = (body.expected_revision || 0) + 1;
    const detail = {...body, id, revision, is_unspecified: false,
      profile_kind: "native"};
    delete detail.runtime_id;
    delete detail.action;
    delete detail.expected_revision;
    context.records.set(body.runtime_id, [detail]);
    const jobId = context.nextJob();
    context.jobs.set(jobId, {state: "completed", value: null});
    return {value: {job_id: jobId}};
  });
  await startNewDraft(successful, "Never submitted");
  controller.state.runtime_id = "boot-B";
  await successful.library.enter();
  assert.equal(successful.byId("recipe-save").disabled, false,
    "an unsent draft remains editable across a restart at the same controller URL");
  await successful.byId("task-recipe-form").dispatch("submit");
  assert.equal(successful.posts.length, 1,
    successful.byId("recipe-action-status").textContent);
  assert.equal(successful.posts[0].runtime_id, "boot-B",
    "the first submission binds to the current runtime");
  assert.equal(successful.posts[0].action, "create");

  const uncertainController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  const uncertain = makeHarness(uncertainController, async (_body) => {
    throw new Error("lost response");
  });
  await startNewDraft(uncertain, "Submitted once");
  await uncertain.byId("task-recipe-form").dispatch("submit");
  assert.equal(uncertain.posts.length, 1);
  uncertainController.state.runtime_id = "boot-B";
  await uncertain.library.enter();
  assert.equal(uncertain.byId("recipe-save").disabled, true,
    "an uncertain submitted job remains pinned to its original runtime");
  await uncertain.byId("task-recipe-form").dispatch("submit");
  assert.equal(uncertain.posts.length, 1,
    "a previous-runtime job is never resubmitted to the restarted controller");
  assert.match(uncertain.byId("recipe-action-status").textContent,
    /previous controller runtime/i);

  const switchingController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  const switching = makeHarness(switchingController);
  await startNewDraft(switching, "Machine choice");
  switchingController.connection.url = "http://machine-b";
  switchingController.state.runtime_id = "boot-C";
  await switching.library.enter();
  assert.equal(switching.byId("recipe-save").disabled, true,
    "an unsent draft does not follow an explicit machine switch");
  await switching.byId("task-recipe-form").dispatch("submit");
  assert.equal(switching.posts.length, 0);
  assert.match(switching.byId("recipe-action-status").textContent,
    /selected controller changed/i);

  const editedController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  const edited = makeHarness(editedController, async (_body) => {
    const error = new Error("Persisted recipe revision changed.");
    error.status = 409;
    error.code = "recipe_revision_conflict";
    throw error;
  });
  edited.records.set("boot-A", [recipe]);
  edited.records.set("boot-B", [{...recipe, revision: 6, name: "Changed elsewhere"}]);
  await edited.library.enter();
  edited.byId("recipe-edit").dispatch("click");
  edited.byId("recipe-name").value = "Local edit";
  editedController.state.runtime_id = "boot-B";
  await edited.library.enter();
  assert.equal(edited.byId("recipe-save").disabled, false);
  await edited.byId("task-recipe-form").dispatch("submit");
  assert.equal(edited.posts.length, 1);
  assert.equal(edited.posts[0].runtime_id, "boot-B");
  assert.equal(edited.posts[0].action, "revise");
  assert.equal(edited.posts[0].expected_revision, 5,
    "the restarted save keeps the persisted revision CAS from the edited recipe");

  const recipeApiError = (message, status, code) =>
    Object.assign(new Error(message), {status, code});
  const admittedController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  let admittedJobId = null;
  const admitted = makeHarness(admittedController, async (_body, context) => {
    admittedJobId = context.nextJob();
    context.jobs.set(admittedJobId, {state: "completed", value: null});
    return {value: {job_id: admittedJobId}};
  }, async path => {
    const url = new URL(path, "http://controller");
    if (admittedJobId !== null &&
        url.pathname === "/v1/recipes/jobs/" + admittedJobId &&
        url.searchParams.get("runtime_id") === "boot-A")
      throw recipeApiError("request targets another runtime", 409, "stale_runtime");
    return undefined;
  });
  await startNewDraft(admitted, "Accepted once");
  await admitted.byId("task-recipe-form").dispatch("submit");
  assert.equal(admitted.posts.length, 1);
  assert.equal(admitted.byId("recipe-save").textContent, "Check save",
    "a 202 remains an admitted, inspect-only submission after stale_runtime");
  admittedController.state.runtime_id = "boot-B";
  await admitted.library.enter();
  assert.equal(admitted.byId("recipe-name").value, "Accepted once",
    "entering B preserves the submitted draft contents alongside B's library");
  assert.equal(admitted.byId("recipe-save").disabled, true,
    "reboot keeps the admitted A job pinned instead of offering a B save");
  await admitted.byId("task-recipe-form").dispatch("submit");
  assert.equal(admitted.posts.length, 1,
    "a second user action cannot create the admitted recipe on B");
  assert.equal(admitted.posts[0].runtime_id, "boot-A");

  const detailController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  let detailJobId = null, failDetailRead = true;
  const detailReads = [], polledJobIds = [];
  const detailRetry = makeHarness(detailController, async (body, context) => {
    const detail = {...body, id: body.recipe_id, revision: 1,
      is_unspecified: false, profile_kind: "native"};
    delete detail.runtime_id;
    delete detail.action;
    delete detail.expected_revision;
    context.records.set(body.runtime_id, [detail]);
    detailJobId = context.nextJob();
    context.jobs.set(detailJobId, {state: "completed", value: null});
    return {value: {job_id: detailJobId}};
  }, async path => {
    const url = new URL(path, "http://controller");
    const jobMatch = /^\/v1\/recipes\/jobs\/(\d+)$/.exec(url.pathname);
    if (jobMatch && Number(jobMatch[1]) === detailJobId)
      polledJobIds.push(Number(jobMatch[1]));
    if (url.pathname === "/v1/recipes" && url.searchParams.has("recipe_id")) {
      detailReads.push(path);
      if (failDetailRead) {
        failDetailRead = false;
        throw recipeApiError("saved detail read failed", 409, "stale_runtime");
      }
    }
    return undefined;
  });
  await startNewDraft(detailRetry, "Detail read retry");
  await detailRetry.byId("task-recipe-form").dispatch("submit");
  assert.equal(detailRetry.posts.length, 1);
  assert.equal(detailRetry.byId("recipe-save").textContent, "Check save",
    "a post-admission detail read failure keeps Check save");
  assert.equal(detailRetry.byId("recipe-save").disabled, false,
    "same-runtime Check save remains available");
  await detailRetry.byId("task-recipe-form").dispatch("submit");
  assert.equal(detailRetry.posts.length, 1,
    "Check save polls and reads the accepted job without another POST");
  assert.deepEqual(polledJobIds, [detailJobId, detailJobId],
    "each Check save inspects the original admitted job id");
  assert.equal(detailReads.length, 2);

  const evicted = makeHarness(detailController, async (body, context) => {
    context.records.set(body.runtime_id, [{...body, id: body.recipe_id, revision: 1}]);
    return {value: {job_id: 731}};
  }, async path => {
    if (path.startsWith("/v1/recipes/jobs/731?"))
      throw recipeApiError("unknown job id", 503, "job_lookup_failed");
  });
  await startNewDraft(evicted, "Committed before receipt expired");
  await evicted.byId("task-recipe-form").dispatch("submit");
  assert.equal(evicted.posts.length, 1);
  assert.match(evicted.byId("recipe-action-status").textContent, /Saved · v1/,
    "the stored revision can confirm an admitted write after its job expires");

  const conflicted = makeHarness(detailController, async (body, context) => {
    context.records.set(body.runtime_id, [{...body, id: body.recipe_id,
      revision: 1, name: "Other writer"}]);
    throw new Error("response lost");
  });
  await startNewDraft(conflicted, "My draft");
  await conflicted.byId("task-recipe-form").dispatch("submit");
  assert.match(conflicted.byId("recipe-action-status").textContent, /Another edit/);
  assert.equal(conflicted.byId("recipe-save").textContent, "Save recipe",
    "a different writer's immutable revision resolves the pending check");

  const failedController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  const failedJob = makeHarness(failedController, async (_body, context) => {
    const jobId = context.nextJob();
    context.jobs.set(jobId, {state: "failed", error: {message: "write failed"}});
    return {value: {job_id: jobId}};
  });
  await startNewDraft(failedJob, "Definitive failure");
  await failedJob.byId("task-recipe-form").dispatch("submit");
  assert.equal(failedJob.byId("recipe-save").disabled, false,
    "a definitive write-job failure releases the editor for an explicit new save");
  await failedJob.byId("task-recipe-form").dispatch("submit");
  assert.equal(failedJob.posts.length, 2);

  const rejectedController = {connected: true, state: {runtime_id: "boot-A"},
    connection: {url: "http://machine-a"}};
  let postAttempt = 0;
  const rejected = makeHarness(rejectedController, async (_body, context) => {
    postAttempt++;
    if (postAttempt === 1)
      throw recipeApiError("Recipe name already exists.", 409, "recipe_name_conflict");
    const jobId = context.nextJob();
    context.jobs.set(jobId, {state: "failed", error: {message: "stop after admission"}});
    return {value: {job_id: jobId}};
  });
  await startNewDraft(rejected, "Rejected once");
  await rejected.byId("task-recipe-form").dispatch("submit");
  assert.equal(rejected.byId("recipe-save").disabled, false,
    "an explicit POST admission rejection keeps the draft editable");
  rejected.byId("recipe-name").value = "Corrected name";
  await rejected.byId("task-recipe-form").dispatch("submit");
  assert.equal(rejected.posts.length, 2);
  assert.equal(rejected.posts[1].name, "Corrected name");
  console.log("PASS recipe restart, admission lifecycle, and persisted revision CAS");
}

async function testRecipeLibraryFencesRuntimeReads() {
  const {createRecipeLibrary} = await import(pathToFileURL(path.resolve(__dirname,
    "../web/app-source/recipe-library.js")).href);
  const document = new FakeDocument();
  const controller = {connected: true, state: {runtime_id: "runtime-A"},
    connection: {url: "http://machine"}};
  const recipeA = {id: "recipe-a", revision: 1, name: "Recipe A",
    is_unspecified: false};
  const recipeB = {id: "recipe-b", revision: 1, name: "Recipe B",
    is_unspecified: false};
  const selectedA = {id: "selected-a", revision: 2, name: "Selected A"};
  const selectedB = {id: "selected-b", revision: 3, name: "Selected B"};
  const jobs = new Map();
  let nextJob = 1, deferListA = true, deferSelectionA = false;
  let resolveListA, resolveSelectionA, listAStarted, selectionAStarted;
  const oldList = new Promise(resolve => { resolveListA = resolve; });
  let oldSelection = null;
  const startedListA = new Promise(resolve => { listAStarted = resolve; });
  const startedSelectionA = new Promise(resolve => { selectionAStarted = resolve; });
  const api = async path => {
    const url = new URL(path, "http://controller");
    const runtimeId = url.searchParams.get("runtime_id");
    if (url.pathname === "/v1/recipes" && url.searchParams.has("offset")) {
      const jobId = nextJob++;
      jobs.set(jobId, runtimeId === "runtime-A" && deferListA ? oldList :
        Promise.resolve({value: {state: "completed", value: {items:
          [runtimeId === "runtime-A" ? recipeA : recipeB], eof: true}}}));
      return {value: {job_id: jobId}};
    }
    const jobMatch = /^\/v1\/recipes\/jobs\/(\d+)$/.exec(url.pathname);
    if (jobMatch) {
      if (runtimeId === "runtime-A" && deferListA) listAStarted();
      return await jobs.get(Number(jobMatch[1]));
    }
    if (url.pathname === "/v1/recipes" && url.searchParams.get("selected") === "1") {
      if (runtimeId === "runtime-A" && deferSelectionA) {
        selectionAStarted();
        return await oldSelection;
      }
      return {value: {recipe: runtimeId === "runtime-A" ? selectedA : selectedB}};
    }
    throw new Error("Unexpected recipe request: " + path);
  };
  const byId = id => document.getElementById(id);
  const library = createRecipeLibrary({api, byId, controller,
    delay: async () => {}, document, sendTaskAction: async () => {}});
  byId("recipe-new").dispatch("click");
  byId("recipe-new-victoria").dispatch("click");

  const enterA = library.enter();
  await startedListA;
  controller.state.runtime_id = "runtime-B";
  await library.enter();
  const itemIds = () => byId("recipe-library-entries").children.map(item => item.id);
  assert.deepEqual(itemIds(), ["recipe-library-recipe-b"],
    "entering B starts and displays B's page while A's page is still loading");
  assert.match(byId("recipe-selection").textContent, /Selected B/);
  resolveListA({value: {state: "completed", value: {items: [recipeA], eof: true}}});
  await enterA;
  assert.deepEqual(itemIds(), ["recipe-library-recipe-b"],
    "a late A page cannot replace B's recipe list");
  assert.match(byId("recipe-selection").textContent, /Selected B/);

  deferListA = false;
  deferSelectionA = true;
  oldSelection = new Promise(resolve => { resolveSelectionA = resolve; });
  controller.state.runtime_id = "runtime-A";
  const enterASelection = library.enter();
  await startedSelectionA;
  controller.state.runtime_id = "runtime-B";
  await library.enter();
  assert.match(byId("recipe-selection").textContent, /Selected B/);
  resolveSelectionA({value: {recipe: selectedA}});
  await enterASelection;
  assert.match(byId("recipe-selection").textContent, /Selected B/,
    "a stale A selection response cannot paint over B");
  console.log("PASS recipe list and selection reads remain scoped to the current runtime");
}

async function testDisplayRotationClientReconcilesAndRetriesSameRequest() {
  let server = {runtime_id: "runtime-display", rotation: 1, revision: 4,
    state: "valid", apply_state: "applied", applied_rotation: 1,
    display_geometry: {rotation: 1, width: 320, height: 240,
      generation: 3, pending: false, error: 0}};
  const requests = [];
  let getCount = 0;
  const api = async (path, options = {}) => {
    assert.equal(path, "/v1/display/settings");
    if (!options.method) {
      getCount++;
      return {status: 200, value: {...server,
        job: server.job && {...server.job}}};
    }
    const request = JSON.parse(options.body);
    requests.push(request);
    if (requests.length === 1) throw new Error("reply lost after write");
    server = {runtime_id: "runtime-display", rotation: request.rotation,
      revision: 5, state: "valid", apply_state: "queued",
      applied_rotation: 0,
      display_geometry: {rotation: 0, width: 240, height: 320,
        generation: 4, pending: false, error: 0},
      job: {request_id: request.request_id, state: "completed",
        apply_state: "queued"}};
    return {status: 200, value: {request_id: request.request_id,
      rotation: request.rotation, revision: 5, state: "completed",
      apply_state: "queued"}};
  };
  const client = createDisplayRotationClient(api, () => 1234);
  assert.equal(await client.refresh(), true);
  assert.equal(client.state().draft, 1);
  assert.equal(client.setRotation(0), true);
  assert.equal(client.setRotation(true), false);
  await client.submit();
  assert.equal(requests.length, 1,
    "an uncertain write is reconciled without automatic replay");
  assert.equal(client.state().pending.uncertain, true);
  await client.retry();
  assert.equal(requests.length, 2,
    "the explicit retry resends the original operation once");
  assert.deepEqual(requests[1], requests[0],
    "retry preserves request ID, runtime, revision and orientation");
  assert.equal(client.state().pending, null);
  assert.equal(client.state().draft, 0);
  assert.equal(client.state().snapshot.display_geometry.rotation, 0);
  assert.match(client.state().message, /saved/i);
  assert.ok(getCount >= 3, "uncertain writes are reconciled by a read");
}

async function testBootKeepsRawSettingsTextAcrossPollsAndSave() {
  const document = new FakeDocument();
  document.getElementById("sound-muted").type = "checkbox";
  document.getElementById("sound-volume").type = "range";
  document.getElementById("display-idle-sleep").type = "checkbox";
  document.getElementById("display-sleep-schedule").type = "checkbox";
  document.getElementById("display-sleep-start").type = "time";
  document.getElementById("display-sleep-end").type = "time";
  const fields = Object.fromEntries(BREW_SETTING_FIELDS.map(field => [field.key,
    field.key === "target_temperature_c" ? 94 : field.key === "kp" ? 0.2 :
      field.key === "ki" ? 0.07 : field.key === "kd" ? 12 :
      field.key === "b_f" ? 30 : field.key === "e_c" ? 10 :
      field.key === "f01" ? 1 : field.key === "f02_s" ? 20 :
      field.key === "flow_ml_s" ? 2 : field.key === "steam_target_c" ? 140 :
      field.key === "steam_kp" ? 0.2 : field.key === "steam_ki" ? 0.07 :
      field.key === "steam_kd" ? 12 : field.key === "preheat_kp" ? 0.2 :
      field.key === "preheat_ki" ? 0.07 : field.key === "preheat_kd" ? 12 :
      field.key === "sound_volume" ? 80 :
      field.key === "sound_muted" ? 0 :
      field.key === "display_sleep_start_minute" ? 1320 :
      field.key === "display_sleep_end_minute" ? 420 : 1]));
  let config = {runtime_id: "runtime-dom", revision: 1, enabled: false,
    steam_enabled: false, preheat_enabled: false,
    available: true, active: false, phase: "disabled", reason: "disabled",
    brew_override_active: false, preheat_override_active: false,
    preheat_target_temperature_c: 0, preheat_pid_demand: 0,
    settings: {...fields}, target_temperature_c: 94,
    brew_reference_temperature_c: 94, boiler_target_temperature_c: 104,
    sensor_temperature_c: 100, sample_age_ms: 0, estimated_flow_ml_s: 0,
    heater_demand: 0,
    active_thermal_model: {source: "learned", heater_gain_c_s: 0.91,
      heater_delay_ms: 18000, loading: false, horizon_latched: true},
    temperature_learning: {thermal_model: {fit_reason: "accepted",
      fit_sample_count: 80, fit_shot_id: "shot-1"}}};
  const puts = [];
  const requestPaths = [];
  const pumpPuts = [];
  const capturePuts = [];
  const flowCapturePuts = [];
  let captureEnabled = false;
  let flowCaptureEnabled = false;
  let pumpStatus = {idle_generation: 7, worker_available: true,
    shot_active: false, idle_request_valid: false, idle_apply_pending: false,
    active_override: false, set_ack_uncertain: false, recovery_pending: false,
    selected_interface_mode: "uart", interface_selection_persisted: true,
    interface_transition_pending: false, interface_mode: "uart",
    interface_connected: true, interface_error: null, readiness: "ready"};
  let failConfigGet = false;
  let failConfigGetAfterPut = false;
  let failHealth = false;
  let healthAuthorization = "not-requested";
  let pendingConfigJob = false;
  const response = (value, status = 200) => ({ok: status >= 200 && status < 300,
    status, json: async () => value});
  const fetchImpl = async (url, options = {}) => {
    const pathname = new URL(url, "http://controller").pathname;
    requestPaths.push(pathname);
    if (pathname === "/v1/uart-capture") {
      if (options.method === "PUT") {
        capturePuts.push(JSON.parse(options.body));
        captureEnabled = capturePuts.at(-1).enabled;
      }
      return response({enabled: captureEnabled, error: null});
    }
    if (pathname === "/v1/flow-debug-capture") {
      if (options.method === "PUT") {
        flowCapturePuts.push(JSON.parse(options.body));
        flowCaptureEnabled = flowCapturePuts.at(-1).enabled;
      }
      return response({enabled: flowCaptureEnabled, error: null,
        storage_error: null, decision_capacity: 640, command_capacity: 640,
        dropped_shots: 0, dropped_decisions: 0, dropped_commands: 0,
        storage_errors: 0});
    }
    if (pathname === "/v1/pump-interface" && options.method === "PUT") {
      pumpPuts.push(JSON.parse(options.body));
      pumpStatus = {...pumpStatus, interface_transition_pending: true};
      return response({accepted: true}, 202);
    }
    if (pathname === "/v1/pump-interface")
      return response({status: {...pumpStatus}});
    if (pathname === "/v1/state") return response({firmware_version: "test",
      machine: {sample_age_ms: 0, temperature_c: 100, target_temperature_c: 94,
        effective_target_temperature_c: 94, steam_mode: false,
        steam_mode_known: true, timer_state: "ready", heater_percent: 0,
        temperature_graph_60s: [], heater_graph_60s: []},
      transport: {state: "ready", generated_command_available: true}, data_plane: {
        display_awake: 1, display_power_reason: "uart",
        display_sleep_transitions: 2, display_wake_transitions: 2,
        display_last_sleep_us: 1000, display_last_sleep_uart_age_ms: 31000,
        display_manual_wakes: 3}});
    if (pathname === "/v1/health") {
      const headers = options.headers || {};
      healthAuthorization = Object.prototype.hasOwnProperty.call(headers, "Authorization") ?
        headers.Authorization : null;
      return failHealth ?
        {ok: false, status: 503, json: async () => ({error: "monitoring unavailable"})} :
        response({transport: {rx_bytes_lcc_to_gicar: 12, rx_bytes_gicar_to_lcc: 34},
          data_plane: {display_awake: 1, display_power_reason: "uart",
            display_sleep_transitions: 2, display_wake_transitions: 2,
            display_last_sleep_us: 1000, display_last_sleep_uart_age_ms: 31000,
            display_manual_wakes: 3}});
    }
    if (pathname === "/v1/config" && options.method === "PUT") {
      const request = JSON.parse(options.body);
      puts.push(request);
      if (Object.keys(request.settings).length) {
        config = {...config, settings: {...request.settings},
          revision: config.revision + 1,
          enabled: request.enabled === undefined ? config.enabled : request.enabled,
          steam_enabled: request.steam_enabled === undefined ?
            config.steam_enabled : request.steam_enabled,
          preheat_enabled: request.preheat_enabled === undefined ?
            config.preheat_enabled : request.preheat_enabled};
      } else if (request.enabled === false) config = {...config, enabled: false};
      else if (request.steam_enabled === false)
        config = {...config, steam_enabled: false};
      else if (request.preheat_enabled === false)
        config = {...config, preheat_enabled: false};
      if (failConfigGetAfterPut) failConfigGet = true;
      if (pendingConfigJob) return response({state: "queued", config_job_id: 42,
        request_id: request.request_id, revision: config.revision});
      return response({state: "completed", request_id: request.request_id,
        config_job_id: null, revision: config.revision, enabled: config.enabled,
        steam_enabled: config.steam_enabled,
        preheat_enabled: config.preheat_enabled});
    }
    if (pathname === "/v1/config") {
      if (failConfigGet) return {ok: false, status: 400,
        json: async () => ({error: "invalid request"})};
      return response({...config, settings: {...config.settings}});
    }
    if (pathname === "/v1/config/jobs/42") return response({state: "completed",
      revision: config.revision});
    if (pathname === "/v1/logs") return response({files: []});
    throw new Error("Unexpected browser test request: " + pathname);
  };
  const storage = {getItem: () => null, setItem: () => {}};
  const oldSetInterval = global.setInterval;
  let now = 1000;
  global.setInterval = () => 1;
  try {
    const app = boot(document, fetchImpl, FakeWorker, storage,
      {monotonicNow: () => now});
    for (let attempt = 0; attempt < 20 && !requestPaths.includes("/v1/logs"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.ok(requestPaths.includes("/v1/logs"),
      "boot completes the real connect flow: " +
        document.getElementById("connection-status").textContent +
        " · requests " + requestPaths.join(", "));
    assert.equal(requestPaths.filter(path => path === "/v1/health").length, 0,
      "opening the default Monitor view does not fetch diagnostics");
    assert.equal(requestPaths.filter(path => path === "/v1/config").length, 0,
      "static settings are not fetched during live polling");
    assert.match(document.getElementById("health-status").textContent, /Not loaded/);
    await document.getElementById("refresh-health").dispatch("click");
    assert.equal(requestPaths.filter(path => path === "/v1/health").length, 1,
      "the explicit refresh button fetches monitoring");
    assert.equal(healthAuthorization, null,
      "the board-hosted browser can refresh the public read-only monitor route without a token");
    const healthRows = document.getElementById("health-grid").children;
    const healthValue = label => {
      const index = healthRows.findIndex(item => item.textContent === label);
      assert.ok(index >= 0, "health row exists: " + label);
      return healthRows[index + 1].textContent;
    };
    assert.equal(healthValue("Display"), "awake · uart");
    assert.equal(healthValue("Display sleep / wake transitions"), "2 / 2");
    assert.equal(healthValue("Machine signal age at last display sleep"), "31000 ms");
    assert.equal(healthValue("Display manual wakes"), 3);
    assert.match(document.getElementById("health-status").textContent,
      /Monitoring updated just now/);
    now += 16000;
    await app.pollState();
    assert.match(document.getElementById("health-status").textContent,
      /Monitoring is stale/);
    failHealth = true;
    await document.getElementById("refresh-health").dispatch("click");
    assert.match(document.getElementById("health-status").textContent,
      /Refresh failed · showing stale data: monitoring unavailable/);
    failHealth = false;
    await app.showView("settings");
    const captureCheckbox = document.getElementById("uart-capture-enabled");
    assert.equal(captureCheckbox.checked, false);
    captureCheckbox.checked = true;
    await app.submitUartCapture();
    assert.deepEqual(capturePuts.at(-1), {enabled: true});
    captureCheckbox.checked = false;
    await app.submitUartCapture();
    assert.deepEqual(capturePuts.at(-1), {enabled: false});
    const flowCaptureCheckbox = document.getElementById("flow-debug-capture-enabled");
    assert.equal(flowCaptureCheckbox.checked, false);
    flowCaptureCheckbox.checked = true;
    await app.submitFlowDebugCapture();
    assert.deepEqual(flowCapturePuts.at(-1), {enabled: true});
    assert.equal(document.getElementById("pump-interface-selected").textContent,
      "UART", "settings show the persisted selection separately from active mode");
    assert.equal(document.getElementById("pump-interface-active").textContent,
      "UART · responding");
    const pumpMode = document.getElementById("pump-interface-mode");
    pumpMode.value = "i2c";
    pumpMode.dispatch("change");
    assert.equal(document.getElementById("pump-interface-save").disabled, false,
      "an idle mode draft enables the bounded selection request");
    await app.submitPumpInterface({preventDefault() {}});
    assert.deepEqual(pumpPuts, [{mode: "i2c", expected_idle_generation: 7}]);
    assert.match(document.getElementById("pump-interface-status").textContent,
      /Switching interfaces/);
    assert.equal(pumpMode.value, "i2c",
      "renders keep the requested mode visible while the owner switches");
    pumpStatus = {...pumpStatus, selected_interface_mode: "i2c",
      interface_transition_pending: false, interface_mode: "i2c",
      interface_connected: true, readiness: "waiting"};
    await app.refreshPumpInterface();
    assert.equal(document.getElementById("pump-interface-selected").textContent,
      "I²C");
    assert.equal(document.getElementById("pump-interface-active").textContent,
      "I²C · responding");
    const settingsHtml = fs.readFileSync(path.join(__dirname,
      "../web/index.html"), "utf8");
    assert.match(settingsHtml, /<details id="brew-temperature-settings"[^>]*>/,
      "brew temperature settings use native collapsible summary semantics");
    assert.match(settingsHtml, /<details id="steam-temperature-settings"[^>]*>/,
      "steam temperature settings have their own collapsible section");
    assert.match(settingsHtml, /<details id="preheat-temperature-settings"[^>]*>/,
      "preheat settings have their own collapsible section");
    for (const field of BREW_SETTING_FIELDS) {
      if (field.inputId) continue;
      const group = document.getElementById(field.key.startsWith("steam_") ?
        "steam-settings-fields" : field.key.startsWith("preheat_") ?
          "preheat-settings-fields" : "brew-settings-fields");
      assert.ok(group.children.some(row => row.children.includes(
        document.getElementById("brew-setting-" + field.key))),
      field.label + " is rendered in its own override section");
    }
    config = {...config, enabled: false, steam_enabled: true,
      preheat_enabled: true};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("brew-runtime-control").textContent,
      "Disabled");
    assert.equal(document.getElementById("steam-runtime-control").textContent,
      "Enabled", "steam enablement has its own status");
    assert.equal(document.getElementById("preheat-runtime-control").textContent,
      "Enabled", "preheat enablement has its own status");
    config = {...config, active: true, steam_override_active: true};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("brew-runtime-control").textContent,
      "Disabled", "steam activity does not mark brew control active");
    assert.equal(document.getElementById("steam-runtime-control").textContent,
      "Active");
    config = {...config, active: true, steam_override_active: false,
      preheat_override_active: true, preheat_target_temperature_c: 103.0,
      preheat_pid_demand: 0.25, reason: "preheat_warmup_heating"};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("brew-runtime-control").textContent,
      "Disabled", "preheat ownership does not mark brew PID active");
    assert.equal(document.getElementById("preheat-runtime-control").textContent,
      "Heating");
    config = {...config, reason: "preheat_warmup_coasting"};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("preheat-runtime-control").textContent,
      "Coasting");
    config = {...config, reason: "preheat_controlling"};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("preheat-runtime-control").textContent,
      "PID hold");
    assert.equal(document.getElementById("brew-preheat-target").textContent,
      "103.0 °C raw");
    assert.equal(document.getElementById("brew-preheat-demand").textContent,
      "25%");
    config = {...config, active: false, steam_enabled: false,
      preheat_enabled: false, steam_override_active: false,
      preheat_override_active: false};
    await app.refreshBrewSettings();
    assert.match(settingsHtml, /<details id="pump-interface-settings"[^>]*>/,
      "pump controls use native collapsible summary semantics");
    assert.match(settingsHtml, /<option value="uart">UART<\/option>/,
      "the transport selector names the protocol without duplicating wiring details");
    assert.match(settingsHtml, /<option value="i2c">I²C<\/option>/);
    assert.equal(document.getElementById("brew-boiler-reading").textContent,
      "100.0 °C", "fresh service sensor and age are rendered together");
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("brew-active-model").textContent,
      "learned · 0.910 °C/s · 18000 ms");
    assert.equal(document.getElementById("brew-model-horizon").textContent,
      "Ready · horizon latched");
    assert.equal(document.getElementById("brew-model-fit").textContent,
      "accepted · 80 samples · shot-1");
    config = {...config, active_thermal_model: {...config.active_thermal_model,
      loading: true, horizon_latched: false}};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("brew-model-horizon").textContent,
      "Loading · horizon pending");
    config = {...config, sample_age_ms: 501};
    await app.refreshBrewSettings();
    assert.equal(document.getElementById("brew-boiler-reading").textContent,
      "Waiting for fresh data",
      "fresh unrelated machine state cannot relabel a stale service sample");
    config = {...config, sample_age_ms: 0};
    await app.refreshBrewSettings();
    const input = document.getElementById("brew-setting-kp");
    const preheatKp = document.getElementById("brew-setting-preheat_kp");
    const preheatKi = document.getElementById("brew-setting-preheat_ki");
    const preheatEnabled = document.getElementById("brew-preheat-enabled");
    assert.equal(input.value, "0.2");
    assert.equal(preheatKp.step, "0.001");
    assert.equal(preheatKi.step, "0.000005");
    assert.equal(preheatKp.value, "0.200");
    assert.equal(preheatKi.value, "0.070000",
      "browser renders a nonzero preheat Ki to six decimals");
    assert.equal(document.getElementById("brew-setting-target_temperature_c").max,
      "150", "the browser settings preserve target API compatibility through 150 C");

    input.value = "";
    input.dispatch("input");
    await app.pollState();
    assert.equal(input.value, "", "a polling render preserves an intentionally cleared field");
    input.value = "0.";
    input.dispatch("input");
    await app.pollState();
    assert.equal(input.value, "0.", "a polling render preserves a partial decimal");

    await app.submitBrewSettings({preventDefault() {}});
    assert.equal(puts.length, 0, "an incomplete decimal is rejected before any mutation");
    assert.equal(input.value, "0.", "validation keeps the partial text for continued editing");

    input.value = "0.3";
    input.dispatch("input");
    preheatKp.value = "0.022";
    preheatKp.dispatch("input");
    preheatKi.value = "0.000075";
    preheatKi.dispatch("input");
    preheatEnabled.checked = true;
    preheatEnabled.dispatch("change");
    await app.submitBrewSettings({preventDefault() {}});
    assert.equal(puts.length, 1);
    assert.equal(puts[0].settings.kp, 0.3);
    assert.equal(puts[0].settings.preheat_kp, 0.022);
    assert.equal(puts[0].settings.preheat_ki, 0.000075);
    assert.equal(puts[0].preheat_enabled, true);
    assert.equal(config.preheat_enabled, true);
    assert.equal(preheatKp.value, "0.022");
    assert.equal(preheatKi.value, "0.000075");
    assert.equal(input.value, "0.3", "successful save normalizes from the saved value");

    const volume = document.getElementById("sound-volume");
    const mute = document.getElementById("sound-muted");
    assert.equal(volume.value, "80");
    assert.equal(mute.checked, false);
    volume.value = "160";
    volume.dispatch("input");
    mute.checked = true;
    mute.dispatch("change");
    assert.equal(puts.length, 1, "sound edits wait for the existing settings save");
    assert.equal(document.getElementById("sound-volume-value").textContent, "63%");
    await document.getElementById("brew-settings-form").dispatch("submit");
    assert.equal(puts.at(-1).settings.sound_volume, 160);
    assert.equal(puts.at(-1).settings.sound_muted, 1);
    assert.equal(puts.at(-1).enabled, undefined,
      "sound-only saves do not reapply brew enablement");
    assert.equal(puts.at(-1).steam_enabled, undefined,
      "sound-only saves do not reapply steam enablement");
    assert.equal(puts.at(-1).preheat_enabled, undefined,
      "sound-only saves do not reapply preheat enablement");
    await app.refreshBrewSettings();
    assert.equal(volume.value, "160");
    assert.equal(mute.checked, true);

    const sleepStart = document.getElementById("display-sleep-start");
    const sleepEnd = document.getElementById("display-sleep-end");
    assert.equal(sleepStart.value, "22:00");
    assert.equal(sleepEnd.value, "07:00");
    sleepEnd.value = "08:15";
    sleepEnd.dispatch("input");
    await document.getElementById("brew-settings-form").dispatch("submit");
    assert.equal(puts.at(-1).settings.display_sleep_start_minute, 1320);
    assert.equal(puts.at(-1).settings.display_sleep_end_minute, 495);
    assert.equal(puts.at(-1).enabled, undefined);

    const enabled = document.getElementById("brew-enabled");
    enabled.checked = true;
    enabled.dispatch("change");
    failConfigGet = true;
    await app.submitBrewSettings({preventDefault() {}});
    assert.equal(config.enabled, true, "the enable request was accepted");
    assert.equal(document.getElementById("brew-runtime-control").textContent,
      "Enabled", "the accepted receipt updates the displayed preference");
    assert.equal(document.getElementById("brew-settings-save").disabled, true,
      "a failed status read does not turn an accepted save into a rejected draft");
    let status = document.getElementById("brew-settings-status").textContent;
    assert.match(status, /Settings accepted/);
    assert.match(status, /Status refresh failed: invalid request/,
      "plain HTTP error strings are shown instead of a generic request failure");

    failConfigGet = false;
    await app.pollState();
    assert.doesNotMatch(document.getElementById("brew-settings-status").textContent,
      /refresh failed|Controller request failed/,
      "a successful refresh clears a transient read failure");
    failConfigGet = true;
    await app.pollState();
    assert.match(document.getElementById("brew-settings-status").textContent,
      /Settings accepted.*Status refresh failed/,
      "background polling preserves the accepted-save outcome");
    failConfigGet = false;
    await app.pollState();

    const steamEnabled = document.getElementById("brew-steam-enabled");
    steamEnabled.checked = true;
    steamEnabled.dispatch("change");
    failConfigGet = true;
    await app.submitBrewSettings({preventDefault() {}});
    assert.equal(puts.at(-1).steam_enabled, true);
    assert.equal(document.getElementById("steam-runtime-control").textContent,
      "Enabled", "the save receipt updates steam status even if refresh fails");
    failConfigGet = false;
    await app.pollState();

    input.value = "0.35";
    input.dispatch("input");
    failConfigGet = true;
    pendingConfigJob = true;
    await app.submitBrewSettings({preventDefault() {}});
    status = document.getElementById("brew-settings-status").textContent;
    assert.match(status, /Saving settings · job 42.*Status refresh failed/,
      "an admitted durable save keeps its job identity after a read failure");
    assert.equal(document.getElementById("brew-settings-save").disabled, true);
    failConfigGet = false;
    pendingConfigJob = false;
    await app.refreshBrewSettings();

    config = {...config, enabled: true};
    await app.refreshBrewSettings();
    input.value = "0.4";
    input.dispatch("input");
    failConfigGetAfterPut = true;
    enabled.checked = false;
    enabled.dispatch("change");
    for (let attempt = 0; attempt < 20 && config.enabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(config.enabled, false, "an OFF click is sent immediately while a draft is dirty");
    assert.deepEqual(puts.at(-1).settings, {},
      "the runtime OFF request does not overwrite the unsaved numeric draft");
    assert.equal(input.value, "0.4", "OFF polling preserves the numeric draft text");
    for (let attempt = 0; attempt < 20 &&
         !document.getElementById("brew-settings-status").textContent.includes("Status refresh failed"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    status = document.getElementById("brew-settings-status").textContent;
    assert.match(status, /Brew override disabled.*Status refresh failed/);
    assert.doesNotMatch(status, /Disable failed/,
      "a successful OFF request stays distinct from a failed follow-up read");
  } finally {
    global.setInterval = oldSetInterval;
  }
}

async function testStoredShotHistoryInteraction() {
  const document = new FakeDocument();
  const browser = makeBrowserRoot();
  let failFirstState = true;
  const calls = [];
  const shotRequestAuth = [];
  let activeShotReads = 0, maxShotReads = 0, stateReads = 0;
  let holdRecordingShot = null, releaseHeldRecording = null, failScaleEventShot = null;
  const recordingFormats = [];
  let openTailSettled = false;
  let graphMask = 0x1f, graphRevision = 0, graphJob = null;
  const graphSettings = () => ({runtime_id: "runtime-test", mask: graphMask,
    revision: graphRevision, state: graphRevision ? "valid" : "default",
    error: null, job: graphJob && {...graphJob}});
  const recordingDetails = [];
  const shotIds = ["shot-one", "shot-two",
    ...Array.from({length: 7}, (_, index) => "shot-extra-" + (index + 3))];
  shotIds[7] = "shot / café%?#";
  const shotStartedAt = Date.now();
  const shots = shotIds.map((id, index) => ({id, recipe_id: "morning", recipe_revision: 3,
    status: "completed", start_monotonic_us: 1000000 * (index + 1),
    end_monotonic_us: 1000000 * (index + 1) + (index === 1 ? 16000000 : 12000000),
    ...(id === shotIds[1] ? {bloom_start_us: 6000000,
      bloom_end_us: 9000000, normal_brew_start_us: 9000000} : {}),
    start_utc_us: (shotStartedAt - index * 60000) * 1000, quality_flags: 0}));
  const sampleRows = id => {
    const shot = shots.find(item => item.id === id);
    const interval = (shot.end_monotonic_us - shot.start_monotonic_us) / 275;
    return Array.from({length: 275}, (_, index) => ({sample_index: index,
    interval_start_us: Math.round(shot.start_monotonic_us + index * interval),
    interval_end_us: Math.round(shot.start_monotonic_us + (index + 1) * interval),
    cycle_count: 5,
    temperature_mean_c: index === 3 ? null : (id === shotIds[0] ? 93 : 95) - index * .04,
    display_offset_c: index === 4 ? null : 0,
    temperature_observations: index === 3 ? 0 : 5,
    heat_percent: id === shotIds[0] ? 50 + index * .1 : 30 + index * .1,
    heater_observations: 4,
    pump_strength_percent: index === 4 ? null : index % 2 ? 43 : 75,
    quality_flags: 0}));
  };
  const scaleEventRows = id => {
    const origin = id === shotIds[0] ? 1000000 :
      1000000 * (shotIds.indexOf(id) + 1);
    const address = "10:20:30:40:50:60";
    const sample = (sequence, at, weight, flow) => ({event_sequence: sequence,
      kind: "sample", received_us: origin + at, connection_generation: 1,
      scale_sequence: sequence + 1, address_type: 1, address, quality_flags: 0,
      loss_first_received_us: null, loss_last_received_us: null,
      weight_cg: weight, filtered_weight_cg: weight,
      reported_flow_cg_s: flow, scale_timer_ms: 1000 + at / 1000,
      display_unit_code: 0, battery_percent: 70, smoothing: 1, raw_byte_18: 0});
    const withGap = id === shotIds[1];
    const events = [sample(0, 100000, -25, -12)];
    let sequence = 1;
    if (withGap) {
      events.push({event_sequence: sequence++, kind: "quality", received_us: origin + 450000,
        connection_generation: 1, scale_sequence: 0, address_type: 1, address,
        quality_flags: 8, loss_first_received_us: origin + 400000,
        loss_last_received_us: origin + 440000, reason: "gap", count: 2,
        request_id: 0, detail_status: 0});
    }
    events.push(sample(sequence++, 500000, 35, 8));
    const remaining = withGap ? 15 : 16;
    for (let index = 0; index < remaining; index++) {
      const sampleIndex = index + 3;
      events.push(sample(sequence++, 500000 + sampleIndex * 100000,
        sampleIndex * 25, sampleIndex * 10));
    }
    if (id === shotIds[1] || id === shotIds[3]) {
      const shot = shots.find(item => item.id === id);
      const tailOffsetUs = id === shotIds[3] ? 600000 : 500000;
      events.push(sample(sequence++, shot.end_monotonic_us - origin + tailOffsetUs,
        600, 0));
    }
    return events;
  };
  const columnSampleFields = Object.keys(sampleRows(shotIds[0])[0]);
  const columnScaleRows = scaleEventRows(shotIds[1]);
  const columnScaleFields = {
    sample: Object.keys(columnScaleRows.find(item => item.kind === "sample"))
      .filter(name => name !== "kind"),
    quality: Object.keys(columnScaleRows.find(item => item.kind === "quality"))
      .filter(name => name !== "kind"),
  };
  const pressureEventRows = id => {
    if (id === shotIds[0]) return [];
    const start = shots.find(item => item.id === id).start_monotonic_us;
    const events = [
      {event_sequence: 1, kind: "sample", received_us: start + 2000000,
        generation: 1, sequence: 1, quality_flags: 0, pressure_valid: true,
        adc_code: 6000, sensor_voltage_uv: 2287500,
        raw_pressure_millibar: 7150, filtered_pressure_millibar: 7150,
        calibration_version: 1, has_filtered_pressure: true},
      {event_sequence: 2, kind: "quality", received_us: start + 4000000,
        generation: 1, sequence: 2, quality_flags: 2, reason: "i2c_error",
        count: 1, loss_first_received_us: start + 4000000,
        loss_last_received_us: start + 4000000, calibration_version: 1},
      {event_sequence: 3, kind: "sample", received_us: start + 6000000,
        generation: 1, sequence: 3, quality_flags: 0, pressure_valid: true,
        adc_code: 9500, sensor_voltage_uv: 3621875,
        raw_pressure_millibar: 12475, filtered_pressure_millibar: 13500,
        calibration_version: 1, has_filtered_pressure: true},
    ];
    if (id === shotIds[1] || id === shotIds[3]) events.push({event_sequence: 4, kind: "sample",
      received_us: shots.find(item => item.id === id).end_monotonic_us + 500000,
      generation: 1, sequence: 4, quality_flags: 0, pressure_valid: true,
      adc_code: 0, sensor_voltage_uv: 0, raw_pressure_millibar: 0,
      filtered_pressure_millibar: 0, calibration_version: 1,
      has_filtered_pressure: true});
    return events;
  };
  const columnPressureRows = pressureEventRows(shotIds[1]);
  const reviews = new Map();
  let shotStoreUnavailable = false;
  const columnPressureFields = {
    sample: Object.keys(columnPressureRows.find(item => item.kind === "sample"))
      .filter(name => name !== "kind"),
    quality: Object.keys(columnPressureRows.find(item => item.kind === "quality"))
      .filter(name => name !== "kind"),
  };
  const columnThermalFields = ["trace_index", "at_us", "phase", "close_reason",
    "lost_before", "sensor_temperature_milli_c", "display_offset_milli_c",
    "heater_request_permille", "heater_actual_permille", "heater_owner_id",
    "pump_on", "valve_on", "path_owner_id", "reported_output_flow_cg_s",
    "reported_output_flow_at_us", "reported_output_flow_source",
    "pump_inlet_estimate_milli_g_s", "pump_inlet_estimate_at_us",
    "pump_inlet_estimate_source", "water_load_milli_g_s", "water_load_source"];
  const response = value => ({ok: true, status: 200, json: async () => value});
  const fetchImpl = async (url, options = {}) => {
    const parsed = new URL(url, "http://controller");
    const pathname = parsed.pathname;
    if (pathname.endsWith("/review")) {
      assert.equal(options.headers.Authorization, undefined);
      if (options.method === "PUT") {
        const review = JSON.parse(options.body);
        reviews.set(pathname, {...review, revision: review.revision + 1});
      }
      return response(reviews.get(pathname) || {revision: 0, overall: null,
        sweetness: null, smoothness: null, acidity: null, notes: "", modifier: null});
    }
    if (pathname.startsWith("/v1/shots")) {
      activeShotReads++; maxShotReads = Math.max(maxShotReads, activeShotReads);
      await new Promise(resolve => setImmediate(resolve));
      activeShotReads--;
    }
    if (pathname === "/v1/state") stateReads++;
    if (pathname === "/v1/state" && failFirstState) {
      failFirstState = false;
      throw new Error("startup health check unavailable");
    }
    if (pathname === "/v1/state") return response({runtime_id: "runtime-test",
      brew_temperature: {graph_settings: graphSettings()}, firmware_version: "test",
      machine: {sample_age_ms: 0, temperature_c: 94, target_temperature_c: 94,
        effective_target_temperature_c: 94, steam_mode: false, steam_mode_known: true,
        timer_state: "ready", heater_percent: 0, temperature_graph_60s: [], heater_graph_60s: []},
      transport: {state: "ready", generated_command_available: true},
      data_plane: {shot_store_state: shotStoreUnavailable ? "failed" : "ready"}});
    if (pathname === "/v1/graph-settings" && options.method === "GET") {
      return response(graphSettings());
    }
    if (pathname === "/v1/graph-settings" && options.method === "PUT") {
      const request = JSON.parse(options.body);
      graphMask = request.mask;
      graphRevision += 1;
      graphJob = {request_id: request.request_id, mask: graphMask,
        revision: graphRevision, state: "completed"};
      return response({request_id: request.request_id, mask: graphMask,
        revision: graphRevision, state: "completed"});
    }
    if (pathname === "/v1/config") return response({runtime_id: "runtime-test", revision: 1,
      available: false, enabled: false, active: false, settings: {}});
    if (pathname === "/v1/logs") return response({files: []});
    if (pathname === "/v1/shots") {
      if (shotStoreUnavailable) return {ok: false, status: 503,
        json: async () => ({error: {code: "shot_store_unavailable",
          message: "Stored recordings are unavailable. write pressure event: disk I/O error (778)"}})};
      shotRequestAuth.push(options.headers && options.headers.Authorization);
      const offset = Number(parsed.searchParams.get("offset"));
      const limit = Number(parsed.searchParams.get("limit"));
      calls.push({operation: "page", args: [offset, limit]});
      const items = shots.slice(offset, offset + limit);
      return response({items, offset, next_offset: offset + items.length,
        eof: offset + items.length >= shots.length});
    }
    const recordingRoute = pathname.match(/^\/v1\/shots\/([^/]+)\/recording$/);
    if (recordingRoute) {
      shotRequestAuth.push(options.headers && options.headers.Authorization);
      const id = decodeURIComponent(recordingRoute[1]);
      recordingFormats.push(parsed.searchParams.get("format"));
      calls.push({operation: "recording", args: [id]});
      const shot = {...shots.find(item => item.id === id),
        runtime_id: "runtime-test", firmware_revision: "fw-r1", profile_revision: "p2",
        requested_monotonic_us: shots.find(item => item.id === id).start_monotonic_us - 1000000,
        metric_definition_revision: 1,
        status: id === shotIds[3] ? "complete" : "completed",
        scale_quality_flags: id === shotIds[1] ? 8 : 0, scale_policy_revision: 1,
        scale_baseline_weight_cg: id === shotIds[0] ? null : 0,
        scale_baseline_start_us: id === shotIds[0] ? null : shots.find(item => item.id === id).start_monotonic_us - 1000000,
        scale_baseline_end_us: id === shotIds[0] ? null : shots.find(item => item.id === id).start_monotonic_us,
        cup_onset_us: id === shotIds[0] ? null : shots.find(item => item.id === id).start_monotonic_us +
          (id === shotIds[1] ? 8000000 : 2000000),
        cup_duration_us: id === shotIds[0] || id === shotIds[1] ||
          id === shotIds[3] && !openTailSettled ? null : 10000000,
        final_yield_cg: id === shotIds[0] || id === shotIds[1] ||
          id === shotIds[3] && !openTailSettled ? null : 0,
        last_weight_delta_cg: id === shotIds[0] ? null : 525,
        scale_tail_end_us: id === shotIds[0] || id === shotIds[3] && !openTailSettled ? null :
          shots.find(item => item.id === id).end_monotonic_us + 1500000,
        scale_tail_reason: id === shotIds[3] ? openTailSettled ? "stable" : "open" : "stable",
        recipe: {name: "<script>Morning blend</script>", target_time_s: 28,
          preinfusion_enabled: id === shotIds[1],
          preinfusion_start_percent: 26,
          preinfusion_target_pressure_mbar: 3200, bloom_duration_s: 5}};
      recordingDetails.push({id, status: shot.status, machineEnd: shot.end_monotonic_us,
        tailReason: shot.scale_tail_reason, finalYield: shot.final_yield_cg});
      const all = sampleRows(id);
      const items = id === shotIds[2] ? all.slice(0, 8) : all;
      const allScaleEvents = id === shotIds[0] ? [] : scaleEventRows(id);
      const scaleItems = id === failScaleEventShot ? [] : allScaleEvents;
      const scaleEvents = {offset: 0, items: scaleItems,
        next_offset: scaleItems.length,
        eof: id !== failScaleEventShot};
      const pressureItems = pressureEventRows(id);
      const thermalItems = id === shotIds[1] || id === shotIds[3] ? [{
        trace_index: 0,
        at_us: shot.start_monotonic_us - 500000,
        phase: 1, close_reason: 0, lost_before: 0,
        sensor_temperature_milli_c: 104000,
        display_offset_milli_c: 10000,
        heater_request_permille: 440, heater_actual_permille: 390,
        heater_owner_id: 1, pump_on: 0, valve_on: 0, path_owner_id: 1,
        reported_output_flow_cg_s: null, reported_output_flow_at_us: null,
        reported_output_flow_source: 0,
        pump_inlet_estimate_milli_g_s: null,
        pump_inlet_estimate_at_us: null, pump_inlet_estimate_source: 0,
        water_load_milli_g_s: null, water_load_source: 0,
      }, {
        trace_index: 1,
        at_us: shot.end_monotonic_us + 500000,
        phase: 4, close_reason: 0, lost_before: 0,
        sensor_temperature_milli_c: 104000,
        display_offset_milli_c: 10000,
        heater_request_permille: 0, heater_actual_permille: 0,
        heater_owner_id: 1, pump_on: 0, valve_on: 0, path_owner_id: 1,
        reported_output_flow_cg_s: null, reported_output_flow_at_us: null,
        reported_output_flow_source: 0,
        pump_inlet_estimate_milli_g_s: null,
        pump_inlet_estimate_at_us: null, pump_inlet_estimate_source: 0,
        water_load_milli_g_s: null, water_load_source: 0,
      }, {
        trace_index: 2,
        at_us: shot.end_monotonic_us + 1000000,
        phase: 4, close_reason: 0, lost_before: 0,
        sensor_temperature_milli_c: null, display_offset_milli_c: null,
        heater_request_permille: null, heater_actual_permille: null,
        heater_owner_id: 1, pump_on: 0, valve_on: 0, path_owner_id: 1,
        reported_output_flow_cg_s: null, reported_output_flow_at_us: null,
        reported_output_flow_source: 0,
        pump_inlet_estimate_milli_g_s: null,
        pump_inlet_estimate_at_us: null, pump_inlet_estimate_source: 0,
        water_load_milli_g_s: null, water_load_source: 0,
      }, {
        trace_index: 3,
        at_us: shot.end_monotonic_us + 2000000,
        phase: 4, close_reason: 0, lost_before: 0,
        sensor_temperature_milli_c: 120000, display_offset_milli_c: 10000,
        heater_request_permille: 1000, heater_actual_permille: 1000,
        heater_owner_id: 1, pump_on: 0, valve_on: 0, path_owner_id: 1,
        reported_output_flow_cg_s: null, reported_output_flow_at_us: null,
        reported_output_flow_source: 0,
        pump_inlet_estimate_milli_g_s: null,
        pump_inlet_estimate_at_us: null, pump_inlet_estimate_source: 0,
        water_load_milli_g_s: null, water_load_source: 0,
      }] : [];
      const recording = {shot,
        samples: {offset: 0, items, next_offset: items.length,
          eof: id !== shotIds[2]},
        scale_events: scaleEvents,
        pressure_events: {offset: 0, items: pressureItems,
          next_offset: pressureItems.length, eof: true},
        error: id === shotIds[2] ? {code: "shot_query_invalid_result",
          message: "stored recording returned an invalid sample page",
          section: "samples"} : id === failScaleEventShot ? {
            code: "shot_query_unavailable", message: "scale page unavailable",
            section: "scale_events"} : null};
      const columnsRecording = parsed.searchParams.get("format") === "columns" ? {
        format: "columns-v1", shot: recording.shot,
        samples: {...recording.samples, columns: columnSampleFields,
          items: recording.samples.items.map(item =>
            columnSampleFields.map(name => item[name]))},
        scale_events: {...recording.scale_events,
          columns: columnScaleFields,
          items: recording.scale_events.items.map(item => [item.kind].concat(
            columnScaleFields[item.kind].map(name => item[name])))},
        pressure_events: {...recording.pressure_events,
          columns: columnPressureFields,
          items: pressureItems.map(item => [item.kind].concat(
            columnPressureFields[item.kind].map(name => item[name])))},
        thermal_samples: {offset: 0, next_offset: thermalItems.length, eof: true,
          columns: columnThermalFields,
          items: thermalItems.map(item => columnThermalFields.map(name => item[name])),
          error: null},
        error: recording.error,
      } : recording;
      const result = response(columnsRecording);
      if (id === holdRecordingShot) {
        return new Promise(resolve => { releaseHeldRecording = () => resolve(result); });
      }
      return result;
    }
    throw new Error("Unexpected browser shot-history request: " + pathname);
  };
  const oldSetInterval = global.setInterval;
  let retryState;
  global.setInterval = callback => { retryState = callback; return 1; };
  try {
    const app = boot(document, fetchImpl, FakeWorker, {getItem: () => null, setItem: () => {}}, null, browser);
    for (let attempt = 0; attempt < 30 && !document.getElementById("connection-status").textContent.includes("Reconnecting"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.match(document.getElementById("connection-status").textContent, /Reconnecting/);
    assert.equal(browser.location.hash, "#/monitor");
    assert.equal(typeof retryState, "function", "startup failure retains the polling timer");
    await app.showView("shots");
    assert.equal(document.getElementById("shots-view").hidden, false, "shot history is a navigable view");
    assert.equal(document.getElementById("enable-shot-comparison").checked, false,
      "shot comparison is opt-in by default");
    assert.equal(document.getElementById("compare-shot-controls").hidden, true);
    assert.equal(document.getElementById("compare-shot-picker").disabled, true);
    assert.equal(document.getElementById("shot-comparison").hidden, true);
    assert.equal(document.getElementById("shot-final-yield").textContent, "—",
      "an old shot with NULL scale data does not display a made-up zero");
    const pressureSummary = document.getElementById("shot-pressure-summary").textContent;
    assert.equal(pressureSummary,
      "No pressure samples were recorded for this shot.",
      "legacy shots remain empty instead of acquiring current pressure readings; " +
        "detail=" + document.getElementById("stored-shot-detail").textContent +
        " samples=" + document.getElementById("shot-samples-status").textContent +
        " calls=" + JSON.stringify(calls));
    assert.match(document.getElementById("shot-scale-events-status").textContent,
      /No scale series was recorded/);
    assert.ok(calls.every(call => call.operation !== "recording" || call.args[0] === shotIds[0]),
      "an unchecked comparison loads only the valid primary shot");
    assert.equal(browser.location.hash, "#/shots/history/shot-one");
    assert.equal(document.getElementById("shot-picker").options.length, 9,
      "stored shots load even while live monitoring is reconnecting");
    assert.equal(document.getElementById("shot-picker").disabled, false);
    await retryState();
    assert.equal(document.getElementById("connection-status").textContent, "Connected",
      "the next scheduled poll recovers without reloading the page");
    assert.equal(document.getElementById("shot-picker").options[1].textContent,
      new Date(shotStartedAt).toLocaleString() + " · 12.0 s",
      "the stored-shot picker renders its record label as text");
    const selected = document.getElementById("shot-picker");
    selected.value = shotIds[3];
    const selecting = selected.dispatch("change"), previousStateReads = stateReads;
    await app.pollState();
    assert.ok(stateReads > previousStateReads, "live state requests continue during full-shot loading");
    assert.equal(document.getElementById("shot-loading").hidden, false,
      "the selected recording exposes its loading state");
    await selecting;
    selected.value = shotIds[1];
    await selected.dispatch("change");
    assert.equal(browser.location.hash, "#/shots/history/shot-two");
    await browser.traverse(-1);
    assert.equal(selected.value, shotIds[3], "Back restores the prior recording");
    await browser.traverse(1);
    assert.equal(selected.value, shotIds[1], "Forward restores the selected recording");
    assert.equal(browser.location.search, "?fixture=1", "routing preserves the base URL query");
    for (let attempt = 0; attempt < 40 && !document.getElementById("stored-shot-detail").textContent.includes("Morning blend"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.match(document.getElementById("stored-shot-detail").textContent,
      /<script>Morning blend<\/script>/,
      "recipe names remain safe text");
    assert.equal(document.getElementById("shot-technical-details").open, false,
      "technical metadata stays collapsed by default");
    assert.equal(document.getElementById("shot-recording-details").children[1].textContent, shotIds[1]);
    assert.equal(document.getElementById("shot-samples-status").textContent,
      "Full shot loaded · 275 samples",
      "primary selection loads one complete recording beyond the native page size");
    assert.equal(document.getElementById("load-more-samples").hidden, true);
    assert.equal(document.getElementById("stored-shot-chart-value").hidden, true,
      "chart readouts stay out of the way until inspecting a point");
    const primaryChart = document.getElementById("stored-shot-chart").chartConfig;
    const extractionChart = document.getElementById("stored-scale-chart").chartConfig;
    assert.deepEqual(primaryChart.series.map(item => item.label),
      ["Temperature", "Heat request", "Reported flow", "Pump request", "Target"]);
    assert.deepEqual(extractionChart.series.map(item => item.label),
      ["Weight", "Reported flow", "Pressure", "Pump request", "Target"]);
    assert.equal(primaryChart.options.xMax, 18.5,
      "the upper chart includes the drip tail on the same timeline as the lower chart");
    assert.equal(extractionChart.options.xMax, primaryChart.options.xMax);
    assert.equal(extractionChart.options.xMin, primaryChart.options.xMin);
    const axisWidths = id => document.getElementById(id).chart.options.axes.slice(1)
      .reduce((widths, axis) => {
        widths[axis.side ?? 3] += typeof axis.size === "function" ? axis.size() : axis.size;
        return widths;
      }, {1: 0, 3: 0});
    assert.deepEqual(axisWidths("stored-scale-chart"), axisWidths("stored-shot-chart"),
      "both charts reserve matching axis gutters for pixel-aligned time coordinates");
    assert.ok(Object.values(axisWidths("stored-scale-chart")).reduce((a, b) => a + b) < 90,
      "stacked labels use less than 90 pixels across both sides on mobile");
    assert.equal(primaryChart.series[0].label, "Temperature");
    assert.ok(primaryChart.series[0].values[1].includes(95),
      "stored temperatures retain their recorded absolute Celsius values");
    const preheatIndex = primaryChart.series[0].values[0].indexOf(.5);
    assert.notEqual(preheatIndex, -1,
      "the selected history chart retains thermal readings before pump start");
    assert.equal(primaryChart.series[0].values[1][preheatIndex], 94,
      "preheat temperature uses the recorded display-offset correction");
    const preheatHeat = primaryChart.series.find(series => series.label === "Heat request");
    assert.equal(preheatHeat.values[1][preheatHeat.values[0].indexOf(.5)], 44,
      "the selected history chart includes the recorded preheat heater request");
    const recoveryIndex = primaryChart.series[0].values[0].indexOf(17.5);
    assert.notEqual(recoveryIndex, -1,
      "the selected history chart retains recorded thermal recovery inside finishing");
    assert.equal(primaryChart.series[0].values[1][recoveryIndex], 94);
    assert.equal(preheatHeat.values[1][preheatHeat.values[0].indexOf(17.5)], 0,
      "recorded zero heater request remains visible during finishing");
    assert.equal(primaryChart.options.secondary.color, "#956536");
    assert.equal(primaryChart.options.xMin, 0);
    assert.deepEqual(primaryChart.options.phases.map(({label, start, end}) => ({label, start, end})),
      [{label: "Preheat", start: 0, end: 1},
        {label: "Preinfusion", start: 1, end: 8},
        {label: "Brewing", start: 8, end: 17},
        {label: "Finishing", start: 17, end: 18.5}],
      "history keeps brewing at machine end and tracks finishing through scale-tail closure");
    assert.deepEqual(extractionChart.options.phases, primaryChart.options.phases,
      "both history charts use identical phase boundaries and colors");
    assert.equal(document.getElementById("shot-preinfusion-status").textContent,
      "Bloom 5.0 s–8.0 s", "the bloom note uses the same seconds as the chart");
    for (const [id, readout] of [["stored-shot-chart", "stored-shot-phases"],
        ["stored-scale-chart", "stored-scale-phases"]]) {
      const plot = document.getElementById(id).chart;
      plot.options.hooks.drawClear[1](plot);
      assert.equal(plot.fillRects.length, 4);
      assert.equal(new Set(plot.fillColors).size, 4);
      assert.match(document.getElementById(readout).innerHTML, /Preheat 1.0 s/);
      assert.match(document.getElementById(readout).innerHTML, /Preinfusion 7.0 s/);
      assert.match(document.getElementById(readout).innerHTML, /Brewing 9.0 s/);
      assert.match(document.getElementById(readout).innerHTML, /Finishing 1.5 s/);
    }
    assert.ok(primaryChart.series[0].values[1].includes(null),
      "missing machine readings remain chart gaps");
    const storedPump = primaryChart.series.find(item => item.label === "Pump request");
    assert.ok(storedPump, "stored shot details plot the persisted pump request");
    assert.ok(storedPump.values[1].includes(null),
      "nullable legacy pump samples remain missing graph intervals");
    const firstClose = (sampleRows(shotIds[1])[0].interval_end_us - 1000000) / 1e6;
    assert.equal(storedPump.values[1][storedPump.values[0].indexOf(firstClose)], 75,
      "the first interval close retains its own request when the next interval starts");
    assert.equal(storedPump.values[0].includes(17.5), false,
      "a tail temperature sample does not supply a pump request");
    const storedPressure = extractionChart.series.find(item => item.scale === "pressure");
    assert.ok(storedPressure, "the lower stored chart includes the pressure series");
    assert.ok(storedPressure.values[1].includes(7.15));
    assert.ok(storedPressure.values[1].includes(null),
      "pressure quality events break the stored line");
    assert.ok(storedPressure.values[1].includes(13.5),
      "pressure above 12 bar remains intact in recorded chart data");
    assert.equal(storedPressure.values[1][storedPressure.values[0].indexOf(17.5)], 0,
      "measured zero pressure remains visible during finishing");
    const storedFlow = primaryChart.series.find(item => item.label === "Reported flow");
    assert.equal(storedFlow.values[1][storedFlow.values[0].indexOf(17.5)], 0,
      "measured zero flow remains visible during finishing");
    assert.equal(primaryChart.series[0].values[1][primaryChart.series[0].values[0].indexOf(18)], null,
      "absent recovery sensor data remains a gap");
    assert.equal(document.getElementById("stored-scale-chart")
      .chart.options.scales.pressure.max, 12);
    assert.deepEqual(document.getElementById("stored-scale-chart").chart.options.axes
      .find(axis => axis.scale === "pressure").splits(document.getElementById("stored-scale-chart").chart),
      [0, 3, 6, 9, 12],
      "pressure uses readable, bounded ticks");
    const extractionAxes = document.getElementById("stored-scale-chart").chart.options.axes;
    assert.deepEqual(extractionAxes[1].values(null, [0, 20, 40]), ["\n0g", "\n20g", "\n40g"],
      "weight labels sit above pressure in the same column without trailing decimals");
    assert.deepEqual(extractionAxes.find(axis => axis.scale === "pressure").values(null, [0, 6, 12]),
      ["0bar", "6bar", "12bar"]);
    assert.deepEqual(extractionAxes.find(axis => axis.scale === "flow").values(null, [0, 1, 2]),
      ["\n0g/s", "\n1g/s", "\n2g/s"],
      "flow labels sit above request percentages in the right column");
    const storedFlowToggle = document.getElementById("stored-graph-flow");
    storedFlowToggle.checked = false;
    await storedFlowToggle.dispatch("change");
    assert.equal(graphMask, 23);
    for (const id of ["stored-shot-chart", "stored-scale-chart"]) {
      assert.equal(document.getElementById(id).chartConfig.series
        .some(item => item.scale === "flow"), false,
        "the shared flow setting hides flow in both stored charts");
    }
    assert.deepEqual(axisWidths("stored-scale-chart"), axisWidths("stored-shot-chart"));
    assert.equal(document.getElementById("graph-flow").checked, false,
      "the same selection is reflected in the Monitor controls");
    const storedPumpToggle = document.getElementById("stored-graph-pump");
    storedPumpToggle.checked = false;
    await storedPumpToggle.dispatch("change");
    assert.equal(graphMask, 19);
    assert.equal(document.getElementById("stored-shot-chart").chartConfig.series
      .some(item => item.label === "Pump request"), false,
      "each stored graph series can be hidden independently");
    assert.equal(document.getElementById("stored-scale-chart").chartConfig.series
      .some(item => item.label === "Pump request"), false);
    graphMask = 0;
    graphRevision += 1;
    graphJob = {request_id: "other-browser-zero", mask: 0,
      revision: graphRevision, state: "completed"};
    await app.pollState();
    for (const id of ["graph-temperature", "graph-heat", "graph-pump", "graph-flow",
        "stored-graph-temperature", "stored-graph-heat", "stored-graph-pump",
        "stored-graph-flow"]) {
      assert.equal(document.getElementById(id).checked, false,
        "a second browser's persisted mask hydrates both control groups");
    }
    assert.deepEqual(axisWidths("stored-scale-chart"), axisWidths("stored-shot-chart"),
      "disabling all optional lines keeps time alignment");
    graphMask = 0x1f;
    graphRevision += 1;
    graphJob = {request_id: "other-browser-default", mask: 0x1f,
      revision: graphRevision, state: "completed"};
    await app.pollState();
    const scaleWeight = document.getElementById("stored-scale-chart").chartConfig;
    const scaleFlow = scaleWeight.series.find(item => item.scale === "flow");
    assert.equal(scaleWeight.options.unit, "g");
    assert.equal(scaleFlow.unit, "g/s");
    assert.ok(scaleWeight.series[0].values[1].includes(-0.25),
      "negative scale weight is preserved in the plotted series");
    assert.ok(scaleFlow.values[1].includes(-0.12),
      "signed scale-reported flow uses its own axis");
    assert.equal(document.getElementById("stored-scale-chart").chart.scales.flow.min, -.12,
      "negative reported flow remains inside the visible range");
    assert.equal(scaleFlow.spanGaps, false, "scale quality events break the flow line");
    assert.deepEqual(scaleFlow.values, document.getElementById("stored-shot-chart")
      .chartConfig.series.find(item => item.scale === "flow").values,
      "both charts show the same scale-reported flow at the same elapsed times");
    assert.ok(scaleWeight.series[0].values[1].includes(null),
      "persisted quality/loss events break the weight trace");
    assert.equal(document.getElementById("shot-duration").textContent, "16.0 s");
    assert.equal(document.getElementById("shot-cup-duration").textContent, "9.5 s");
    assert.match(document.getElementById("shot-cup-onset").textContent,
      /^Onset at 8(?:\.0)? s/,
      "stored cup onset remains measured from shot start and follows normal-brew start");
    assert.match(document.getElementById("shot-cup-onset").textContent, /to end of drip capture/);
    assert.equal(document.getElementById("shot-yield-label").textContent, "Last recorded yield");
    assert.equal(document.getElementById("shot-final-yield").textContent, "5.25 g");
    assert.equal(document.getElementById("shot-tail-status").textContent, "stable");
    assert.match(document.getElementById("shot-scale-events-status").textContent,
      /19 scale event\(s\).*gap.*all recorded events loaded/);
    const selectedRecordings = calls.filter(call => call.operation === "recording" &&
      call.args[0] === shotIds[1]);
    assert.equal(selectedRecordings.length, 1,
      "one recording response includes both machine samples and scale events");
    assert.equal(recordingFormats.length,
      calls.filter(call => call.operation === "recording").length);
    assert.ok(recordingFormats.every(format => format === "columns"),
      "stored shot reads use the compact recording format including thermal samples");
    assert.ok(!calls.some(call => call.operation === "scale-events"),
      "browser history does not issue separate scale-event requests");
    assert.equal(document.getElementById("shot-temperature-range").textContent, "84.0–95.0 °C");
    assert.ok(calls.some(call => call.operation === "recording" && call.args[0] === shotIds[1]));
    assert.ok(calls.filter(call => call.operation === "page").every(call => call.args[1] <= 8),
      "shot list reads stay within the native page limit");
    await document.getElementById("load-more-shots").dispatch("click");
    for (let attempt = 0; attempt < 40 && document.getElementById("shots-status").textContent !== "9 shots"; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(document.getElementById("shot-picker").options.length, 10,
      "the load-more control appends the next bounded shot page");

    const compareToggle = document.getElementById("enable-shot-comparison");
    compareToggle.checked = true;
    await compareToggle.dispatch("change");
    for (let attempt = 0; attempt < 100 &&
        document.getElementById("shot-temperature-comparison").comparisonState?.first.length !== 275; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    const compare = document.getElementById("compare-shot-picker");
    assert.equal(document.getElementById("compare-shot-controls").hidden, false);
    assert.equal(compare.disabled, false);
    assert.equal(document.getElementById("shot-samples-status").textContent,
      "Full shot loaded · 275 samples", "comparison preserves the complete selected shot");
    assert.equal(document.getElementById("shot-comparison").hidden, false,
      "enabling comparison reveals the selected pair");
    const chart = document.getElementById("shot-temperature-comparison");
    assert.equal(chart.comparisonState.first[0].time, 0);
    assert.equal(chart.comparisonState.second[0].time, 0,
      "each shot trace aligns to its own elapsed-time zero");
    assert.equal(chart.comparisonState.first[0].temperature, 95);
    assert.equal(chart.comparisonState.second[0].temperature, 93);
    assert.equal(chart.comparisonState.first.length, 550,
      "the comparison includes the complete primary shot recording");
    assert.equal(chart.comparisonState.second.length, 550,
      "the comparison includes the complete second shot recording");
    assert.equal(document.getElementById("shot-heater-comparison").comparisonState.first[0].heater, 30);
    for (const id of shotIds.slice(0, 2)) {
      const recordings = calls.filter(call => call.operation === "recording" && call.args[0] === id);
      assert.equal(recordings.length, 1,
        "comparison reuses one complete recording response for " + id);
    }
    compareToggle.checked = false; compareToggle.dispatch("change");
    assert.equal(document.getElementById("shot-comparison").hidden, true,
      "turning comparison off hides its charts");
    assert.equal(document.getElementById("compare-shot-controls").hidden, true);
    assert.equal(compare.disabled, true);
    assert.match(document.getElementById("stored-shot-detail").textContent, /Morning blend/,
      "turning comparison off leaves primary shot detail intact");
    compareToggle.checked = true; await compareToggle.dispatch("change");
    compare.value = shotIds[2]; await compare.dispatch("change");
    for (let attempt = 0; attempt < 40 && !document.getElementById("comparison-metadata").textContent.includes("stored recording returned an invalid sample page"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.match(document.getElementById("comparison-metadata").textContent,
      /incomplete \(stored recording returned an invalid sample page\)/,
      "a server-reported no-progress page remains visible as an incomplete comparison");
    assert.equal(chart.chartConfig.series[1].stroke, "#837295");
    assert.deepEqual(chart.chartConfig.series[1].dash, [6, 4],
      "the opt-in comparison remains a distinct dashed uPlot trace");
    assert.ok(calls.some(call => call.operation === "recording" && call.args[0] === shotIds[1]),
      "comparison loads the second shot recording");
    assert.ok(shotRequestAuth.every(value => value === undefined),
      "typed shot reads work without attaching a browser credential");
    assert.equal(maxShotReads, 1, "shot-list and full-recording reads share one request at a time");
    selected.value = shotIds[3]; await selected.dispatch("change");
    const openTailRecordingCount = calls.filter(call => call.operation === "recording" &&
      call.args[0] === shotIds[3]).length;
    await document.getElementById("refresh-selected-shot").dispatch("click");
    assert.equal(calls.filter(call => call.operation === "recording" &&
      call.args[0] === shotIds[3]).length, openTailRecordingCount + 1,
      "an open tail is fetched again on explicit refresh instead of cached as final");
    const machineEndWhileOpen = recordingDetails.filter(item => item.id === shotIds[3]).at(-1);
    assert.equal(machineEndWhileOpen.status, "complete");
    assert.equal(machineEndWhileOpen.tailReason, "open");
    assert.equal(machineEndWhileOpen.finalYield, null);
    const openTailChart = document.getElementById("stored-shot-chart").chartConfig;
    assert.deepEqual(openTailChart.options.phases.map(({label, start, end}) =>
      ({label, start, end})).slice(-1),
      [{label: "Finishing", start: 13, end: 13.6}],
      "an open tail shows Finishing through its latest captured scale timestamp");
    assert.equal(openTailChart.options.xMax, 13.6,
      "thermal recovery later than scale and pressure observations cannot extend the open graph");
    const openRecoveryIndex = openTailChart.series[0].values[0].indexOf(13.5);
    assert.notEqual(openRecoveryIndex, -1);
    assert.equal(openTailChart.series[0].values[1][openRecoveryIndex], 94);
    const openHeater = openTailChart.series.find(item => item.label === "Heat request");
    assert.equal(openHeater.values[1][openHeater.values[0].indexOf(13.5)], 0);
    const openPressure = document.getElementById("stored-scale-chart").chartConfig.series
      .find(item => item.scale === "pressure");
    assert.equal(openPressure.values[1][openPressure.values[0].indexOf(13.5)], 0);
    const openFlow = openTailChart.series.find(item => item.label === "Reported flow");
    assert.equal(openFlow.values[1][openFlow.values[0].indexOf(13.6)], 0);
    assert.equal(openTailChart.series[0].values[0].includes(15), false);
    assert.equal(document.getElementById("shot-duration").textContent, "12.0 s");
    assert.equal(document.getElementById("shot-cup-duration").textContent, "10.0 s");
    assert.match(document.getElementById("shot-cup-onset").textContent, /to machine stop/);
    assert.equal(document.getElementById("shot-final-yield").textContent, "5.25 g");
    openTailSettled = true;
    await document.getElementById("refresh-selected-shot").dispatch("click");
    const settledTail = recordingDetails.filter(item => item.id === shotIds[3]).at(-1);
    assert.equal(settledTail.status, "complete");
    assert.equal(settledTail.tailReason, "stable");
    assert.equal(settledTail.machineEnd, machineEndWhileOpen.machineEnd,
      "tail completion never extends the already recorded machine stop");
    const settledChart = document.getElementById("stored-shot-chart").chartConfig;
    assert.deepEqual(settledChart.options.phases.map(({label, start, end}) =>
      ({label, start, end})).slice(-1),
      [{label: "Finishing", start: 13, end: 14.5}],
      "closing the scale tail freezes Finishing at the recorded tail end");
    assert.equal(settledChart.options.xMax, 14.5);
    assert.equal(settledChart.series[0].values[0].includes(15), false,
      "thermal recovery after closed tail end remains outside the recorded graph");
    assert.equal(document.getElementById("shot-duration").textContent, "12.0 s");
    assert.equal(document.getElementById("shot-final-yield").textContent, "0.00 g",
      "reopening a settled tail replaces the prior NULL final yield");
    assert.equal(document.getElementById("shot-yield-label").textContent, "Final yield");
    compareToggle.checked = false; await compareToggle.dispatch("change");
    holdRecordingShot = shotIds[4];
    selected.value = shotIds[4];
    const staleRecording = selected.dispatch("change");
    for (let attempt = 0; attempt < 100 && !releaseHeldRecording; attempt++) {
      await new Promise(resolve => setTimeout(resolve, 5));
    }
    assert.equal(typeof releaseHeldRecording, "function",
      "the combined recording request reaches the delayed HTTP response");
    selected.value = shotIds[1];
    await selected.dispatch("change");
    releaseHeldRecording();
    await Promise.race([staleRecording, new Promise((_, reject) =>
      setTimeout(() => reject(new Error("stale recording did not settle")), 1000))]);
    assert.match(document.getElementById("stored-shot-detail").textContent, /Morning blend/);
    assert.ok(document.getElementById("stored-scale-chart").chartConfig.series[0]
      .values[1].includes(-0.25),
      "a delayed old-shot scale page cannot replace the newly selected shot trace");
    const failedScaleId = shotIds[6];
    failScaleEventShot = failedScaleId;
    selected.value = failedScaleId; await selected.dispatch("change");
    assert.equal(document.getElementById("stored-shot-body").hidden, false,
      "scale paging failure leaves the machine recording available");
    assert.equal(document.getElementById("shot-samples-status").textContent,
      "Machine or sensor trace incomplete: scale page unavailable · 275 samples");
    assert.match(document.getElementById("shot-scale-events-status").textContent,
      /scale page unavailable/);
    assert.equal(document.getElementById("shot-notice").hidden, false);
    assert.match(document.getElementById("shot-notice").textContent,
      /scale page unavailable/, "an incomplete trace remains visible outside recording details");
    const incompleteRecordingCount = calls.filter(call => call.operation === "recording" &&
      call.args[0] === failedScaleId).length;
    failScaleEventShot = null;
    await document.getElementById("refresh-selected-shot").dispatch("click");
    assert.equal(calls.filter(call => call.operation === "recording" &&
      call.args[0] === failedScaleId).length, incompleteRecordingCount + 1,
      "an incomplete closed shot is not cached as a complete recording");
    const cancelledId = shotIds[5];
    selected.value = cancelledId;
    const cancelled = selected.dispatch("change");
    selected.value = shotIds[1]; await selected.dispatch("change");
    await cancelled;
    assert.ok(!calls.some(call => call.operation === "recording" && call.args[0] === cancelledId),
      "changing selection cancels a queued recording read for the old shot");
    const reviewPanel = document.getElementById("shot-review");
    const waitForReview = async () => {
      const fields = document.getElementById("shot-review-fields");
      for (let attempt = 0; fields.disabled && attempt < 40; ++attempt)
        await new Promise(resolve => setImmediate(resolve));
      assert.equal(fields.disabled, false, document.getElementById("shot-review-status").textContent);
    };
    await waitForReview();
    reviewPanel.open = true;
    await reviewPanel.dispatch("toggle");
    const notes = document.getElementById("review-notes");
    const reviewControls = document.getElementById("review-scores");
    function chooseStars(key, value) {
      const find = node => node.name === "review-" + key && node.value === String(value) ?
        node : node.children.map(find).find(Boolean);
      const radio = find(reviewControls);
      radio.checked = true;
      radio.dispatch("change");
    }
    const reviewSave = document.getElementById("save-shot-review");
    const milk = document.getElementById("modifier-milk");
    const sugar = document.getElementById("modifier-sugar");
    sugar.dispatch("click");
    assert.equal(reviewSave.disabled, false);
    sugar.dispatch("click");
    assert.equal(reviewSave.disabled, true);
    sugar.dispatch("click");
    milk.dispatch("click");
    assert.equal(sugar["aria-pressed"], "false");
    chooseStars("overall", 4.5);
    chooseStars("sweetness", 0);
    notes.value = "Peach\ncrème";
    notes.dispatch("input");
    assert.equal(reviewSave.disabled, false);
    await reviewSave.dispatch("click");
    assert.deepEqual(reviews.get("/v1/shots/" + shotIds[1] + "/review"), {
      revision: 1, overall: 4.5, sweetness: 0, smoothness: null, acidity: null,
      notes: "Peach\ncrème", modifier: "milk"});
    selected.value = shotIds[3]; await selected.dispatch("change");
    await waitForReview();
    assert.equal(notes.value, "");
    assert.equal(milk["aria-pressed"], "false");
    selected.value = shotIds[1]; await selected.dispatch("change");
    await waitForReview();
    assert.equal(milk["aria-pressed"], "true");
    assert.equal(document.getElementById("shot-review-summary").textContent, "★ 4.5 / 5 · Milk");
    assert.equal(notes.value, "Peach\ncrème");
    reviewPanel.open = false;
    shotStoreUnavailable = true;
    await document.getElementById("refresh-shots").dispatch("click");
    assert.match(document.getElementById("shots-status").textContent, /disk I\/O error/);
    await app.pollState();
    assert.equal(document.getElementById("shot-picker").disabled, true);
    shotStoreUnavailable = false;
    await new Promise(resolve => setTimeout(resolve, 5050));
    await app.pollState();
    for (let attempt = 0; attempt < 80 &&
         document.getElementById("shot-picker").disabled; ++attempt) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(document.getElementById("shot-picker").disabled, false,
      "history reloads when storage recovers, without a page reload or manual refresh");

    // A bookmark must use the recording ID, including when filters exclude it.
    const bookmarkedId = shotIds[7];
    const bookmarkedShot = shots.find(item => item.id === bookmarkedId);
    bookmarkedShot.start_utc_us = Date.now() * 1000 - 30 * 86400e6;
    bookmarkedShot.end_monotonic_us = bookmarkedShot.start_monotonic_us + 1000000;
    const linkedDocument = new FakeDocument();
    const linkedBrowser = makeBrowserRoot("#/shots/history/" + encodeURIComponent(bookmarkedId));
    const linkedApp = boot(linkedDocument, fetchImpl, FakeWorker,
      {getItem: () => null, setItem: () => {}}, null, linkedBrowser);
    for (let attempt = 0; attempt < 100 &&
         !linkedDocument.getElementById("shot-recording-details").children.length; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(linkedDocument.getElementById("shots-view").hidden, false);
    assert.equal(linkedDocument.getElementById("shot-picker").value, bookmarkedId,
      "a fresh browser restores an older, short recording outside both default filters");
    assert.equal(linkedDocument.getElementById("shot-recording-details").children[1].textContent, bookmarkedId);
    await linkedBrowser.openHash("#/shots/statistics");
    assert.equal(linkedDocument.getElementById("shot-statistics-pane").hidden, false);
    assert.equal(linkedBrowser.location.hash, "#/shots/statistics");
    await linkedBrowser.traverse(-1);
    assert.equal(linkedDocument.getElementById("shot-history-pane").hidden, false);
    assert.equal(linkedDocument.getElementById("shot-picker").value, bookmarkedId);
    await linkedBrowser.openHash("#/shots/history");
    assert.equal(linkedDocument.getElementById("shot-picker").value, shotIds[0]);
    assert.equal(linkedBrowser.location.hash, "#/shots/history/shot-one",
      "automatic selection gives a bare history link its selected recording URL");
    const linkedCompare = linkedDocument.getElementById("enable-shot-comparison");
    holdRecordingShot = linkedDocument.getElementById("compare-shot-picker").value;
    releaseHeldRecording = null;
    const comparisonId = holdRecordingShot;
    const comparisonReads = () => calls.filter(call =>
      call.operation === "recording" && call.args[0] === comparisonId).length;
    const beforeCompare = comparisonReads();
    linkedCompare.checked = true;
    const oldComparison = linkedCompare.dispatch("change");
    for (let attempt = 0; attempt < 100 && !releaseHeldRecording; ++attempt)
      await new Promise(resolve => setImmediate(resolve));
    assert.equal(typeof releaseHeldRecording, "function");
    await linkedApp.showView("monitor");
    const reopen = linkedBrowser.traverse(-1);
    holdRecordingShot = null;
    releaseHeldRecording();
    await Promise.all([oldComparison, reopen]);
    assert.equal(comparisonReads(), beforeCompare + 2,
      "Back opens its own comparison read even when the previous view's request is in flight");
    assert.equal(linkedDocument.getElementById("shot-comparison-charts").hidden, false);
    await linkedApp.showView("recipes");
    assert.equal(linkedBrowser.location.hash, "#/recipes");
    await linkedBrowser.openHash("#/broken/%zz");
    assert.equal(linkedBrowser.location.hash, "#/monitor");
    assert.equal(linkedDocument.getElementById("monitor-view").hidden, false);
    console.log("PASS stored shot history picker, full recordings, safe labels, and aligned comparison interaction");
  } finally {
    global.setInterval = oldSetInterval;
  }
}

async function testScaleControlsAndLiveReadings() {
  const document = new FakeDocument();
  const scalePosts = [], scaleReconciles = [];
  let shotReadCount = 0;
  let releaseStart = null, failState = false, unknownAction = null;
  let monotonicMs = 1000, heldStateMode = null, releaseHeldState = null;
  const value = {runtime_id: "runtime-scale", firmware_version: "test",
    machine: {sample_age_ms: 0, temperature_c: 94, target_temperature_c: 94,
      effective_target_temperature_c: 94, steam_mode: false, steam_mode_known: true,
      timer_state: "shot", heater_percent: 0, temperature_graph_60s: [],
      heater_graph_60s: [], monotonic_us: 19000000},
    transport: {state: "ready", generated_command_available: true},
    data_plane: {shot_live_phase: "tail", shot_live_id: "brew-1",
      shot_live_start_monotonic_us: 1000000, shot_live_has_machine_end: 1,
      shot_live_machine_end_us: 11000000, shot_live_has_cup_onset: 1,
      shot_live_cup_onset_us: 3000000, shot_live_scale_tail_reason: 2},
    scale: {state: "disabled", start_requested: false, connected: false,
      sample_valid: false, sample_fresh: false, candidates: [],
      tare: {state: "none"}}};
  const response = data => ({ok: true, status: 200, json: async () => data});
  const fetchImpl = async (url, options = {}) => {
    const parsed = new URL(url, "http://controller");
    const pathname = parsed.pathname;
    if (pathname.startsWith("/v1/shots")) {
      shotReadCount++;
      throw new Error("live scale polling must not query shot storage");
    }
    if (pathname === "/v1/state") {
      if (failState) throw new Error("controller offline");
      if (heldStateMode) {
        const mode = heldStateMode;
        heldStateMode = null;
        return new Promise((resolve, reject) => {
          releaseHeldState = () => mode === "reject" ?
            reject(new Error("controller poll failed")) : resolve(response(value));
        });
      }
      return response(value);
    }
    if (pathname === "/v1/config") return response({runtime_id: "runtime-scale",
      revision: 1, available: false, enabled: false, active: false, settings: {}});
    if (pathname === "/v1/logs") return response({files: []});
    if (pathname === "/v1/scale/actions" && options.method === "POST") {
      const body = JSON.parse(options.body);
      scalePosts.push(body);
      if (unknownAction === body.action) throw new Error("response lost after submission");
      if (body.action === "select" && body.scan_generation !== 17) {
        return {ok: false, status: 409, json: async () => ({error: {
          code: "stale_candidate", message: "candidate is no longer available"}})};
      }
      if (body.action === "start") {
        return new Promise(resolve => { releaseStart = () => {
          value.scale = {state: "selectable", start_requested: true,
            connected: false, sample_valid: false, sample_fresh: false,
            scan_generation: 17, candidates: [{candidate_id: 2,
              scan_generation: 17, name: "BOOKOO SC-U810080",
              address: "A1:B2:C3:D4:E5:F6", rssi: -48}],
            tare: {state: "none"}};
          resolve(response({state: "completed", action: "start",
            runtime_id: body.runtime_id, client_id: body.client_id,
            request_id: body.request_id}));
        }; });
      }
      if (body.action === "select") value.scale = {state: "connecting",
        start_requested: true, connected: false, sample_valid: false,
        sample_fresh: false, selected_device: {address: "A1:B2:C3:D4:E5:F6"},
        tare: {state: "none"}};
      if (body.action === "tare") value.scale.tare = {state: "submitted", request_id: 6};
      return response({state: "completed", action: body.action,
        runtime_id: body.runtime_id, client_id: body.client_id,
        request_id: body.request_id});
    }
    if (pathname.startsWith("/v1/scale/requests/")) {
      scaleReconciles.push({path: pathname, query: Object.fromEntries(parsed.searchParams)});
      return response({state: "not_found", request_id: pathname.split("/").at(-1)});
    }
    throw new Error("Unexpected scale browser request: " + pathname);
  };
  const oldSetInterval = global.setInterval;
  global.setInterval = () => 1;
  try {
    const app = boot(document, fetchImpl, FakeWorker,
      {getItem: () => null, setItem: () => {}},
      {monotonicNow: () => monotonicMs});
    for (let attempt = 0; attempt < 30 &&
        !document.getElementById("connection-status").textContent.includes("Connected"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(scalePosts.length, 0, "boot never starts BLE or sends a scale operation");
    assert.equal(document.getElementById("scale-weight").textContent, "Unavailable");
    assert.equal(document.getElementById("scale-link-state").textContent, "Bluetooth off");

    const startButton = document.getElementById("scale-start");
    const start = startButton.dispatch("click");
    startButton.dispatch("click");
    assert.equal(scalePosts.filter(item => item.action === "start").length, 1,
      "double-click while pending produces one explicit write");
    assert.equal(typeof releaseStart, "function");
    releaseStart(); await start;
    assert.equal(document.getElementById("scale-candidates").children.length, 1);
    const candidateButton = document.getElementById("scale-candidates").children[0].children[1];
    await candidateButton.dispatch("click");
    const selection = scalePosts.find(item => item.action === "select");
    assert.equal(selection.candidate_id, 2);
    assert.equal(selection.scan_generation, 17,
      "selection carries the candidate and its scan generation together");
    assert.match(document.getElementById("scale-selected-device").textContent,
      /A1:B2:C3:D4:E5:F6/);

    value.scale = {state: "ready", start_requested: true, connected: true,
      sample_valid: true, sample_fresh: true, sample_age_ms: 34,
      sample_sequence: 10, sample_received_us: 18000000, weight_cg: -125,
      reported_flow_cg_s: -8, scale_timer_ms: 27300, battery_percent: 70,
      smoothing: 1, raw_byte_18: 44, candidates: [],
      remembered_device: {address: "A1:B2:C3:D4:E5:F6"}, tare: {state: "none"}};
    await app.pollState();
    assert.equal(document.getElementById("scale-weight").textContent, "-1.25 g");
    assert.equal(document.getElementById("scale-flow").textContent, "-0.08 g/s");
    assert.equal(document.getElementById("scale-battery").textContent, "70%");
    assert.equal(document.getElementById("scale-telemetry-detail").textContent, "Smoothing on");
    assert.equal(document.getElementById("live-shot-machine-time").textContent, "10.0 s");
    assert.equal(document.getElementById("live-shot-cup-time").textContent, "16.0 s");
    assert.match(document.getElementById("live-shot-machine-state").textContent, /drip capture/);

    value.scale.sample_fresh = false;
    value.scale.sample_age_ms = 2400;
    value.scale.weight_cg = 950;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight").textContent, "9.50 g");
    assert.equal(document.getElementById("scale-weight-age").textContent,
      "Reading out of date");
    assert.match(document.getElementById("scale-telemetry-detail").textContent,
      /Last known · stale/);
    assert.equal(document.getElementById("scale-tare").disabled, true,
      "stale sample age cannot enable tare");
    value.scale.sample_fresh = true;
    value.scale.sample_age_ms = 34;
    value.scale.weight_cg = -125;

    heldStateMode = "resolve";
    const normalPoll = app.pollState();
    for (let attempt = 0; attempt < 20 && !releaseHeldState; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(typeof releaseHeldState, "function");
    monotonicMs += 1200;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight-age").textContent, "",
      "the ordinary poll interval preserves the stable scale subtitle");
    assert.equal(document.getElementById("scale-tare").disabled, true,
      "the visual grace period does not extend action freshness");
    releaseHeldState(); await normalPoll;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight-age").textContent, "");

    heldStateMode = "resolve";
    const delayedPoll = app.pollState();
    for (let attempt = 0; attempt < 20 && !releaseHeldState; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(typeof releaseHeldState, "function");
    monotonicMs += 7900;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight-age").textContent,
      "Reading out of date");
    assert.match(document.getElementById("scale-telemetry-detail").textContent,
      /Last known · stale · Smoothing on/,
      "client receipt age expires a sample during a delayed state poll");
    assert.equal(document.getElementById("scale-tare").disabled, true);
    releaseHeldState(); await delayedPoll;
    assert.equal(document.getElementById("scale-weight-age").textContent,
      "Reading out of date");
    assert.match(document.getElementById("scale-telemetry-detail").textContent,
      /Last known · stale · Smoothing on/,
      "a response near the state deadline cannot refresh an old sample's client age");
    assert.equal(document.getElementById("scale-tare").disabled, true);
    await app.pollState();
    assert.equal(document.getElementById("scale-weight-age").textContent, "",
      "a subsequent current state response restores fresh status");

    heldStateMode = "reject";
    const failedPoll = app.pollState();
    for (let attempt = 0; attempt < 20 && !releaseHeldState; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(typeof releaseHeldState, "function");
    monotonicMs += 1100;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight-age").textContent, "");
    releaseHeldState(); await failedPoll;
    assert.equal(document.getElementById("scale-weight").textContent, "Unavailable");
    assert.equal(document.getElementById("live-shot-machine-time").textContent, "—");
    assert.equal(document.getElementById("live-shot-cup-time").textContent, "—");
    assert.match(document.getElementById("live-shot-machine-state").textContent,
      /Controller status unavailable/);
    await app.pollState();
    assert.equal(document.getElementById("scale-weight").textContent, "-1.25 g",
      "a recovered controller publishes live readings again");
    assert.equal(document.getElementById("live-shot-machine-time").textContent, "10.0 s");

    value.scale = {state: "selectable", start_requested: true, connected: false,
      sample_valid: false, sample_fresh: false, scan_generation: 18,
      candidates: [{candidate_id: 2, scan_generation: 18,
        address: "A1:B2:C3:D4:E5:F6", name: "BOOKOO SC-U810080", rssi: -48}],
      tare: {state: "none"}};
    await app.pollState();
    const staleSelection = scalePosts.length;
    const staleReconciles = scaleReconciles.length;
    await document.getElementById("scale-candidates").children[0].children[1].dispatch("click");
    assert.equal(scalePosts.length, staleSelection + 1);
    assert.equal(scalePosts.at(-1).scan_generation, 18);
    assert.equal(scaleReconciles.length, staleReconciles,
      "a definitive stale-candidate response is shown without reconciliation or resend");
    assert.match(document.getElementById("scale-action-status").textContent,
      /candidate is no longer available/);
    value.scale = {state: "ready", start_requested: true, connected: true,
      sample_valid: true, sample_fresh: true, sample_age_ms: 34,
      sample_sequence: 10, sample_received_us: 18000000, weight_cg: -125,
      reported_flow_cg_s: -8, scale_timer_ms: 27300, battery_percent: 70,
      smoothing: 1, raw_byte_18: 44, candidates: [],
      remembered_device: {address: "A1:B2:C3:D4:E5:F6"}, tare: {state: "none"}};
    await app.pollState();

    unknownAction = "scan";
    const postsBeforeUnknown = scalePosts.length;
    await document.getElementById("scale-scan").dispatch("click");
    assert.equal(scalePosts.length, postsBeforeUnknown + 1,
      "an ambiguous scan outcome is never automatically resent");
    assert.equal(scaleReconciles.length, 1);
    assert.equal(scaleReconciles[0].query.runtime_id, "runtime-scale");
    assert.equal(scaleReconciles[0].query.client_id, scalePosts.at(-1).client_id);
    assert.match(document.getElementById("scale-action-status").textContent, /not resent/);
    unknownAction = null;

    await document.getElementById("scale-tare").dispatch("click");
    assert.equal(scalePosts.filter(item => item.action === "tare").length, 1,
      "manual tare is one explicit request");
    assert.equal(document.getElementById("scale-tare-status").textContent,
      "Tare submitted · waiting for transport");
    value.scale.tare = {state: "verified", request_id: 6};
    value.scale.weight_cg = 0;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight").textContent, "0.00 g",
      "fresh observed zero is rendered as zero, distinct from unavailable");
    assert.match(document.getElementById("scale-tare-status").title,
      /does not prove.*caused it/);

    unknownAction = "tare";
    const tarePostsBeforeUnknown = scalePosts.filter(item => item.action === "tare").length;
    await document.getElementById("scale-tare").dispatch("click");
    assert.equal(scalePosts.filter(item => item.action === "tare").length,
      tarePostsBeforeUnknown + 1);
    assert.equal(document.getElementById("scale-tare").disabled, false,
      "a visible unknown disposition permits another explicit manual request");
    assert.match(document.getElementById("scale-tare-status").textContent,
      /HTTP outcome is unknown/);
    await app.pollState();
    assert.equal(scalePosts.filter(item => item.action === "tare").length,
      tarePostsBeforeUnknown + 1, "polling an unknown disposition never resends the tare");
    value.scale.tare = {state: "unknown", request_id: 7};
    await app.pollState();
    assert.match(document.getElementById("scale-tare-status").textContent, /unknown/);
    assert.equal(document.getElementById("scale-tare").disabled, false,
      "a visible terminal unknown disposition permits a later explicit request");
    unknownAction = null;

    value.scale = {state: "reconnecting", start_requested: true, connected: false,
      sample_valid: false, sample_fresh: false, weight_cg: null,
      reported_flow_cg_s: null, tare: {state: "unknown"}};
    await app.pollState();
    assert.equal(document.getElementById("scale-weight").textContent, "Unavailable");
    assert.equal(document.getElementById("scale-flow").textContent, "Unavailable");
    assert.match(document.getElementById("scale-tare-status").textContent, /unknown/);
    failState = true;
    await app.pollState();
    assert.equal(document.getElementById("scale-weight").textContent, "Unavailable",
      "controller loss clears a formerly fresh value instead of freezing it on screen");
    assert.equal(document.getElementById("scale-link-state").textContent, "Controller offline");
    assert.equal(shotReadCount, 0,
      "live scale and shot summaries are read from /v1/state without database queries");

    failState = false;
    value.scale = {state: "ready", start_requested: true, connected: true,
      sample_valid: true, sample_fresh: true, sample_age_ms: 20,
      weight_cg: 125, reported_flow_cg_s: 6, scale_timer_ms: 12000,
      battery_percent: 70, smoothing: 1, candidates: [], tare: {state: "none"}};
    const reloadDocument = new FakeDocument();
    const actionsBeforeReload = scalePosts.length;
    boot(reloadDocument, fetchImpl, FakeWorker,
      {getItem: () => null, setItem: () => {}},
      {monotonicNow: () => monotonicMs});
    for (let attempt = 0; attempt < 30 &&
        !reloadDocument.getElementById("connection-status").textContent.includes("Connected"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(reloadDocument.getElementById("scale-link-state").textContent, "Scale connected",
      "a reload displays native readiness");
    assert.equal(scalePosts.length, actionsBeforeReload,
      "restoring a connected dashboard never starts or mutates Bluetooth automatically");
    console.log("PASS scale start, candidate selection, single-write reconciliation, tare status, and fresh live state");
  } finally {
    global.setInterval = oldSetInterval;
  }
}

async function testIncrementalLiveGraphsAndSessionIsolation() {
  const document = new FakeDocument();
  const urls = [];
  const stateDeadlines = [];
  let lastDeadline = null;
  let abortNextState = false;
  let stateIndex = 0;
  let delayedState = false;
  let resolveDelayedState = null;
  const response = value => ({ok: true, status: 200, json: async () => value});
  const taskChartRows = Array.from({length: 76},
    () => [65535, 255, 255, 254, 254]);
  taskChartRows[0][4] = 75;
  [[0, 90, 10, 30], [1, 91, 20, 40]].forEach(([index, temperature, heat, flow]) => {
    taskChartRows[index][0] = Math.round(temperature * 10);
    taskChartRows[index][1] = heat;
    taskChartRows[index][2] = flow;
  });
  const state = (runtimeId, cursor, temperature, flow, baseUs) => ({
    runtime_id: runtimeId,
    machine: {sample_age_ms: 0, monotonic_us: baseUs,
      temperature_c: 92, target_temperature_c: 94,
      effective_target_temperature_c: 94, steam_mode: false,
      steam_mode_known: true, timer_state: "ready", timer_text: "READY",
      heater_percent: 50, extraction_windows: []},
    transport: {state: "running", generated_command_available: true},
    data_plane: {shot_live_phase: "idle"},
    task_view: {view: "brew", machine_on: true, ready: false, cold: false,
      temperature_c: 91, temperature_fresh: true, target_temperature_c: 94,
      recipe: {id: "recipe-a", revision: 1, name: "Espresso",
        coffee_weight_g: 18, target_output_g: 36, target_time_s: 28,
        target_temperature_c: 94, preinfusion_enabled: true,
        preinfusion_start_percent: 26,
        preinfusion_target_pressure_mbar: 3000, bloom_duration_s: 5},
      recipes: [], recipe_override: true,
      recipe_index: 1, recipe_count: null, recipe_page_count: 0,
      history_index: 1, history_count: null, history_page_count: 0,
      history_items: [], history_detail: null, total_duration_s: 2.3,
      trace_observed_span_s: 14.6, pump_start_s: 12.3,
      coffee_duration_s: null, average_flow_g_s: null,
      chart_trace: {schema: "coffee-task-trace-v1",
        units: ["deci_c", "percent", "centi_g_s", "percent", "decibar"],
        bins: 76, target_s: 50, revision: 1,
        rows: taskChartRows.map(row => row.slice())},
      preinfusion_enabled: true, bloom_start_s: 5, bloom_end_s: 10,
      normal_brew_start_s: null,
      bluetooth_state: "ready", bluetooth_connected: true},
    graphs: {cursor, base_monotonic_us: baseUs,
      temperature, flow},
  });
  const states = [
    state("runtime-one", "1~runtime-one~1~2~1~2", {
      epoch: 1, sequence: 2, head_us: 2000000, full: true,
      points: [[-1000, 90, 10], [0, 91, 20]],
    }, {epoch: 1, revision: 2, full: true,
      points: [[-1000, 0.3, 1, 1], [0, 0.4, 2, 2]]}, 2000000),
    state("runtime-one", "1~runtime-one~1~3~1~3", {
      epoch: 1, sequence: 3, head_us: 2200000, full: false,
      points: [[0, 92, 50]],
    }, {epoch: 1, revision: 3, full: false,
      points: [[0, 0.5, 3, 2]]}, 2200000),
    state("runtime-one", "1~runtime-one~1~3~1~3", {
      epoch: 1, sequence: 3, head_us: 2200000, full: false, points: [],
    }, {epoch: 1, revision: 3, full: false, points: []}, 2200000),
    state("runtime-two", "1~runtime-two~1~1~1~1", {
      epoch: 1, sequence: 1, head_us: 5000000, full: true,
      points: [[0, 85, 0]],
    }, {epoch: 1, revision: 1, full: true,
      points: [[0, 0.6, 1, 1]]}, 5000000),
  ];
  Object.assign(states[1].task_view, {trace_observed_span_s: 29.3,
    total_duration_s: 15.5, normal_brew_start_s: 3.2,
    brewing_time: 12.3, finishing_time: 1.5});
  states[1].task_view.chart_trace.rows[42] = [940, 0, 0, 0, 0];
  states[0].network = {connected: true};
  states[0].pressure = {state: "connected", bus_available: true,
    connected: true, sample_valid: true, sample_fresh: true,
    filtered_pressure_bar: 15.8, calibration_state: "uncommissioned"};
  states[1].pressure = {state: "stale", bus_available: true,
    connected: false, sample_valid: true, sample_fresh: false,
    filtered_pressure_bar: null, calibration_state: "uncommissioned"};
  states[0].task_view.pump_strength = {
    target_percent: 60, requested_percent: 60, accepted_percent: 55,
    reported_percent: 54, recipe_percent: 73, source: "recipe",
    readiness: "waiting", calibration_ready: false, connected: true,
    error: null, pending: true, output_unknown: false, frequency_hz: null,
    manual_override: false,
    action_context: {kind: "shot", shot_id: "fixture-shot-a",
      recipe_id: "recipe-a", recipe_revision: 1}};
  states[1].task_view.pump_strength = {
    target_percent: 73, requested_percent: null, accepted_percent: 73,
    reported_percent: 73, recipe_percent: 73, source: "recipe",
    readiness: "ready", calibration_ready: true, connected: true,
    error: null, pending: false, output_unknown: false, frequency_hz: 50,
    manual_override: false,
    action_context: {kind: "shot", shot_id: "fixture-shot-a",
      recipe_id: "recipe-a", recipe_revision: 1}};
  const fetchImpl = async (url, options) => {
    urls.push(String(url));
    const parsed = new URL(url, "http://controller");
    if (parsed.pathname === "/v1/state") {
      stateDeadlines.push(lastDeadline);
      if (abortNextState) {
        return new Promise((_, reject) => options.signal.addEventListener("abort", () =>
          reject(Object.assign(new Error("aborted"), {name: "AbortError"}))));
      }
      if (delayedState) {
        delayedState = false;
        return new Promise(resolve => { resolveDelayedState = resolve; });
      }
      return response(states[stateIndex++]);
    }
    if (parsed.pathname === "/v1/logs") return response({files: []});
    throw new Error("Unexpected browser test request: " + parsed.pathname);
  };
  const oldSetInterval = global.setInterval;
  const oldSetTimeout = global.setTimeout;
  global.setInterval = () => 1;
  global.setTimeout = (callback, milliseconds, ...args) => {
    lastDeadline = milliseconds;
    return oldSetTimeout(callback, abortNextState ? 0 : milliseconds, ...args);
  };
  try {
    const app = boot(document, fetchImpl, FakeWorker,
      {getItem: () => null, setItem: () => {}});
    for (let attempt = 0; attempt < 20 && !urls.some(url =>
      new URL(url, "http://controller").pathname === "/v1/logs"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    const temperatureValues = () =>
      document.getElementById("live-chart").chartConfig.series[0].values[1];
    const temperatureTimes = () =>
      document.getElementById("live-chart").chartConfig.series[0].values[0];
    const heaterValues = () =>
      document.getElementById("live-chart").chartConfig.series[1].values[1];
    const flowValues = () =>
      document.getElementById("live-chart").chartConfig.series[2].values[1];
    const taskChart = document.getElementById("live-chart").chart;
    assert.equal(document.getElementById("header-pump").dataset.state,
      "unsynced", "a connected UART stays amber until startup GET zero is confirmed");
    assert.equal(document.getElementById("header-pump").title,
      "Pump unsynced");
    assert.equal(document.getElementById("header-pressure").dataset.state,
      "connected");
    assert.match(document.getElementById("header-pressure").title,
      /15.8 bar.*calibration uncommissioned/);
    assert.equal(document.getElementById("task-pump-request").textContent,
      "60%", "the live shot shows the requested pump level");
    assert.equal(document.getElementById("task-pressure").textContent,
      "15.8bar", "the live shot shows only fresh pressure status");
    assert.equal(document.getElementById("task-live-metrics").hidden, false,
      "the live pump/pressure pair is shown together");
    assert.deepEqual(temperatureValues().slice(0, 2), [90, 91]);
    assert.ok(temperatureValues().slice(2).every(value => value === null),
      "unobserved prepared bins remain visible gaps");
    assert.equal(temperatureTimes()[0], 0);
    assert.equal(temperatureTimes().at(-1), 50,
      "the graph shows normal-brew target time after the shot-start offset");
    assert.deepEqual(document.getElementById("live-chart").chartConfig.options.phases
      .map(({label, start, end}) => ({label, start, end})),
      [{label: "Preheat", start: 0, end: 12.3},
        {label: "Preinfusion", start: 12.3, end: 14.6}],
      "live shading extends only through the current phase");
    const stageButtons = () => {
      const labels = [];
      function collect(node) {
        if (node.tagName === "button" && node["aria-label"]) labels.push(node["aria-label"]);
        node.children.forEach(collect);
      }
      collect(document.getElementById("task-shot-inspector"));
      return labels;
    };
    assert.ok(stageButtons().includes("Preinfusion · 2.300 s"));
    assert.deepEqual(heaterValues().slice(0, 2), [10, 20]);
    assert.deepEqual(flowValues().slice(0, 2), [0.3, 0.4]);
    assert.equal(taskChart.options.scales.flow.min, 0);
    assert.equal(taskChart.options.scales.flow.max, 2.5);
    assert.equal(taskChart.options.series[1].stroke, "#527c6c",
      "temperature uses the green task-view accent");
    assert.equal(taskChart.options.axes[1].stroke, "#527c6c",
      "temperature scale labels match the temperature trace");
    assert.equal(taskChart.options.series[3].stroke, "#54768b",
      "flow keeps its distinct blue accent");
    assert.equal(taskChart.options.series[4].stroke, "#c14a90",
      "pressure has a distinct magenta series");
    assert.equal(document.getElementById("live-chart").chart.options.scales.pressure.min, 0);
    assert.equal(document.getElementById("live-chart").chart.options.scales.pressure.max, 12);
    const pressureAxis = taskChart.options.axes.find(axis =>
      axis.scale === "pressure");
    assert.ok(pressureAxis, "pressure has a dedicated outside plot axis");
    assert.equal(pressureAxis.side, 3, "pressure labels sit on the left");
    assert.equal(pressureAxis.size(taskChart), 0,
      "the live pressure labels share the temperature gutter on mobile");
    assert.equal(pressureAxis.stroke, "#c14a90",
      "pressure scale labels match the pressure trace");
    assert.deepEqual(pressureAxis.values(taskChart, [0, 6, 12]),
      ["0bar", "6bar", "12bar"]);
    const pressureValues = document.getElementById("live-chart").chartConfig.series
      .find(item => item.scale === "pressure").values[1];
    assert.deepEqual(pressureValues, [7.5],
      "the TaskView pressure trace reaches the chart data");
    assert.deepEqual(taskChart.options.axes.map(axis => axis.scale || "x/y"),
      ["x/y", "x/y", "pressure", "heat", "flow"]);

    await app.pollState();
    assert.deepEqual(stageButtons(), ["Preheat · 12.300 s", "Preinfusion · 3.200 s",
      "Brewing · 12.300 s", "Finishing · 1.500 s"]);
    assert.deepEqual(document.getElementById("live-chart").chartConfig.options.phases
      .map(({label, start, end}) => ({label, start, end})),
      [{label: "Preheat", start: 0, end: 12.3},
        {label: "Preinfusion", start: 12.3, end: 15.5},
        {label: "Brewing", start: 15.5, end: 27.8},
        {label: "Finishing", start: 27.8, end: 29.3}],
      "the live Monitor separates the frozen machine phase from growing finishing");
    const monitorChart = document.getElementById("live-chart").chartConfig;
    const monitorTailIndex = monitorChart.series[0].values[0].indexOf(28);
    assert.notEqual(monitorTailIndex, -1);
    assert.equal(monitorChart.series[0].values[1][monitorTailIndex], 94);
    assert.equal(monitorChart.series[1].values[1][monitorTailIndex], 0);
    const monitorFlow = monitorChart.series.find(item => item.scale === "flow");
    const monitorFlowIndex = monitorFlow.values[0].indexOf(28);
    assert.notEqual(monitorFlowIndex, -1,
      "a real finishing flow zero reaches the live Monitor series");
    assert.equal(monitorFlow.values[1][monitorFlowIndex], 0);
    const monitorPump = monitorChart.series.find(item => item.label === "Pump request");
    const monitorPumpIndex = monitorPump.values[0].indexOf(28);
    assert.notEqual(monitorPumpIndex, -1);
    assert.equal(monitorPump.values[1][monitorPumpIndex], 0);
    const monitorPressure = monitorChart.series.find(item => item.scale === "pressure");
    const monitorPressureIndex = monitorPressure.values[0].indexOf(28);
    assert.notEqual(monitorPressureIndex, -1);
    assert.equal(monitorPressure.values[1][monitorPressureIndex], 0);
    assert.equal(document.getElementById("task-pressure").textContent, "—",
      "a stale pressure sample is not reused as a live shot value");
    assert.equal(document.getElementById("header-wifi").dataset.state, "connected",
      "cursor snapshots preserve the last complete Wi-Fi state");
    assert.equal(document.getElementById("header-pump").dataset.state, "synced",
      "the pump turns green only after frequency and GET-zero calibration evidence");
    assert.equal(document.getElementById("header-pressure").dataset.state, "stale",
      "the pressure indicator never reuses a stale sample");
    const secondStateUrl = new URL(urls.filter(url =>
      new URL(url, "http://controller").pathname === "/v1/state")[1],
      "http://controller");
    const initialCursor = "1~runtime-one~1~2~1~2";
    assert.equal(secondStateUrl.searchParams.get("cursor"), initialCursor,
      "the next poll sends the exact cursor returned by the initial load");
    assert.ok(urls.filter(url => new URL(url, "http://controller").pathname ===
      "/v1/state")[1].endsWith("?cursor=" + initialCursor),
      "the browser URL encoding leaves the complete cursor wire-safe");
    assert.deepEqual(stateDeadlines.slice(0, 2), [8000, 8000],
      "initial and cursor state requests share the bounded liveness deadline");
    assert.deepEqual(temperatureValues().slice(0, 2), [90, 91],
      "cursor deltas do not replace the controller-prepared shot trace");
    assert.deepEqual(heaterValues().slice(0, 2), [10, 20]);
    assert.deepEqual(flowValues().slice(0, 2), [0.3, 0.4]);

    await app.pollState();
    assert.deepEqual(temperatureValues().slice(0, 2), [90, 91],
      "an unchanged diagnostic cursor leaves the task trace intact");
    assert.deepEqual(flowValues().slice(0, 2), [0.3, 0.4]);
    assert.equal(document.getElementById("header-pump").dataset.state,
      "disconnected", "missing current link evidence removes the green state");

    delayedState = true;
    const oldPoll = app.pollState();
    for (let attempt = 0; attempt < 20 && !resolveDelayedState; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(typeof resolveDelayedState, "function");
    states[3].machine.timer_state = "cleaning";
    states[3].machine.timer_text = "CLEANING";
    await app.connect("http://new-controller", "");
    assert.equal(document.getElementById("machine-state").textContent,
      "cleaning", "the browser preserves the native cleaning timer state");
    assert.equal(document.getElementById("machine-timer").textContent,
      "CLEANING", "the browser shows the cleaning status text");
    assert.deepEqual(temperatureValues().slice(0, 2), [90, 91],
      "a runtime change retains only the new controller task snapshot");
    assert.deepEqual(flowValues().slice(0, 2), [0.3, 0.4]);
    const newStateUrl = new URL(urls.filter(url =>
      new URL(url, "http://controller").pathname === "/v1/state").at(-1),
      "http://controller");
    assert.equal(newStateUrl.searchParams.get("cursor"), null,
      "a new connection begins with a bounded full graph baseline");

    const oldResponse = state("runtime-one", "1~runtime-one~1~4~1~4", {
      epoch: 1, sequence: 4, head_us: 3000000, full: false,
      points: [[0, 93, 60]],
    }, {epoch: 1, revision: 4, full: false,
      points: [[0, 0.7, 4, 2]]}, 3000000);
    resolveDelayedState(response(oldResponse));
    await oldPoll;
    assert.deepEqual(temperatureValues().slice(0, 2), [90, 91],
      "a late response from the prior connection cannot contaminate the new task trace");
    assert.deepEqual(flowValues().slice(0, 2), [0.3, 0.4]);
    abortNextState = true;
    await app.pollState();
    assert.equal(stateDeadlines.at(-1), 8000);
    assert.equal(document.getElementById("connection-status").textContent,
      "Reconnecting · Controller health check timed out.",
      "a stalled cursor request follows the existing controller liveness error path");

    // Ready history arrives in milliseconds; its visible window is in seconds.
    // A nonzero sample age also covers polls between the one-second samples.
    abortNextState = false;
    const readyState = (cursor, temperature, baseUs, ageUs) => {
      const value = state("runtime-ready", cursor, temperature,
        {epoch: 1, revision: 0, full: true, points: []}, baseUs);
      value.task_view.view = "ready";
      value.task_view.ready = true;
      value.machine.monotonic_us += ageUs;
      return value;
    };
    const readyPoints = Array.from({length: 60}, (_, index) =>
      [(index - 59) * 1000, 90 + index / 10, index]);
    states.push(
      readyState("ready-full", {epoch: 1, sequence: 60, full: true,
        points: readyPoints}, 60000000, 250000),
      readyState("ready-delta", {epoch: 1, sequence: 61, full: false,
        points: [[0, 96, 60]]}, 61000000, 250000),
      readyState("ready-unchanged", {epoch: 1, sequence: 61, full: false,
        points: []}, 61500000, 0));
    await app.connect("http://ready-controller", "");
    assert.deepEqual(temperatureTimes(), readyPoints.map(point => point[0] / 1000 - .25),
      "full ready history occupies the seconds axis rather than disappearing off-screen");
    const heaterTimes = () =>
      document.getElementById("live-chart").chartConfig.series[1].values[0];
    assert.deepEqual(heaterTimes(), temperatureTimes());
    assert.deepEqual(heaterValues(), readyPoints.map(point => point[2]));
    const readyChart = document.getElementById("live-chart").chart;
    await app.pollState();
    assert.deepEqual(temperatureTimes(), readyPoints.map((_, index) => index - 59.25));
    assert.deepEqual(heaterTimes(), temperatureTimes());
    assert.equal(temperatureValues().at(-1), 96);
    assert.equal(heaterValues().at(-1), 60);
    await app.pollState();
    assert.deepEqual(temperatureTimes(), readyPoints.map((_, index) => index - 59.5),
      "an empty delta retains both traces and advances their age in seconds");
    assert.deepEqual(heaterTimes(), temperatureTimes());
    assert.equal(heaterValues().at(-1), 60);
    assert.equal(document.getElementById("live-chart").chart, readyChart,
      "ready polls update the existing chart");
  } finally {
    global.setInterval = oldSetInterval;
    global.setTimeout = oldSetTimeout;
  }
}

async function testTaskViewBrowserActionsRecipesAndWake() {
  const document = new FakeDocument(shippedHtmlIds);
  const calls = [];
  const taskActions = [];
  const recipeRequests = [];
  const stopRequests = [];
  const directControlActions = [];
  const wakeRequests = [];
  const wakeConfigRequests = [];
  const storageWrites = [];
  const recipePage = [
    {id: "fixture-espresso", revision: 3, name: "Pinoro",
      coffee_kind: "espresso", coffee_beans: "Pinoro", coffee_weight_g: 20,
      grind_number: 9, grind_letter: "E", target_time_s: 30,
      target_output_g: 40, target_temperature_c: 94,
      pump_strength_percent: 73, preinfusion_enabled: false,
      preinfusion_start_percent: 30,
      preinfusion_target_pressure_mbar: 3000, bloom_duration_s: 5,
      is_unspecified: false},
    {id: "fixture-lungo", revision: 2, name: "Lungo",
      coffee_kind: "lungo", coffee_beans: "House blend", coffee_weight_g: 18,
      grind_number: 10, grind_letter: "E", target_time_s: 38,
      target_output_g: 50, target_temperature_c: 92,
      pump_strength_percent: 68, preinfusion_enabled: false,
      preinfusion_start_percent: 30,
      preinfusion_target_pressure_mbar: 3000, bloom_duration_s: 5,
      is_unspecified: false},
  ];
  const taskChartRows = Array.from({length: 76},
    () => [65535, 255, 255, 254, 254]);
  const setTrace = (index, temperature, heat, flow) => {
    const row = taskChartRows[index];
    row[0] = Math.round(temperature * 10);
    row[1] = heat;
    row[2] = flow;
  };
  setTrace(0, 92, 20, 30); setTrace(1, 93, 0, 50);
  setTrace(2, 94, 0, 255); setTrace(3, 94, 101, 251);
  taskChartRows[0][3] = 75; taskChartRows[1][3] = 43;
  let graphMask = 0x1f, graphRevision = 0, graphState = "default", graphJob = null;
  const graphRequests = [];
  const graphSettingsSnapshot = () => ({runtime_id: "runtime-task",
    mask: graphMask, revision: graphRevision, state: graphState,
    error: graphState === "corrupt" ? "invalid_graph_mask" : null,
    job: graphJob && {...graphJob}});
  let taskMode = "ready", recipeIndex = 0, recipeOverride = true;
  let shotHistoryRevision = 0;
  const shotStatisticsRequests = [];
  let selectedRecipe = {...recipePage[0], target_time_s: 30, name: "Pinoro"};
  let pinnedRecipe = null;
  const recipeRecords = new Map(recipePage.map(recipe => [recipe.id + ":" + recipe.revision, recipe]));
  const recipeJobs = new Map();
  const latestRecipes = () => [...new Map([...recipeRecords.values()]
    .map(recipe => [recipe.id, recipe])).values()];
  const newRecipeJob = (value, error = null) => {
    const id = nativeRecipeJob++;
    recipeJobs.set(id, error ? {state: "failed", error} : {state: "completed", value});
    return response({job_id: id, state: "queued"}, 202);
  };
  let pumpIdleGeneration = 11, pumpIdleRequestValid = false;
  let pumpIdleApplyPending = false, pumpReportedPercent = 0;
  let pumpReadbackValid = true, pumpNextReadback = null;
  let pumpCalibrationReady = true;
  let pumpShotActive = false, pumpShotId = "fixture-shot-1";
  let pumpActiveOverride = null, pumpDesiredPercent = 100;
  let pumpAcknowledgedValid = true, pumpAcknowledgedPercent = 100;
  let pumpSetAckUncertain = false, pumpRecoveryPending = false;
  let holdPumpUpdate = false, releasePumpUpdate = null;
  let flowMetricsAvailable = true;
  let steamOverrideEnabled = true, steamOverrideActive = true;
  let wakeConfigured = false, outputStopEnabled = true, outputStopRevision = 1;
  let machinePowerSettings = {runtime_id: "runtime-task", enabled: true,
    host: "", expected_device_id: "", no_shot_minutes: 60,
    after_shot_minutes: 15, revision: 4};
  let failMachinePowerSave = false;
  const machinePowerRequests = [], machinePowerActivity = [];
  let outputStopRunout = 0, outputStopDelay = 500;
  let outputStopLast = {state: "none"};
  let returnPendingStopUpdate = false, pendingStopUpdate = null;
  let releaseStopUpdate = null, holdStopUpdate = false;
  let targetFlowEnabled = true, targetFlowDelay = 2750, targetFlowRevision = 0;
  let targetFlowSettings = {enabled: true, delay_ms: 2750,
    drive_exponent: 1.7822627,
    pressure_coefficient_per_bar: 0.1591696,
    delay_learning_rate: 0.1, log_flow_observation_noise_sd: 0.08,
    learning_window_shots: 10, max_pressure_mbar: 9000,
    handoff_pressure_mbar: 4000,
    flow_curve_cg_s: Array.from({length: 10}, (_, index) => (index + 1) * 100),
    pressure_curve_mbar: Array.from({length: 10}, (_, index) => (index + 1) * 1000)};
  let targetFlowPersistenceState = "default", targetFlowLastRequest = null;
  let targetFlowShotId = null, targetFlowShotEnabled = false;
  let targetFlowShotDelay = 2750;
  let targetFlowShotSettings = null;
  const targetFlowRequests = [];
  const targetFlowCalibrationRequests = [];
  let targetFlowCalibration = {state: "idle", kind: null,
    drive_percent: 0, point_index: 0};
  let releaseTargetFlowUpdate = null, holdTargetFlowUpdate = false;
  let nativeRecipeJob = 31, failWake = true, loseRecipeResponse = false;
  const autoEntry = extra => ({mode: "auto", remaining_ms: 0,
    client_id: null, ...(extra || {})});
  let directSignals = Object.fromEntries(DIRECT_SIGNALS.map(signal =>
    [signal.name, autoEntry()]));
  let directHeat = autoEntry({percent: null});
  const directReceipts = [];
  let taskShotStartUtcUs = 1792861200000000;
  const directSnapshot = () => ({available: true, runtime_id: "runtime-task",
    profile_revision: "fixture-profile", lease_ms: 10000,
    heat_lease_ms: 10000,
    signals: Object.fromEntries(Object.entries(directSignals).map(([name, value]) =>
      [name, {...value}])), heat: {...directHeat},
    requests: directReceipts.slice(-16).map(value => ({...value}))});
  const applyDirectControl = body => {
    const previous = directReceipts.find(item => item.client_id === body.client_id &&
      item.request_id === body.request_id);
    if (previous) {
      const value = directSnapshot();
      value.request_id = body.request_id;
      value.result = {state: "accepted"};
      value.duplicate = true;
      return value;
    }
    const target = body.signal === "heater_request" ? directHeat : directSignals[body.signal];
    if (body.action === "set" && target) {
      target.mode = body.value === "auto" ? "auto" :
        body.signal === "heater_request" ? "manual" : body.value;
      target.remaining_ms = target.mode === "auto" ? 0 : 10000;
      target.client_id = target.mode === "auto" ? null : body.client_id;
      if (body.signal === "heater_request") target.percent =
        body.value === "auto" ? null : body.value;
    } else if (body.action === "release") {
      for (const entry of [...Object.values(directSignals), directHeat]) {
        if (entry.client_id === body.client_id) {
          entry.mode = "auto"; entry.remaining_ms = 0; entry.client_id = null;
          if (entry === directHeat) entry.percent = null;
        }
      }
    } else if (body.action === "renew") {
      for (const entry of [...Object.values(directSignals), directHeat]) {
        if (entry.client_id === body.client_id) entry.remaining_ms = 10000;
      }
    }
    directReceipts.push({request_id: body.request_id, client_id: body.client_id,
      state: "accepted"});
    directControlActions.push({...body});
    const value = directSnapshot();
    value.request_id = body.request_id;
    value.result = {state: "accepted"};
    return value;
  };
  const taskSnapshot = () => {
    const isCold = taskMode === "cold";
    const cooling = taskMode === "cooling";
    const cleaningMode = ["cleaning", "steam-cleaning", "cleaning-history",
      "cleaning-result", "cleaning-standby"].includes(taskMode);
    const steamMode = ["steam", "steam-shot", "steam-cleaning"].includes(taskMode);
    const cleaningView = taskMode === "cleaning-history" ? "history" :
      taskMode === "cleaning-result" ? "result" :
      taskMode === "cleaning-standby" ? "standby" : null;
    const view = cleaningView ||
      (taskMode === "steam" || taskMode === "steam-cleaning" ||
       taskMode === "cleaning" || isCold || cooling ? "ready" :
       taskMode === "steam-shot" ? "brew" : taskMode);
    let recipe = view === "recipes" ? recipePage[recipeIndex % recipePage.length] : selectedRecipe;
    if (["brew", "result", "history"].includes(view) && pinnedRecipe) recipe = pinnedRecipe;
    if (taskMode === "legacy") recipe = {id: "unspecified", revision: 1,
      name: "Unspecified", is_unspecified: true, coffee_kind: null,
      coffee_beans: null, coffee_weight_g: null, grind_number: null,
      grind_letter: null, target_time_s: null, target_output_g: null,
      target_temperature_c: null};
    if (taskMode === "multibyte") recipe = {...selectedRecipe, name: "☕️".repeat(20)};
    const shotView = ["brew", "result", "history"].includes(view);
    const pump = pumpStrengthSnapshot();
    const traceTargetSeconds = Number.isFinite(recipe.target_time_s) ?
      (recipe.preinfusion_enabled ?
        Math.ceil((recipe.target_time_s + 20) / 5) * 5 : recipe.target_time_s) : 30;
    return {view, machine_on: view !== "standby", ready: !isCold && !cooling && view !== "brew",
      temperature_status: isCold ? "PREHEATING" : cooling ? "COOLING DOWN" : "READY",
      cold: isCold, temperature_c: isCold ? 91.5 : cooling ? 98 : taskMode === "steam" ? 124.8 : 94.2,
      temperature_fresh: true, monotonic_us: 20000000,
      on_since_us: isCold ? 20000000 - 11 * 60 * 1000000 : 20000000,
      target_temperature_c: Number.isFinite(recipe.target_temperature_c) ?
        recipe.target_temperature_c : null,
      recipe: {...recipe}, recipes: view === "recipes" ? recipePage.map(item => ({...item})) : [],
      pump_strength: pump,
      recipe_override: recipeOverride, recipe_index: recipeIndex + 1,
      recipe_count: null, recipe_page_count: view === "recipes" ? recipePage.length : 0,
      history_index: 1, history_count: null, history_page_count: 1,
      history_items: view === "history" ? [{id: "shot-history-1"}] : [],
      history_detail: ["history", "result"].includes(view) ? {
        recipe: {...selectedRecipe},
        start_monotonic_us: 1000000,
        end_monotonic_us: 20000000,
        bloom_start_us: selectedRecipe.preinfusion_enabled ? 6000000 : null,
        bloom_end_us: selectedRecipe.preinfusion_enabled ? 11000000 : null,
        normal_brew_start_us: selectedRecipe.preinfusion_enabled ? 11000000 : null,
        start_utc_us: taskShotStartUtcUs,
      } : null,
      history_loading: false, query_error: null, last_action: null,
      timer_state: cleaningMode ? "cleaning" :
        view === "brew" ? "shot" : view === "result" || cooling ? "last-shot" : isCold ? "warming" : "ready",
      cleaning_flush_count: cleaningMode ? 2 : 0,
      cleaning_flush_count_uncertain: cleaningMode,
      steam_mode: steamMode, steam_mode_known: true,
      steam_override_enabled: steamOverrideEnabled,
      steam_override_active: steamOverrideActive,
      heater_percent: steamMode ? 42 : 20,
      total_duration_s: shotView ? 18 : null,
      coffee_duration_s: shotView ? 11 : null,
      average_flow_g_s: shotView && flowMetricsAvailable ? 2.3 : null,
      chart_trace: {schema: "coffee-task-trace-v1",
        units: ["deci_c", "percent", "centi_g_s", "percent", "decibar"],
        bins: taskChartRows.length, target_s: traceTargetSeconds, revision: 2,
        rows: taskChartRows.map(row => row.slice())},
      preinfusion_enabled: recipe.preinfusion_enabled === true,
      bloom_start_s: shotView && recipe.preinfusion_enabled ? 5 : null,
      bloom_end_s: shotView && recipe.preinfusion_enabled ? 10 : null,
      normal_brew_start_s: shotView && recipe.preinfusion_enabled ? 10 : null,
      preinfusion_failure_reason: null,
      preinfusion_stop_request_failed: false,
      graph_mask: graphMask,
      graph_mask_revision: graphRevision, graph_mask_state: graphState,
      graph_mask_error: graphState === "corrupt" ? "invalid_graph_mask" : null,
      bluetooth_connected: true, bluetooth_state: "ready"};
  };
  const pumpStrengthSnapshot = () => {
    const active = taskMode === "brew" || taskMode === "steam-shot" ||
      taskMode === "trace-gaps";
    if (active && !pumpShotActive) {
      pumpShotActive = true;
      pumpShotId = "fixture-shot-1";
      pumpIdleRequestValid = false;
      pumpIdleApplyPending = false;
      pumpActiveOverride = null;
      pumpDesiredPercent = pumpActiveOverride === null ?
        selectedRecipe.pump_strength_percent : pumpActiveOverride;
      pumpAcknowledgedValid = true;
      pumpAcknowledgedPercent = pumpDesiredPercent;
      pumpIdleGeneration += 1;
    } else if (!active && pumpShotActive) {
      pumpShotActive = false;
      pumpActiveOverride = null;
      pumpIdleRequestValid = false;
      pumpIdleApplyPending = false;
      pumpDesiredPercent = 100;
      pumpAcknowledgedValid = true;
      pumpAcknowledgedPercent = 100;
      pumpIdleGeneration += 1;
    }
    const activeOverride = active && pumpActiveOverride !== null;
    const flowActive = active && targetFlowEnabled &&
      (targetFlowShotId === pumpShotId ? targetFlowShotEnabled : true);
    const idleManual = !active && pumpIdleRequestValid;
    const source = flowActive ? "flow" :
      activeOverride || idleManual ? "manual" : active ? "recipe" : "idle";
    const readiness = pumpSetAckUncertain ? "error" :
      pumpCalibrationReady ? "ready" : "waiting";
    const actionContext = active ?
      {kind: "shot", shot_id: pumpShotId, recipe_id: selectedRecipe.id,
        recipe_revision: selectedRecipe.revision} :
      {kind: "idle", idle_generation: pumpIdleGeneration,
        recipe_id: selectedRecipe.id, recipe_revision: selectedRecipe.revision};
    return {target_percent: pumpDesiredPercent,
      requested_percent: pumpDesiredPercent,
      accepted_percent: pumpAcknowledgedValid ? pumpAcknowledgedPercent : null,
      reported_percent: pumpReadbackValid ? pumpReportedPercent : null,
      recipe_percent: selectedRecipe.pump_strength_percent,
      source, readiness, calibration_ready: pumpCalibrationReady,
      connected: true, error: pumpSetAckUncertain ? "set_no_ack" : null,
      pending: !active ? pumpIdleApplyPending :
        readiness === "waiting" || pumpAcknowledgedPercent !== pumpDesiredPercent,
      output_unknown: pumpSetAckUncertain, frequency_hz: active ? 49 : null,
      manual_override: activeOverride, action_context: actionContext};
  };
  const targetFlowSnapshot = () => {
    const active = taskMode === "brew" || taskMode === "result";
    if (active && targetFlowShotId !== pumpShotId) {
      targetFlowShotId = pumpShotId;
      targetFlowShotEnabled = targetFlowEnabled;
      targetFlowShotDelay = targetFlowDelay;
      targetFlowShotSettings = {...targetFlowSettings};
    } else if (!active) {
      targetFlowShotId = null;
      targetFlowShotEnabled = false;
      targetFlowShotDelay = targetFlowDelay;
      targetFlowShotSettings = null;
    }
    if (!targetFlowEnabled) targetFlowShotEnabled = false;
    const targetOutput = selectedRecipe.target_output_g;
    const targetTime = selectedRecipe.target_time_s;
    const targetValid = Number.isFinite(targetOutput) && targetOutput > 0 &&
      Number.isFinite(targetTime) && targetTime > 0;
    const manual = active && pumpActiveOverride !== null;
    const calibrated = targetFlowSettings.flow_curve_cg_s.length === 10 &&
      targetFlowSettings.pressure_curve_mbar.length === 10;
    const state = !targetFlowEnabled ? "off" : !calibrated ?
      "calibration_missing" : !active ? "waiting_for_shot" :
      !targetFlowShotEnabled ? "next_shot" : manual ? "manual_override" :
        "tracking";
    const reason = state === "off" ? "disabled" :
      state === "calibration_missing" ? "calibration_missing" :
      state === "waiting_for_shot" ? "waiting_for_shot" :
      state === "next_shot" ? "next_shot" :
      state === "manual_override" ? "manual_override" : "none";
    return {available: true, runtime_id: "runtime-task",
      settings_persistence:
        "stored across restarts; defaults used when no record exists",
      settings_persistence_state: targetFlowPersistenceState,
      settings_persistence_error: null,
      calibration: {...targetFlowCalibration},
      flow_model_flow_valid: targetFlowSettings.flow_curve_cg_s.length === 10,
      flow_model_pressure_valid: targetFlowSettings.pressure_curve_mbar.length === 10,
      enabled: targetFlowEnabled, delay_ms: targetFlowDelay,
      settings: {...targetFlowSettings},
      revision: targetFlowRevision, shot_active: active,
      flow_model_revision: targetFlowRevision,
      shot_id: active ? pumpShotId : null,
      recipe_percent: selectedRecipe.pump_strength_percent,
      shot_enabled: targetFlowShotEnabled,
      shot_delay_ms: active ? targetFlowShotDelay : null,
      shot_settings: active ? {...targetFlowShotSettings} : null,
      change_pending: active && targetFlowEnabled &&
        (targetFlowShotEnabled !== targetFlowEnabled ||
         JSON.stringify(targetFlowShotSettings) !==
           JSON.stringify(targetFlowSettings)),
      state, reason, target_valid: targetValid,
      target_output_g: targetValid ? targetOutput : null,
      target_time_s: targetValid ? targetTime : null,
      target_flow_g_s: targetValid ? targetOutput / targetTime : null,
      observed_valid: active && targetFlowShotEnabled && !manual,
      observed_flow_g_s: active && targetFlowShotEnabled && !manual ? 2.3 : null,
      sample_received_us: active ? 19000000 : null,
      effective_percent: pumpDesiredPercent,
      desired_percent: pumpDesiredPercent, desired_valid: true,
      acknowledged_valid: true, acknowledged_percent: pumpAcknowledgedPercent,
      prediction_valid: active && calibrated && !manual,
      predicted_flow_g_s: active && calibrated && !manual ? 1.2 : null,
      target_drive_percent: active && calibrated && !manual ? 60 : null,
      pressure_inhibited: false, at_limit: false,
      requests: targetFlowLastRequest ? [{...targetFlowLastRequest}] : []};
  };
  const targetFlowLiveSnapshot = () => {
    const value = targetFlowSnapshot();
    value.settings = {...value.settings};
    delete value.settings.flow_curve_cg_s;
    delete value.settings.pressure_curve_mbar;
    if (value.shot_settings) {
      value.shot_settings = {...value.shot_settings};
      delete value.shot_settings.flow_curve_cg_s;
      delete value.shot_settings.pressure_curve_mbar;
    }
    return value;
  };
  const stateSnapshot = () => ({schema: "coffee-controller-state-v1",
    runtime_id: "runtime-task", firmware_version: "fixture",
    brew_temperature: {graph_settings: graphSettingsSnapshot()},
    machine: {sample_age_ms: 100,
      temperature_c: ["steam", "steam-cleaning"].includes(taskMode) ? 124.8 : 94.2,
      target_temperature_c: ["steam", "steam-cleaning"].includes(taskMode) ? 128 : 94,
      effective_target_temperature_c: ["steam", "steam-cleaning"].includes(taskMode) ? 130 : 94,
      steam_mode: ["steam", "steam-shot", "steam-cleaning"].includes(taskMode), steam_mode_known: true,
      timer_state: taskMode === "steam-shot" ? "shot" :
        taskMode === "result" ? "last-shot" :
        ["cleaning", "steam-cleaning", "cleaning-history",
        "cleaning-result", "cleaning-standby"].includes(taskMode) ?
        "cleaning" : "ready",
      timer_text: ["steam-shot", "result"].includes(taskMode) ? "00:28" :
        ["cleaning", "steam-cleaning", "cleaning-history",
        "cleaning-result", "cleaning-standby"].includes(taskMode) ?
        "CLEANING" : "READY",
      cleaning_flush_count: ["cleaning", "steam-cleaning", "cleaning-history",
        "cleaning-result", "cleaning-standby"].includes(taskMode) ? 2 : 0,
      cleaning_flush_count_uncertain: ["cleaning", "steam-cleaning",
        "cleaning-history", "cleaning-result", "cleaning-standby"].includes(taskMode),
      monotonic_us: 20000000,
      heater_percent: ["steam", "steam-cleaning"].includes(taskMode) ? 42 : 0,
      temperature_graph_60s: ["steam", "steam-cleaning"].includes(taskMode) ? [122, 123, 124, 124.8] :
        ["ready", "cold", "recipes"].includes(taskMode) ? [92, 93, 94] : [],
      heater_graph_60s: ["steam", "steam-cleaning"].includes(taskMode) ? [20, 40, 42, 35] :
        ["ready", "cold", "recipes"].includes(taskMode) ? [20, 50, 70] : []},
    task_view: taskSnapshot(), network: {connected: true},
    scale: {state: taskMode === "standby" ? "disabled" : "ready",
      start_requested: taskMode !== "standby", connected: true,
      sample_valid: false, sample_fresh: false},
    transport: {state: "running", generated_command_available: true},
    data_plane: {shot_live_phase: "idle",
      shot_history_revision: shotHistoryRevision},
    output_stop: {runtime_id: "runtime-task", revision: outputStopRevision,
      available: true, enabled: outputStopEnabled,
      runout_g: outputStopRunout, delay_ms: outputStopDelay,
      settings_persistence:
        "stored across restarts; defaults used when no record exists",
      settings_persistence_state: pendingStopUpdate ? "pending" : "valid",
      pending_update: pendingStopUpdate ? {
        client_id: pendingStopUpdate.client_id,
        request_id: pendingStopUpdate.request_id,
        enabled: pendingStopUpdate.enabled,
        runout_g: pendingStopUpdate.runout_g,
        delay_ms: pendingStopUpdate.delay_ms} : null,
      state: outputStopEnabled ? "armed" : "disabled",
      requests: pendingStopUpdate ? [{client_id: pendingStopUpdate.client_id,
        request_id: pendingStopUpdate.request_id, state: "pending"}] : [],
      last_stop: outputStopLast},
    target_flow: targetFlowLiveSnapshot(),
    wake: {configured: wakeConfigured},
    machine_power: {...machinePowerSettings,
      configured: Boolean(machinePowerSettings.host),
      state: machinePowerSettings.host ? "waiting" : "not_configured",
      blocking_reason: machinePowerSettings.host ? "idle_timeout_remaining" :
        "device_not_configured", output: machinePowerSettings.host ? true : null,
      remaining_seconds: 3600}});
  const response = (value, status = 200) => ({ok: status >= 200 && status < 300,
    status, json: async () => value});
  const fetchImpl = async (url, options = {}) => {
    const parsed = new URL(url, "http://controller");
    const method = options.method || "GET";
    const body = options.body ? JSON.parse(options.body) : null;
    calls.push({path: parsed.pathname, method, body, options});
    if (parsed.pathname === "/v1/state") return response(stateSnapshot());
    if (parsed.pathname === "/v1/shots/statistics") {
      shotStatisticsRequests.push(parsed.searchParams.toString());
      return response({snapshot_rowid: 1, items: [], next_cursor: null});
    }
    if (parsed.pathname === "/v1/graph-settings" && method === "GET") {
      return response(graphSettingsSnapshot());
    }
    if (parsed.pathname === "/v1/graph-settings" && method === "PUT") {
      graphRequests.push(body);
      graphMask = body.mask;
      graphRevision += 1;
      graphState = "valid";
      graphJob = {request_id: body.request_id, state: "completed",
        mask: graphMask, revision: graphRevision};
      return response({request_id: body.request_id, mask: graphMask,
        revision: graphRevision, state: "completed"});
    }
    if (parsed.pathname === "/v1/control" && method === "GET") {
      return response(directSnapshot());
    }
    if (parsed.pathname === "/v1/control" && method === "POST") {
      return response(applyDirectControl(body));
    }
    if (parsed.pathname === "/v1/control" && method === "GET") {
      return response(directSnapshot());
    }
    if (parsed.pathname === "/v1/control" && method === "POST") {
      return response(applyDirectControl(body));
    }
    if (parsed.pathname === "/v1/logs") return response({files: []});
    if (parsed.pathname === "/v1/config" && method === "GET") return response({
      runtime_id: "runtime-task", revision: 1, available: false, enabled: false,
      active: false, phase: "disabled", reason: "disabled", settings: {}});
    if (parsed.pathname === "/v1/auto-stop" && method === "GET") {
      return response(stateSnapshot().output_stop);
    }
    if (parsed.pathname === "/v1/auto-stop" && method === "POST") {
      stopRequests.push(body);
      if (holdStopUpdate) await new Promise(resolve => { releaseStopUpdate = resolve; });
      if (returnPendingStopUpdate) {
        pendingStopUpdate = {...body};
        return response({...stateSnapshot().output_stop,
          request_id: body.request_id, result: {state: "pending"}}, 202);
      }
      outputStopEnabled = body.enabled;
      outputStopRunout = body.runout_g;
      outputStopDelay = body.delay_ms;
      outputStopRevision += 1;
      return response({runtime_id: "runtime-task", revision: outputStopRevision,
        available: true, enabled: outputStopEnabled,
        runout_g: outputStopRunout, delay_ms: outputStopDelay,
        state: outputStopEnabled ? "armed" : "disabled",
        requests: [{client_id: body.client_id, request_id: body.request_id,
          state: "accepted"}]});
    }
    if (parsed.pathname === "/v1/auto-flow" && method === "GET") {
      return response(targetFlowSnapshot());
    }
    if (parsed.pathname === "/v1/auto-flow" && method === "POST") {
      targetFlowRequests.push(body);
      if (holdTargetFlowUpdate) await new Promise(resolve => {
        releaseTargetFlowUpdate = resolve;
      });
      if (body.expected_revision !== targetFlowRevision) {
        return response({error: {code: "stale_revision"}}, 409);
      }
      targetFlowSettings = {...body.settings};
      targetFlowEnabled = targetFlowSettings.enabled;
      targetFlowDelay = targetFlowSettings.delay_ms;
      if (!targetFlowEnabled) targetFlowShotEnabled = false;
      targetFlowRevision += 1;
      targetFlowPersistenceState = "pending";
      targetFlowLastRequest = {client_id: body.client_id,
        request_id: body.request_id, state: "pending"};
      if (!holdTargetFlowUpdate) {
        targetFlowPersistenceState = "valid";
        targetFlowLastRequest.state = "saved";
      }
      return response({...targetFlowSnapshot(), request_id: body.request_id,
        result: {state: targetFlowLastRequest.state,
          native_state: "accepted"}});
    }
    if (parsed.pathname === "/v1/auto-flow/calibration" && method === "POST") {
      targetFlowCalibrationRequests.push(body);
      targetFlowCalibration = {state: "running", kind: body.kind,
        drive_percent: 10, point_index: 1};
      return response({...targetFlowSnapshot(), result: {state: "accepted"}}, 202);
    }
    if (parsed.pathname === "/v1/power" && method === "GET") {
      return response(stateSnapshot().machine_power);
    }
    if (parsed.pathname === "/v1/power" && method === "PUT") {
      machinePowerRequests.push(body);
      if (failMachinePowerSave) return response({error: {code: "stale_revision"}}, 409);
      const {runtime_id, revision, ...settings} = body;
      assert.equal(runtime_id, "runtime-task");
      assert.equal(revision, machinePowerSettings.revision);
      machinePowerSettings = {...settings, runtime_id,
        revision: machinePowerSettings.revision + 1};
      return response(stateSnapshot().machine_power);
    }
    if (parsed.pathname === "/v1/power/activity" && method === "POST") {
      machinePowerActivity.push(body);
      return response({accepted: true});
    }
    if (parsed.pathname === "/v1/wake" && method === "GET") {
      return response({configured: wakeConfigured, method: "POST", state: "idle"});
    }
    if (parsed.pathname === "/v1/wake" && method === "PUT") {
      wakeConfigRequests.push(body);
      wakeConfigured = body.method === "POST" && Boolean(body.url);
      return response({configured: wakeConfigured, method: "POST", state: "idle"});
    }
    if (parsed.pathname === "/v1/wake" && method === "POST") {
      wakeRequests.push(body);
      if (failWake) throw new Error("connection dropped after the wake request");
      return response({state: "queued", request_id: body.request_id}, 202);
    }
    if (parsed.pathname === "/v1/task-view/actions" && method === "POST") {
      taskActions.push(body);
      if (["pump_strength_override", "pump_strength_reset"].includes(body.action)) {
        if (holdPumpUpdate) await new Promise(resolve => { releasePumpUpdate = resolve; });
        const pump = pumpStrengthSnapshot();
        const context = pump.action_context;
        const activeScope = context.kind === "shot" &&
          body.expected_shot_id === context.shot_id &&
          body.expected_idle_generation === null;
        const idleScope = context.kind === "idle" &&
          body.expected_shot_id === null &&
          body.expected_idle_generation === context.idle_generation;
        if (activeScope) {
          if (body.action === "pump_strength_override") {
            pumpActiveOverride = body.percent;
            pumpDesiredPercent = body.percent;
          } else {
            pumpActiveOverride = null;
            if (!targetFlowEnabled)
              pumpDesiredPercent = selectedRecipe.pump_strength_percent;
          }
        } else if (idleScope) {
          if (body.action === "pump_strength_override") {
            pumpIdleRequestValid = true;
            pumpDesiredPercent = body.percent;
          } else {
            pumpIdleRequestValid = false;
            pumpDesiredPercent = 100;
          }
          pumpIdleApplyPending = false;
          pumpIdleGeneration += 1;
        } else {
          return response({error: {code: "task_view_action_rejected"}}, 409);
        }
        if (pumpSetAckUncertain) {
          pumpRecoveryPending = true;
          pumpIdleApplyPending = body.action === "pump_strength_reset" &&
            pumpShotActive !== true;
        } else {
          pumpAcknowledgedValid = true;
          pumpAcknowledgedPercent = pumpDesiredPercent;
          pumpSetAckUncertain = false;
          pumpRecoveryPending = false;
        }
        if (pumpNextReadback !== null) {
          pumpReportedPercent = pumpNextReadback;
          pumpNextReadback = null;
          pumpReadbackValid = true;
        }
      }
      else if (body.action === "left") { taskMode = "recipes"; recipeIndex = 0; }
      else if (body.action === "right") taskMode = "history";
      else if (body.action === "up") recipeIndex = Math.max(0, recipeIndex - 1);
      else if (body.action === "down") recipeIndex = Math.min(recipePage.length - 1, recipeIndex + 1);
      else if (body.action === "center") taskMode = "ready";
      else if (body.action === "override") recipeOverride = body.enabled;
      else if (body.action === "select_recipe") {
        const saved = recipeRecords.get(body.recipe_id + ":" + body.revision);
        if (!saved || saved.profile_kind === "draft") return response({error: {code: "recipe_unavailable"}}, 409);
        selectedRecipe = {...saved};
        pumpIdleGeneration += 1;
      }
      return response({accepted: true, task_view: taskSnapshot()});
    }
    if (parsed.pathname === "/v1/recipes" && method === "POST") {
      recipeRequests.push(body);
      const {runtime_id, action, recipe_id, expected_revision, ...fields} = body;
      assert.equal(runtime_id, "runtime-task");
      const current = latestRecipes().find(recipe => recipe.id === recipe_id);
      if (action === "revise" && current?.revision !== expected_revision) {
        return newRecipeJob(null, "Recipe revision conflict.");
      }
      const revision = (expected_revision || 0) + 1;
      const profile = fields.profile;
      const recipe = {id: recipe_id, revision, ...fields};
      if (profile) {
        recipe.profile_kind = !profile.definition || profile.draft_reasons?.length ||
          profile.adaptations?.some(item => !item.accepted) ? "draft" : "stages";
        recipe.stage_count = profile.definition?.stages?.length || 0;
      }
      recipeRecords.set(recipe_id + ":" + revision, recipe);
      if (loseRecipeResponse) throw new Error("Lost recipe response");
      return newRecipeJob({recipe});
    }
    if (parsed.pathname === "/v1/recipes" && method === "GET") {
      assert.equal(parsed.searchParams.get("runtime_id"), "runtime-task");
      if (parsed.searchParams.get("selected") === "1") return response({recipe: selectedRecipe});
      if (parsed.searchParams.has("recipe_id")) {
        const id = parsed.searchParams.get("recipe_id");
        const revision = Number(parsed.searchParams.get("revision"));
        const item = recipeRecords.get(id + ":" + revision);
        return item ? newRecipeJob(item.profile ? item : {...item, effective_plan: {
          temperature: "94.0 C", finish: "40.0 g predicted", stages: [{name: "Extraction",
            target: "1.33 g/s water", conditions: [["Pressure cap", "Up to 9 bar"]]}],
        }}) : newRecipeJob(null, "Recipe revision does not exist.");
      }
      const offset = Number(parsed.searchParams.get("offset"));
      const limit = Number(parsed.searchParams.get("limit"));
      const recipes = latestRecipes();
      return newRecipeJob({items: recipes.slice(offset, offset + limit).map(({profile, ...item}) => item),
        next_offset: Math.min(recipes.length, offset + limit), eof: offset + limit >= recipes.length});
    }
    if (parsed.pathname.startsWith("/v1/recipes/jobs/")) {
      assert.equal(parsed.searchParams.get("runtime_id"), "runtime-task");
      return response(recipeJobs.get(Number(parsed.pathname.split("/").pop())));
    }
    throw new Error("Unexpected task-view test request: " + parsed.pathname);
  };
  const oldSetInterval = global.setInterval;
  global.setInterval = () => 1;
  try {
    const app = boot(document, fetchImpl, FakeWorker,
      {getItem: () => null, setItem: (key, value) => storageWrites.push([key, value])});
    for (let attempt = 0; attempt < 30 && !calls.some(call => call.path === "/v1/logs"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(document.getElementById("task-ready-view").hidden, false);
    assert.equal(document.getElementById("machine-power-enabled").checked, true);
    assert.equal(document.getElementById("machine-power-no-shot").value, 60);
    assert.equal(document.getElementById("machine-power-after-shot").value, 15);
    for (const id of ["graph-temperature", "graph-heat", "graph-pump", "graph-flow",
        "graph-pressure",
        "stored-graph-temperature", "stored-graph-heat", "stored-graph-pump",
        "stored-graph-flow", "stored-graph-pressure"]) {
      assert.equal(document.getElementById(id).checked, true,
        "the default enables all graph lines and hydrates both control groups");
    }
    const initialGraph = document.getElementById("live-chart").chartConfig;
    assert.equal(document.getElementById("task-chart-view").hidden, false,
      "the ready view keeps its temperature/heat graph visible");
    assert.equal(initialGraph.options.xMin, -59);
    assert.equal(initialGraph.options.xMax, 0);
    assert.deepEqual(initialGraph.series.map(item => item.label),
      ["Temperature", "Heat demand", "Target"]);
    assert.deepEqual(initialGraph.series[0].values[1].filter(Number.isFinite),
      [92, 93, 94]);
    assert.deepEqual(initialGraph.series[1].values[1].filter(Number.isFinite),
      [20, 50, 70], "the ready chart uses controller heat-request history");
    assert.equal(initialGraph.series.some(item => item.scale === "flow"), false);
    assert.equal(document.getElementById("live-chart").chart.options.scales.heat.min, 0);
    assert.equal(document.getElementById("live-chart").chart.options.scales.heat.max, 100,
      "heat and pump share the 0–100 percent axis");
    const graphHeat = document.getElementById("graph-heat");
    graphHeat.checked = false;
    await graphHeat.dispatch("change");
    assert.equal(graphMask, 29);
    assert.equal(graphRequests.at(-1).mask, 29);
    assert.equal(document.getElementById("task-heat-legend").hidden, true);
    assert.equal(document.getElementById("stored-graph-heat").checked, false);
    assert.deepEqual(document.getElementById("live-chart").chartConfig.series.map(item => item.label),
      ["Temperature", "Target"],
      "ready view respects the saved temperature/heat graph selection");
    graphHeat.checked = true;
    await graphHeat.dispatch("change");
    assert.equal(graphMask, 31,
      "the controller persists a checkbox change and its reversal");
    assert.equal(document.getElementById("task-standby-view").hidden, true);
    assert.equal(document.getElementById("task-temperature").textContent, "94.2 °C");
    assert.equal(document.getElementById("task-recipe-name").textContent, "Pinoro");
    assert.equal(document.getElementById("task-dose").textContent, "20 g");
    assert.equal(document.getElementById("task-output").textContent, "40 g");
    assert.equal(document.getElementById("task-duration").textContent, "30 s");
    assert.equal(document.getElementById("task-recipe-temperature").textContent, "94 °C");
    assert.equal(document.getElementById("task-recipe-pump-strength").textContent, "73%");
    assert.equal(document.getElementById("task-pump-strength-panel").hidden, false);
    assert.equal(document.getElementById("task-pump-strength-scope").textContent, "Current dimmer");
    assert.equal(document.getElementById("task-pump-strength-slider").value, "100");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Idle target 100% · Accepted 100% · Last reported 0% · ready/);
    assert.equal(document.getElementById("task-pump-strength-status").hidden, true,
      "healthy pump telemetry does not add a diagnostic line below the slider");
    const pumpResetButton = document.getElementById("task-pump-strength-use-recipe");
    assert.equal(pumpResetButton.textContent, "Reset to 100%");
    assert.equal(document.getElementById("task-ready-target").textContent, "94 °C");
    assert.equal(document.getElementById("task-ready-target-controls").hidden, false);
    assert.equal(document.getElementById("task-ready-check").hidden, false);
    assert.equal(document.getElementById("task-ready-check").textContent, "READY");
    assert.equal(document.getElementById("task-chart-view").hidden, false);
    assert.equal(document.getElementById("task-temperature-override").checked, true);
    assert.equal(document.getElementById("task-temperature-override").disabled, false,
      "ordinary task controls need no controller token");
    const pumpSlider = document.getElementById("task-pump-strength-slider");
    pumpCalibrationReady = false;
    pumpAcknowledgedValid = false;
    pumpDesiredPercent = 100;
    await app.pollState();
    assert.equal(pumpReadbackValid && pumpReportedPercent === 0, true);
    assert.equal(pumpSlider.disabled, true);
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /calibration needed/);
    assert.equal(document.getElementById("task-pump-strength-status").hidden, false);
    const beforeCalibration = taskActions.length;
    pumpSlider.value = "20";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("change");
    await document.getElementById("task-pump-strength-use-recipe").dispatch("click");
    assert.equal(taskActions.length, beforeCalibration,
      "valid boot readback does not admit idle writes before startup calibration");
    pumpCalibrationReady = true;
    pumpAcknowledgedValid = true;
    pumpAcknowledgedPercent = 100;
    await app.pollState();
    assert.equal(pumpSlider.disabled, false);
    assert.equal(pumpSlider.value, "100",
      "startup synchronization applies the 100% idle target despite GET 0");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Idle target 100% · Accepted 100% · Last reported 0%/);

    const beforeDebouncedChanges = taskActions.length;
    await pumpSlider.dispatch("pointerdown", {pointerId: 7});
    for (const value of [10, 20, 30]) {
      pumpSlider.value = String(value);
      await pumpSlider.dispatch("input");
      if (value === 20) {
        pumpReportedPercent = 91;
        await app.pollState();
        assert.equal(pumpSlider.value, "20",
          "readback changes do not move the slider during an edit");
      }
    }
    await new Promise(resolve => setTimeout(resolve, 60));
    assert.equal(taskActions.length, beforeDebouncedChanges,
      "slider movement waits for the debounce interval");
    await new Promise(resolve => setTimeout(resolve, 190));
    assert.equal(taskActions.length, beforeDebouncedChanges + 1,
      "a burst of slider input emits one current-level request");
    assert.equal(taskActions.at(-1).percent, 30,
      "the debounced request carries the last slider value");
    await pumpSlider.dispatch("pointerup", {pointerId: 7});
    await pumpSlider.dispatch("change");
    assert.equal(taskActions.length, beforeDebouncedChanges + 1,
      "release does not repeat the debounced request");
    assert.equal(pumpIdleRequestValid, true);
    assert.equal(pumpDesiredPercent, 30);
    assert.equal(pumpAcknowledgedPercent, 30);
    assert.equal(pumpReportedPercent, 91,
      "device confirmation does not rewrite the last reported level");

    const firstPumpAction = taskActions.length;
    pumpSlider.value = "0";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("change");
    assert.equal(taskActions.length, firstPumpAction + 1);
    assert.equal(taskActions.at(-1).action, "pump_strength_override");
    assert.equal(taskActions.at(-1).percent, 0, "zero is a valid current dimmer level");
    assert.equal(taskActions.at(-1).expected_shot_id, null);
    assert.equal(taskActions.at(-1).expected_idle_generation, 12);
    assert.equal(selectedRecipe.pump_strength_percent, 73,
      "an idle dimmer setting never revises the recipe default");
    assert.equal(pumpSlider.value, "0");
    await document.getElementById("task-pump-strength-use-recipe").dispatch("click");
    assert.equal(taskActions.at(-1).action, "pump_strength_reset");
    assert.equal(taskActions.at(-1).expected_idle_generation, 13);
    assert.equal(Object.hasOwn(taskActions.at(-1), "percent"), false,
      "reset requests contain only the route's reset contract");
    assert.equal(pumpIdleRequestValid, false,
      "reset returns to the 100% idle default without leaving an override");
    assert.equal(pumpDesiredPercent, 100);
    assert.equal(pumpAcknowledgedPercent, 100);
    assert.equal(pumpSlider.value, "100");
    const staleIdleAction = taskActions.length;
    const displayedIdleGeneration = pumpIdleGeneration;
    pumpIdleGeneration += 1;
    pumpSlider.value = "25";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("change");
    assert.equal(taskActions.length, staleIdleAction + 1);
    assert.equal(taskActions.at(-1).expected_idle_generation, displayedIdleGeneration,
      "the browser sends the generation that was actually displayed");
    assert.equal(pumpIdleRequestValid, false,
      "a stale idle token is rejected after controller selection state changes");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Dimmer update rejected/);

    pumpNextReadback = 38;
    pumpSlider.value = "50";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("change");
    assert.equal(taskActions.at(-1).percent, 50);
    assert.equal(pumpSlider.value, "50",
      "the slider stays on the requested target when the GET reading differs");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Manual idle 50% · Accepted 50% · Last reported 38%/);
    pumpReadbackValid = false;
    await app.pollState();
    assert.equal(document.getElementById("task-pump-strength-value").textContent,
      "50%");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Last reported unknown/);
    assert.equal(pumpSlider.disabled, false,
      "the known target remains adjustable when the last GET is unavailable");
    pumpReadbackValid = true;
    await app.pollState();

    pumpSetAckUncertain = true;
    pumpRecoveryPending = true;
    await app.pollState();
    assert.equal(pumpSlider.disabled, true,
      "a missing SET ACK latches normal slider commands");
    assert.equal(pumpSlider.value, "50",
      "the last requested target remains visible while output is unknown");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Output unknown/);
    assert.equal(document.getElementById("task-pump-strength-use-recipe").disabled,
      false, "normal reset handback remains available during automatic recovery");
    assert.equal(pumpResetButton.textContent, "Reset to 100%");
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /retrying automatically/);
    assert.equal(document.getElementById("task-pump-strength-use-recipe").disabled,
      false, "normal reset handback stays available while a retry is pending");
    await document.getElementById("task-pump-strength-use-recipe").dispatch("click");
    assert.equal(taskActions.at(-1).action, "pump_strength_reset");
    assert.equal(pumpSetAckUncertain, true,
      "reset changes the target but does not claim that output is known");
    assert.equal(pumpRecoveryPending, true);
    assert.equal(pumpDesiredPercent, 100);
    assert.equal(pumpAcknowledgedPercent, 50);
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Dimmer response timed out/);
    pumpSetAckUncertain = false;
    pumpRecoveryPending = false;
    pumpAcknowledgedPercent = pumpDesiredPercent;
    pumpIdleApplyPending = false;
    await app.pollState();
    assert.equal(pumpAcknowledgedPercent, 100,
      "the successful automatic ACK clears uncertainty at the current target");
    assert.equal(pumpSlider.value, "100");

    taskMode = "brew";
    await app.pollState();
    assert.equal(document.getElementById("task-pump-strength-scope").textContent, "This shot");
    assert.equal(document.getElementById("task-pump-strength-status").textContent,
      "Flow target 73% · Accepted 73% · Last reported 38% · ready · 49 Hz");
    const previousPumpActions = taskActions.length;
    holdPumpUpdate = true;
    pumpSlider.value = "50";
    await pumpSlider.dispatch("input");
    await new Promise(resolve => setTimeout(resolve, 230));
    assert.equal(taskActions.length, previousPumpActions + 1,
      "the active-shot write starts before a newer slider value is queued");
    assert.equal(taskActions.at(-1).expected_shot_id, "fixture-shot-1");
    pumpReportedPercent = 4;
    await app.pollState();
    assert.equal(pumpSlider.value, "50",
      "readback changes do not move the slider while a write is pending");
    assert.equal(document.getElementById("recipe-name").disabled, false,
      "an in-flight pump adjustment does not disable recipe editing");
    assert.equal(document.getElementById("recipe-save").disabled, false,
      "an in-flight pump adjustment does not block recipe saves");
    pumpSlider.value = "40";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("change");
    taskMode = "result";
    await app.pollState();
    assert.equal(document.getElementById("task-pump-strength-scope").textContent, "Current dimmer");
    holdPumpUpdate = false;
    releasePumpUpdate();
    releasePumpUpdate = null;
    for (let attempt = 0; attempt < 50 &&
         !document.getElementById("task-pump-strength-status").textContent
           .includes("Dimmer update rejected"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.match(document.getElementById("task-pump-strength-status").textContent,
      /Dimmer update rejected/);
    assert.equal(taskActions.length, previousPumpActions + 1,
      "a queued active-shot value is discarded after the shot ends");
    assert.equal(pumpActiveOverride, null,
      "the fixture clears the current-shot override when that shot ends");

    taskMode = "brew";
    await app.pollState();
    pumpSlider.value = "0";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("change");
    assert.equal(pumpActiveOverride, 0);
    assert.equal(taskActions.at(-1).expected_shot_id, "fixture-shot-1");
    pumpSetAckUncertain = true;
    pumpRecoveryPending = true;
    await app.pollState();
    assert.equal(pumpResetButton.textContent, "Resume flow");
    await document.getElementById("task-pump-strength-use-recipe").dispatch("click");
    assert.equal(taskActions.at(-1).action, "pump_strength_reset");
    assert.equal(taskActions.at(-1).expected_shot_id, "fixture-shot-1");
    assert.equal(Object.hasOwn(taskActions.at(-1), "percent"), false);
    assert.equal(pumpActiveOverride, null, "Resume flow resets the active shot override");
    assert.equal(pumpDesiredPercent, 0,
      "flow control resumes from the last requested target and can adjust it");
    assert.equal(pumpSetAckUncertain, true,
      "Resume flow is handback, not proof of a dimmer ACK");
    assert.equal(pumpRecoveryPending, true);
    assert.equal(selectedRecipe.pump_strength_percent, 73);
    pumpSetAckUncertain = false;
    pumpRecoveryPending = false;
    pumpAcknowledgedPercent = pumpDesiredPercent;
    pumpIdleApplyPending = false;
    await app.pollState();

    const dragActionCount = taskActions.length;
    holdPumpUpdate = true;
    await pumpSlider.dispatch("pointerdown", {pointerId: 1});
    pumpSlider.value = "30";
    await pumpSlider.dispatch("input");
    await new Promise(resolve => setTimeout(resolve, 230));
    assert.equal(taskActions.length, dragActionCount + 1);
    assert.equal(taskActions.at(-1).expected_shot_id, "fixture-shot-1",
      "a drag captures the active shot at pointer-down");
    taskMode = "result";
    await app.pollState();
    assert.equal(document.getElementById("task-pump-strength-scope").textContent, "Current dimmer");
    assert.equal(pumpSlider.value, "100",
      "ending the shot drops the in-progress slider draft and restores controller state");
    pumpSlider.value = "25";
    await pumpSlider.dispatch("input");
    assert.equal(taskActions.length, dragActionCount + 1,
      "later input from the same drag cannot rebind to the idle dimmer scope");
    await pumpSlider.dispatch("pointerup", {pointerId: 1});
    await pumpSlider.dispatch("change");
    holdPumpUpdate = false;
    releasePumpUpdate();
    releasePumpUpdate = null;
    for (let attempt = 0; attempt < 50 &&
         !document.getElementById("task-pump-strength-status").textContent
           .includes("Dimmer update rejected"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(taskActions.length, dragActionCount + 1,
      "change and pointer-up after shot end issue no idle command");
    assert.equal(pumpIdleRequestValid, false);
    assert.equal(pumpSlider.value, "100");

    const keyboardActionCount = taskActions.length;
    await pumpSlider.dispatch("keydown", {key: "ArrowLeft"});
    pumpSlider.value = "0";
    await pumpSlider.dispatch("input");
    await pumpSlider.dispatch("keyup", {key: "ArrowLeft"});
    await pumpSlider.dispatch("change");
    assert.equal(taskActions.length, keyboardActionCount + 1,
      "a fresh keyboard interaction immediately sets the idle dimmer");
    assert.equal(taskActions.at(-1).expected_idle_generation, pumpIdleGeneration - 1);
    assert.equal(pumpIdleRequestValid, true);
    await document.getElementById("task-pump-strength-use-recipe").dispatch("click");
    assert.equal(pumpIdleRequestValid, false);

    await document.getElementById("task-open-recipes").dispatch("click");
    assert.equal(taskActions.at(-1).action, "left");
    assert.equal(calls.find(call => call.path === "/v1/task-view/actions")
      .options.headers.Authorization, undefined);
    await document.getElementById("task-center-ready").dispatch("click");
    assert.equal(document.getElementById("header-wifi").dataset.state, "connected");
    assert.equal(document.getElementById("header-bluetooth").dataset.state, "connected");
    const stopToggle = document.getElementById("scale-output-stop-enabled");
    const stopRunout = document.getElementById("scale-output-stop-runout");
    const stopDelay = document.getElementById("scale-output-stop-delay");
    assert.equal(stopRunout.value, "0");
    assert.equal(stopDelay.value, "500");
    assert.equal(document.getElementById("scale-output-stop-persistence").textContent,
      "Applies next shot");
    assert.equal(stopToggle.disabled, false,
      "the public output-stop control works without a controller token");
    holdStopUpdate = true;
    stopToggle.checked = true;
    stopToggle.dispatch("change");
    assert.equal(stopRequests.length, 1);
    assert.equal(stopRequests[0].options, undefined);
    assert.equal(stopRequests[0].runout_g, 0);
    assert.equal(stopRequests[0].delay_ms, 500);
    assert.equal(calls.at(-1).options.headers.Authorization, undefined);
    await app.pollState();
    assert.equal(stopToggle.checked, true,
      "a stale poll cannot undo the pending checkbox choice");
    assert.equal(stopToggle.disabled, true,
      "the pending request prevents duplicate updates");
    releaseStopUpdate();
    for (let attempt = 0; attempt < 15 && stopToggle.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(stopToggle.checked, true);
    assert.equal(stopToggle.disabled, false);
    holdStopUpdate = false;

    returnPendingStopUpdate = true;
    stopRunout.value = "1.2";
    stopRunout.dispatch("change");
    for (let attempt = 0; attempt < 15 && stopRequests.length < 2; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    await app.pollState();
    assert.equal(stopRequests.length, 2);
    assert.equal(stopRunout.value, "1.2");
    assert.equal(stopToggle.disabled, true,
      "the 202 receipt keeps controls disabled while persistence is pending");
    assert.match(document.getElementById("scale-output-stop-status").textContent,
      /pending|saving/i);
    assert.equal(document.getElementById("scale-output-stop-persistence").textContent,
      "Saving settings · next shot");
    assert.doesNotMatch(document.getElementById("scale-output-stop-status").textContent,
      /saved/i,
      "a pending persistence receipt is never presented as saved");
    outputStopRunout = 1.2;
    outputStopRevision += 1;
    pendingStopUpdate = null;
    returnPendingStopUpdate = false;
    await app.pollState();
    assert.equal(stopRunout.value, "1.2");
    assert.equal(stopToggle.disabled, false,
      "confirmed persistence and application release the controls");

    await app.showView("settings");
    assert.equal(document.getElementById("settings-view").hidden, false);
    document.getElementById("target-flow-settings").open = true;
    assert.equal(document.getElementById("target-flow-settings").open, true);
    const flowToggle = document.getElementById("target-flow-enabled");
    const flowTaskToggle = document.getElementById("target-flow-task-enabled");
    const flowDelay = document.getElementById("target-flow-delay");
    const flowExponent = document.getElementById("target-flow-drive-exponent");
    const flowPressure = document.getElementById(
      "target-flow-pressure-coefficient");
    const flowHandoffPressure = document.getElementById(
      "target-flow-handoff-pressure");
    const flowStatus = document.getElementById("target-flow-status");
    const flowSettingsStatus = document.getElementById(
      "target-flow-settings-status");
    assert.equal(flowToggle.checked, true);
    assert.equal(flowDelay.value, "2750");
    assert.equal(flowExponent.value, "1.7822627");
    assert.equal(flowPressure.value, "0.1591696");
    assert.equal(flowHandoffPressure.value, "4");
    assert.equal(flowToggle.disabled, false,
      "target-flow settings are available with saved defaults");
    assert.match(flowStatus.textContent, /On · next shot/);
    assert.match(flowSettingsStatus.textContent, /On · next shot/);
    assert.match(document.getElementById("target-flow-calibration-status")
      .textContent, /Unobstructed flow: ready · blind pressure: ready/);
    assert.equal(document.getElementById("target-flow-calibration-rows")
      .children[0].children[1].textContent, "1.00");
    flowDelay.value = "";
    flowDelay.dispatch("change");
    assert.equal(targetFlowRequests.length, 0,
      "an empty delay is not coerced to zero milliseconds");
    assert.equal(flowDelay.value, "2750");
    const flowCalibrationButton = document.getElementById(
      "target-flow-calibrate-flow");
    const pressureCalibrationButton = document.getElementById(
      "target-flow-calibrate-pressure");
    assert.equal(targetFlowCalibrationRequests.length, 0,
      "calibration does not start until its button is clicked");
    flowCalibrationButton.dispatch("click");
    for (let attempt = 0; attempt < 15 &&
         targetFlowCalibrationRequests.length === 0; attempt++)
      await new Promise(resolve => setImmediate(resolve));
    assert.equal(targetFlowCalibrationRequests[0].kind, "flow");
    assert.equal(pressureCalibrationButton.disabled, true,
      "only one explicit sweep can run at a time");
    targetFlowCalibration = {state: "complete", kind: "flow",
      drive_percent: 100, point_index: 10};
    targetFlowSettings.flow_curve_cg_s =
      Array.from({length: 10}, (_, index) => (index + 1) * 125);
    await app.pollState();
    assert.equal(document.getElementById("target-flow-calibration-rows")
      .children[0].children[1].textContent, "1.25");
    pressureCalibrationButton.dispatch("click");
    for (let attempt = 0; attempt < 15 &&
         targetFlowCalibrationRequests.length < 2; attempt++)
      await new Promise(resolve => setImmediate(resolve));
    assert.equal(targetFlowCalibrationRequests[1].kind, "pressure");
    targetFlowCalibration = {state: "complete", kind: "pressure",
      drive_percent: 100, point_index: 10};
    targetFlowSettings.pressure_curve_mbar =
      Array.from({length: 10}, (_, index) => (index + 1) * 950);
    await app.pollState();

    holdTargetFlowUpdate = true;
    document.getElementById("target-flow-learning-window").value = "7";
    flowExponent.value = "1.4";
    flowPressure.value = "0.4";
    flowToggle.checked = true;
    flowToggle.dispatch("change");
    assert.equal(targetFlowRequests.length, 1);
    assert.equal(targetFlowRequests[0].settings.enabled, true);
    assert.equal(targetFlowRequests[0].settings.learning_window_shots, 7);
    assert.equal(targetFlowRequests[0].settings.delay_ms, 2750);
    assert.equal(targetFlowRequests[0].settings.drive_exponent, 1.4);
    assert.equal(targetFlowRequests[0].settings.pressure_coefficient_per_bar,
      0.4);
    assert.equal(targetFlowRequests[0].settings.handoff_pressure_mbar, 4000);
    assert.equal(targetFlowRequests[0].settings.flow_curve_cg_s.length, 10);
    assert.equal(targetFlowRequests[0].settings.pressure_curve_mbar.length, 10);
    assert.equal(targetFlowRequests[0].settings.flow_curve_cg_s[0], 125,
      "a compact state poll cannot replace a refreshed calibration table");
    assert.equal(targetFlowRequests[0].settings.pressure_curve_mbar[0], 950);
    assert.equal(targetFlowRequests[0].expected_revision, 0);
    assert.equal(calls.at(-1).options.headers.Authorization, undefined);
    await app.pollState();
    assert.equal(flowToggle.checked, true,
      "a poll cannot overwrite a pending target-flow choice");
    assert.equal(flowToggle.disabled, true);
    releaseTargetFlowUpdate();
    for (let attempt = 0; attempt < 15 && flowToggle.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    await app.pollState();
    assert.equal(flowToggle.disabled, true,
      "native acceptance stays pending until persistence is confirmed");
    assert.match(flowStatus.textContent, /pending|saving/i);
    assert.doesNotMatch(flowStatus.textContent, /saved/i,
      "pending target-flow settings are never presented as durable");
    targetFlowPersistenceState = "valid";
    targetFlowLastRequest.state = "saved";
    await app.pollState();
    assert.equal(flowToggle.checked, true);
    assert.equal(flowToggle.disabled, false);
    assert.match(flowStatus.textContent, /On · next shot/);
    holdTargetFlowUpdate = false;

    taskMode = "brew";
    await app.pollState();
    assert.equal(document.getElementById("target-flow-panel").hidden, false,
      "the disable control remains visible during a shot");
    assert.equal(pumpResetButton.textContent, "Resume flow");
    assert.match(flowStatus.textContent, /target 1\.33 g\/s/);
    assert.match(flowStatus.textContent, /observed 2\.30 g\/s/);
    assert.match(flowStatus.textContent, /Tracking/);
    assert.match(flowStatus.textContent,
      /shot: delay 2750 ms, exponent 1\.40, pressure 0\.400\/bar/);
    assert.match(flowSettingsStatus.textContent, /Tracking/);
    assert.equal(document.getElementById("target-flow-settings-summary").textContent,
      "Tracking");
    assert.equal(document.getElementById("task-pump-strength-use-recipe").textContent,
      "Resume flow",
      "the recovery action keeps flow control active during a shot");

    flowDelay.value = "1250";
    flowDelay.dispatch("change");
    for (let attempt = 0; attempt < 15 && flowDelay.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(targetFlowRequests.at(-1).expected_revision, 1);
    assert.equal(targetFlowRequests.at(-1).settings.delay_ms, 1250);
    assert.match(flowStatus.textContent, /changes apply next shot/,
      "an in-shot delay edit does not change the latched shot delay");
    assert.match(flowSettingsStatus.textContent, /changes apply next shot/);

    await app.showView("monitor");
    flowTaskToggle.checked = false;
    flowTaskToggle.dispatch("change");
    for (let attempt = 0; attempt < 15 && flowTaskToggle.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(targetFlowEnabled, false,
      "disabling target flow takes effect for the active shot");
    assert.equal(flowStatus.textContent, "Off");
    flowTaskToggle.checked = true;
    flowTaskToggle.dispatch("change");
    for (let attempt = 0; attempt < 15 && flowTaskToggle.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(targetFlowRequests.at(-1).expected_revision, 3);
    assert.equal(targetFlowShotEnabled, false,
      "enabling during a shot does not arm the current shot");
    assert.match(flowStatus.textContent, /On · next shot/);
    flowTaskToggle.checked = false;
    flowTaskToggle.dispatch("change");
    for (let attempt = 0; attempt < 15 && flowTaskToggle.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    const requestsBeforeUnknown = targetFlowRequests.length;
    holdTargetFlowUpdate = true;
    flowTaskToggle.checked = true;
    flowTaskToggle.dispatch("change");
    for (let attempt = 0; attempt < 15 && !releaseTargetFlowUpdate; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(typeof releaseTargetFlowUpdate, "function");
    releaseTargetFlowUpdate();
    for (let attempt = 0; attempt < 15 &&
         targetFlowLastRequest && targetFlowLastRequest.state !== "pending"; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    holdTargetFlowUpdate = false;
    targetFlowPersistenceState = "unknown";
    targetFlowLastRequest.state = "unknown";
    await app.pollState();
    assert.match(flowStatus.textContent, /unknown/i,
      "the browser reports an unknown save outcome");
    assert.equal(flowToggle.disabled, true,
      "the browser does not allow an unknown request to be replayed");
    await app.pollState();
    assert.equal(targetFlowRequests.length, requestsBeforeUnknown + 1,
      "polling an unknown receipt does not submit another update");
    taskMode = "ready";
    await app.pollState();

    await app.showView("settings");
    document.getElementById("task-auth-details").open = true;
    await document.getElementById("task-auth-details").dispatch("toggle");
    assert.equal(document.getElementById("task-temperature-override").disabled, false);
    await app.showView("monitor");

    const trackWrites = (element, property) => {
      let value = element[property], writes = 0;
      Object.defineProperty(element, property, {configurable: true,
        get() { return value; },
        set(next) { writes++; value = next; }});
      return () => writes;
    };
    const taskDomWriteCounts = [
      ...["task-open-history", "task-open-recipes", "task-center-ready",
        "task-up-ready", "task-down-ready"].map(id =>
        trackWrites(document.getElementById(id), "disabled")),
      ...["task-temperature", "task-recipe-name", "task-ready-target"].map(id =>
        trackWrites(document.getElementById(id), "textContent")),
    ];
    await app.pollState();
    assert.deepEqual(taskDomWriteCounts.map(count => count()),
      [0, 0, 0, 0, 0, 0, 0, 0],
      "an unchanged normal poll preserves task controls and their DOM content");
    assert.equal(document.getElementById("task-open-history").disabled, false,
      "routine refresh does not disable unrelated task navigation actions");

    await document.getElementById("show-control").dispatch("click");
    const valveControl = document.getElementById("control-brew_path_valve");
    assert.equal(valveControl.disabled, false,
      "fixture direct-control snapshot enables the simulated control");
    valveControl.value = "on";
    await valveControl.dispatch("change");
    const directAction = directControlActions.at(-1);
    assert.equal(directAction.runtime_id, "runtime-task");
    assert.equal(directAction.client_id, app.direct.clientId);
    assert.match(directAction.request_id, /^browser-/);
    assert.equal(directAction.action, "set");
    assert.equal(directAction.signal, "brew_path_valve");
    assert.equal(directAction.value, "on");
    assert.equal(document.getElementById("control-status").textContent,
      "Controller accepted the override.");
    await app.showView("monitor");
    assert.equal(directControlActions.at(-1).action, "release",
      "leaving Direct control releases the simulated browser-owned override");

    const taskPanel = document.getElementById("task-view-panel");
    const swipe = async (dx, dy) => {
      const start = {x: 100, y: 100};
      taskPanel.listeners.pointerdown({type: "pointerdown", clientX: start.x,
        clientY: start.y, target: taskPanel, button: 0});
      taskPanel.listeners.pointerup({type: "pointerup", clientX: start.x + dx,
        clientY: start.y + dy, target: taskPanel, button: 0});
      await new Promise(resolve => setImmediate(resolve));
    };
    await swipe(-65, 0);
    assert.equal(taskActions.at(-1).action, "left");
    assert.equal(taskActions.at(-1).runtime_id, "runtime-task");
    assert.equal(document.getElementById("task-recipe-name").textContent, "Pinoro");
    await document.getElementById("task-down-ready").dispatch("click");
    assert.equal(taskActions.at(-1).action, "down");
    assert.equal(document.getElementById("task-recipe-name").textContent, "Lungo");
    assert.equal(document.getElementById("task-stop-target").textContent, "50 g",
      "the optional stop target follows the displayed recipe output");
    await document.getElementById("task-up-ready").dispatch("click");
    assert.equal(document.getElementById("task-recipe-name").textContent, "Pinoro");
    assert.equal(document.getElementById("task-stop-target").textContent, "40 g");
    outputStopEnabled = true;
    outputStopLast = {state: "inhibited", shot_id: "lost-shot",
      reason: "Machine timer and shot recorder disagree."};
    await app.pollState();
    assert.equal(document.getElementById("scale-output-stop-status").textContent,
      "On · last shot unavailable");
    assert.equal(document.getElementById("scale-output-stop-status").title,
      outputStopLast.reason);
    await document.getElementById("task-center-ready").dispatch("click");
    assert.equal(taskActions.at(-1).action, "center");
    assert.equal(document.getElementById("task-ready-view").hidden, false);
    await swipe(65, 0);
    assert.equal(taskActions.at(-1).action, "right",
      "a right swipe from ready opens shot history");
    assert.equal(document.getElementById("task-chart-view").hidden, false);
    assert.equal(document.getElementById("task-chart-timestamp").textContent,
      new Date(taskShotStartUtcUs / 1000).toLocaleString(),
      "task-view history shows the selected shot's known local date and time");
    taskShotStartUtcUs = null;
    await app.pollState();
    assert.equal(document.getElementById("task-chart-timestamp").textContent, "—",
      "a shot without a stored UTC timestamp stays unknown");
    taskShotStartUtcUs = 1792861200000000;
    await app.pollState();
    await document.getElementById("task-down-chart").dispatch("click");
    assert.equal(taskActions.at(-1).action, "down",
      "history keeps the on-screen up/down shot controls");
    await document.getElementById("task-center-chart").dispatch("click");
    assert.equal(taskMode, "ready");

    await document.getElementById("show-recipes").dispatch("click");
    assert.equal(document.getElementById("recipes-view").hidden, false);
    assert.equal(document.getElementById("settings-view").hidden, true);
    assert.equal(document.getElementById("monitor-view").hidden, true);
    assert.equal(document.getElementById("show-recipes")["aria-pressed"], "true");
    const recipeElement = id => document.getElementById(id);
    const selectionCount = () => taskActions.filter(item => item.action === "select_recipe").length;
    const clickRecipe = id => recipeElement(id).dispatch("click");
    const inputRecipe = (id, value) => { recipeElement(id).value = value; };
    const descendants = node => [node, ...node.children.flatMap(descendants)];
    const sourceProfile = file => fs.readFileSync(path.join(__dirname, "fixtures", "recipe_profiles", file), "utf8");
    const picker = recipeElement("recipe-library-picker");
    assert.deepEqual(picker.children.map(option => option.value),
      recipePage.filter(recipe => !recipe.is_unspecified).map(recipe => recipe.id + ":" + recipe.revision));
    picker.value = "fixture-lungo:2";
    await picker.dispatch("change", {target: picker});
    assert.equal(picker.value, "fixture-lungo:2");
    assert.equal(selectedRecipe.id, "fixture-espresso", "opening a library item only reads it");
    assert.equal(selectionCount(), 0);
    await clickRecipe("recipe-library-fixture-espresso");
    const legacyDetails = descendants(recipeElement("recipe-reader-content"));
    assert.ok(legacyDetails.some(element => element.textContent === "Beans"));
    assert.ok(legacyDetails.some(element => element.textContent === "9E"));
    assert.ok(legacyDetails.some(element => element.textContent === "Effective definition"));
    await clickRecipe("recipe-edit");
    inputRecipe("recipe-name", "Espresso revised");
    for (const view of ["standby", "ready", "cold", "recipes", "brew", "result",
        "history", "steam", "steam-shot"]) {
      taskMode = view;
      await app.pollState();
      assert.equal(document.getElementById("recipe-name").disabled, false,
        `recipe editing stays enabled in ${view}`);
      assert.equal(document.getElementById("recipe-save").disabled, false);
      assert.equal(document.getElementById("recipe-editor-status").textContent, "");
      assert.equal(document.getElementById("recipe-preinfusion-enabled").disabled, false,
        `preinfusion can be edited in ${view}`);
      assert.equal(document.getElementById("recipe-preinfusion-controls").hidden, true,
        "disabled preinfusion keeps its recipe controls collapsed");
      assert.equal(recipeElement("recipe-name").value, "Espresso revised");
      assert.equal(recipeElement("recipe-import").disabled, true);
      assert.equal(recipeElement("recipe-new").disabled, true);
    }
    taskMode = "standby";
    await app.pollState();
    const preinfusionCheckbox = document.getElementById("recipe-preinfusion-enabled");
    preinfusionCheckbox.checked = true;
    preinfusionCheckbox.dispatch("change");
    assert.equal(document.getElementById("recipe-preinfusion-controls").hidden, false);
    assert.equal(document.getElementById("recipe-preinfusion-start-percent").disabled, false);
    assert.equal(document.getElementById("recipe-pressurized-bloom-duration").disabled, false);
    document.getElementById("recipe-target-temperature").value = "95";
    document.getElementById("recipe-pump-strength").value = "0";
    document.getElementById("recipe-preinfusion-start-percent").value = "26";
    document.getElementById("recipe-preinfusion-target-pressure").value = "3.2";
    document.getElementById("recipe-pressurized-bloom-duration").value = "4";
    document.getElementById("recipe-bloom-duration").value = "6.5";
    document.getElementById("recipe-name").value = "Espresso revised";
    document.getElementById("task-recipe-form").dispatch("input");
    await document.getElementById("task-recipe-form").dispatch("submit");
    assert.equal(recipeRequests[0].action, "revise");
    assert.equal(recipeRequests[0].expected_revision, 3);
    assert.equal(recipeRequests[0].target_temperature_c, 95);
    assert.equal(recipeRequests[0].pump_strength_percent, 0);
    assert.equal(recipeRequests[0].preinfusion_enabled, true);
    assert.equal(recipeRequests[0].preinfusion_start_percent, 26);
    assert.equal(recipeRequests[0].preinfusion_target_pressure_mbar, 3200);
    assert.equal(recipeRequests[0].pressurized_bloom_duration_s, 4);
    assert.equal(recipeRequests[0].bloom_duration_s, 6.5);
    assert.ok(descendants(document.getElementById("recipe-reader-content")).some(
      element => element.textContent ===
        "26% to 3.2 bar · 4 s pressurized bloom · 6.5 s pump-off bloom"),
      "the loaded recipe review shows both bloom phases");
    assert.equal(selectionCount(), 0);
    assert.equal(selectedRecipe.revision, 3);
    taskMode = "ready";
    await clickRecipe("recipe-use");
    assert.equal(taskActions.at(-1).action, "select_recipe");
    assert.equal(taskActions.at(-1).revision, 4);
    assert.equal(selectedRecipe.pump_strength_percent, 0);
    assert.equal(selectedRecipe.preinfusion_enabled, true,
      "the selected recipe revision includes preinfusion fields");
    assert.equal(document.getElementById("task-recipe-preinfusion").textContent,
      "26% · 3.2 bar · 4 s pressurized bloom · 6.5 s pump-off bloom",
      "the saved preinfusion settings appear in the recipe summary");
    assert.equal(pumpDesiredPercent, 100,
      "changing the idle recipe leaves the 100% idle target unchanged");
    assert.equal(pumpAcknowledgedPercent, 100);

    await clickRecipe("recipe-new");
    await clickRecipe("recipe-new-victoria");
    taskMode = "brew";
    pinnedRecipe = {...selectedRecipe};
    await app.pollState();
    assert.equal(document.getElementById("recipe-save").disabled, false,
      "new recipes can be created during a shot");
    assert.equal(document.getElementById("recipe-preinfusion-enabled").checked, false,
      "new recipes default to preinfusion disabled");
    assert.equal(document.getElementById("recipe-preinfusion-controls").hidden, true);
    assert.equal(document.getElementById("recipe-pressurized-bloom-duration").value, "0",
      "new recipes default to no pressurized bloom");
    document.getElementById("recipe-name").value = "New recipe";
    inputRecipe("recipe-dose", "18");
    inputRecipe("recipe-beans", "House");
    inputRecipe("recipe-target-time", "30");
    inputRecipe("recipe-target-output", "40");
    document.getElementById("recipe-target-temperature").value = "96";
    document.getElementById("recipe-pump-strength").value = "100";
    document.getElementById("task-recipe-form").dispatch("input");
    await document.getElementById("task-recipe-form").dispatch("submit");
    assert.equal(recipeRequests[1].action, "create");
    assert.equal(recipeRequests[1].target_temperature_c, 96);
    assert.equal(recipeRequests[1].pump_strength_percent, 100);
    assert.equal(recipeRequests[1].preinfusion_enabled, false);
    assert.equal(recipeRequests[1].pressurized_bloom_duration_s, 0);
    assert.equal(selectionCount(), 1);
    await clickRecipe("recipe-use");
    const newScalar = selectedRecipe;
    assert.equal(selectionCount(), 2);
    assert.equal(taskActions.at(-1).recipe_id, recipeRequests[1].recipe_id);
    assert.equal(taskActions.at(-1).revision, 1);
    assert.equal(recipeElement("task-chart-recipe").textContent, "Espresso revised");
    taskMode = "ready";
    pinnedRecipe = null;
    await app.pollState();
    assert.equal(document.getElementById("task-recipe-preinfusion").textContent,
      "Off");
    await clickRecipe("recipe-new");
    await clickRecipe("recipe-new-victoria");
    inputRecipe("recipe-name", "Lost receipt");
    inputRecipe("recipe-dose", "18");
    inputRecipe("recipe-beans", "House");
    loseRecipeResponse = true;
    await document.getElementById("task-recipe-form").dispatch("submit");
    assert.equal(recipeRequests.length, 3, "a lost recipe save is never resent");
    assert.match(recipeElement("recipe-action-status").textContent, /Saved · v1/);
    assert.equal(selectedRecipe.id, newScalar.id);
    loseRecipeResponse = false;

    await clickRecipe("recipe-import");
    inputRecipe("recipe-import-text", "{malformed JSON");
    await clickRecipe("recipe-import-review");
    assert.match(recipeElement("recipe-import-status").textContent, /malformed/);
    const tcl = "profile_title {Classic espresso}\nprofile_type settings_2a\nespresso_temperature 93\nespresso_pressure 9";
    inputRecipe("recipe-import-text", tcl);
    await clickRecipe("recipe-import-review");
    assert.equal(recipeElement("recipe-stage-save").textContent, "Save draft");
    await clickRecipe("recipe-stage-save");
    assert.equal(recipeRequests[3].name, "Classic espresso");
    assert.equal(recipeRequests[3].profile.original, tcl);
    assert.equal(recipeRequests[3].profile.definition, null);
    assert.equal(recipeElement("recipe-use").hidden, true);

    async function reviewImported(source, via) {
      await clickRecipe("recipe-import");
      if (via === "file") {
        await recipeElement("recipe-import-file").dispatch("change", {
          target: {files: [{name: "profile.json", text: async () => source}]}});
      } else if (via === "drop") {
        await recipeElement("recipe-drop-zone").dispatch("drop", {
          dataTransfer: {files: [{name: "profile.json", text: async () => source}]}});
      } else {
        inputRecipe("recipe-import-text", source);
        await clickRecipe("recipe-import-review");
      }
      assert.equal(recipeElement("recipe-stage-save").textContent, "Save draft");
      return descendants(recipeElement("recipe-stage-editor")).filter(control => control.type === "checkbox");
    }
    function acceptAll(checkboxes) {
      for (const input of checkboxes) {
        input.checked = true;
        input.dispatch("change");
      }
      assert.equal(recipeElement("recipe-stage-save").textContent, "Save recipe");
    }
    const gentle = sourceProfile("decent-gentle.json");
    const choices = await reviewImported(gentle, "paste");
    assert.equal(choices.length, 3, "equal sensor and limiter substitutions are grouped");
    acceptAll(choices);
    await clickRecipe("recipe-stage-save");
    const gentleSave = recipeRequests.at(-1);
    assert.equal(gentleSave.profile.original, gentle);
    assert.equal(gentleSave.profile.adaptations.length, 8);
    assert.ok(gentleSave.profile.adaptations.every(item => item.accepted));
    const finishWater = gentleSave.profile.definition.finish.find(item =>
      item.axis === "water_from_stage");
    const finishWaterStageName = gentleSave.profile.definition.stages[finishWater.from_stage].name;
    assert.ok(descendants(recipeElement("recipe-reader-content"))
      .some(element => element.tagName === "dt" && element.textContent === "Stages"));
    assert.equal(selectedRecipe.id, newScalar.id);
    taskMode = "brew";
    pinnedRecipe = {...selectedRecipe};
    await app.pollState();
    await clickRecipe("recipe-edit");
    const stageEdit = () => descendants(recipeElement("recipe-stage-editor"));
    const stageName = stageEdit().find(element => element.tagName === "label" && element.textContent === "Stage name").children[0];
    stageName.value = "Heat and fill";
    stageName.dispatch("input");
    const stageButton = (name, region = recipeElement("recipe-stage-editor")) =>
      descendants(region).find(element => element.tagName === "button" && element.textContent === name);
    const editStages = () => stageEdit().filter(element => element.className === "recipe-stage");
    const stageField = (stage, label) => descendants(stage).find(element =>
      element.tagName === "label" && element.textContent === label).children[0];
    const timeStageIndex = () => editStages().findIndex(stage =>
      stageField(stage, "Stage name").value === "Stage 7");
    stageButton("Add stage").dispatch("click");
    assert.equal(editStages().length, 6);
    const pumpOffObjective = stageField(editStages()[5], "Pump objective");
    pumpOffObjective.value = "off";
    pumpOffObjective.dispatch("change");
    stageButton("Add stage").dispatch("click");
    assert.equal(editStages().length, 7);
    const addedObjective = stageField(editStages()[6], "Pump objective");
    addedObjective.value = "time";
    addedObjective.dispatch("change");
    assert.equal(Number(stageField(editStages()[6], "Time target · s").value), 15,
      "a new time objective uses the stage's existing time exit");
    assert.equal(Number(stageField(editStages()[6], "s").value), 15,
      "selecting a time objective preserves its declared stage exit");
    const scopeFor = index => descendants(editStages()[timeStageIndex()]).find(element =>
      element.dataset.countTimeStage === String(index));
    const currentScope = descendants(editStages()[6]).find(element =>
      element.dataset.timeScopeCurrent === "6");
    assert.equal(currentScope.checked, true, "the Time stage is always included");
    assert.equal(currentScope.disabled, true, "the mandatory current stage cannot be unchecked");
    assert.deepEqual(descendants(editStages()[6]).filter(element =>
      element.dataset.countTimeStage !== undefined ||
      element.dataset.timeScopeCurrent !== undefined).map(element =>
      element.dataset.timeScopeCurrent === undefined ? element.dataset.countTimeStage : "current"),
    ["0", "1", "2", "3", "4", "5", "current"],
    "eligible stages appear in recipe order before the mandatory current stage");
    assert.deepEqual(descendants(editStages()[6]).filter(element =>
      element.dataset.countTimeStage !== undefined).map(element => element.dataset.countTimeStage),
    ["0", "1", "2", "3", "4", "5"], "the picker contains only preceding stages");
    assert.equal(stageField(editStages()[5], "Pump objective").value, "off");
    let pumpOffScope = scopeFor(5);
    assert.ok(pumpOffScope, "pump-off stages are eligible count-time references");
    pumpOffScope.checked = true;
    pumpOffScope.dispatch("change");
    pumpOffScope = scopeFor(5);
    pumpOffScope.checked = false;
    pumpOffScope.dispatch("change");
    for (const index of [0, 2]) {
      const input = scopeFor(index);
      input.focus();
      input.checked = true;
      input.dispatch("change");
      assert.strictEqual(document.activeElement, scopeFor(index),
        "checkbox re-render restores focus to the same stage reference");
      assert.equal(document.activeElement.dataset.countTimeStage, String(index));
    }
    const selectedStageName = stageField(editStages()[2], "Stage name").value;
    const liveStageName = stageField(editStages()[0], "Stage name");
    liveStageName.selectionStart = 3;
    liveStageName.value = "Warmup";
    liveStageName.dispatch("input");
    assert.strictEqual(stageField(editStages()[0], "Stage name"), liveStageName,
      "renaming updates scope labels without rebuilding the active input");
    assert.equal(liveStageName.selectionStart, 3, "renaming preserves the caret");
    const timeSummaries = descendants(editStages()[timeStageIndex()]).filter(element =>
      element.tagName === "span").map(element => element.textContent);
    assert.ok(timeSummaries.some(text =>
      text.includes("1 Warmup") && text.includes("3 " + selectedStageName)),
    "the collapsed editor summary follows stage names: " + JSON.stringify(timeSummaries));

    while (timeStageIndex() > 0) {
      const index = timeStageIndex();
      stageButton("Move up", editStages()[index]).dispatch("click");
    }
    const movedScope = editStages()[0];
    const movedWarnings = descendants(movedScope).filter(element =>
      element.className === "recipe-warning" &&
      element.dataset.countTimeInvalidIndex !== undefined);
    assert.equal(movedWarnings.length, 2, "references moved after their target stay flagged");
    const movedWarningText = movedWarnings.flatMap(row => descendants(row)
      .filter(element => element.tagName === "span").map(element => element.textContent));
    assert.ok(movedWarningText.includes("2 Warmup is after this Time stage."),
      JSON.stringify(movedWarningText));
    assert.equal(recipeElement("recipe-stage-save").disabled, true);
    const requestsBeforeInvalid = recipeRequests.length;
    await recipeElement("recipe-stage-save").dispatch("click");
    assert.equal(recipeRequests.length, requestsBeforeInvalid,
      "the payload validation prevents a POST with an ineligible reference");
    assert.match(recipeElement("recipe-action-status").textContent, /unique stages before/);

    const selectedDrive = editStages().findIndex(stage =>
      stageField(stage, "Stage name").value === selectedStageName);
    stageButton("Remove stage", editStages()[selectedDrive]).dispatch("click");
    const unresolved = descendants(editStages()[0]).find(element =>
      element.className === "recipe-warning" && element.dataset.countTimeInvalidIndex === "1");
    assert.ok(unresolved && descendants(unresolved).some(element =>
      element.textContent === "Selected stage was deleted. Remove this reference before saving."),
    "deleting a selected stage leaves a visible unresolved reference");
    assert.equal(recipeElement("recipe-stage-save").disabled, true);
    descendants(unresolved).find(element => element.tagName === "button" &&
      element.textContent === "Remove reference").dispatch("click");
    assert.equal(recipeElement("recipe-stage-save").disabled, true,
      "the remaining reference stays flagged until its stage is restored before the target");
    stageButton("Move down", editStages()[0]).dispatch("click");
    assert.equal(timeStageIndex(), 1);
    assert.equal(scopeFor(0).checked, true,
      "selection follows the renamed stage identity and is restored by reordering");
    while (timeStageIndex() < editStages().length - 1) {
      const index = timeStageIndex();
      stageButton("Move down", editStages()[index]).dispatch("click");
    }
    assert.equal(recipeElement("recipe-stage-save").disabled, false);

    stageButton("Move up", editStages()[3]).dispatch("click");
    assert.equal(editStages().length, 6);
    const phaseTemperature = descendants(editStages()[0]).find(element => element.tagName === "label" &&
      element.textContent === "Brew temperature · °C").children[0];
    phaseTemperature.value = "93";
    phaseTemperature.dispatch("input");
    const pumpObjective = stageField(editStages()[0], "Pump objective");
    pumpObjective.value = "time";
    pumpObjective.dispatch("change");
    const cupOutput = stageField(editStages()[0], "Total cup output · g");
    const stageDuration = stageField(editStages()[0], "Time target · s");
    assert.equal(Number(cupOutput.value), 36);
    const declaredStageTime = gentleSave.profile.definition.stages[0].exits.find(
      exit => exit.axis === "stage_time").value;
    assert.equal(Number(stageDuration.value), declaredStageTime,
      "a new time objective keeps the stage's declared time exit");
    cupOutput.value = "18";
    cupOutput.dispatch("input");
    stageDuration.value = "12";
    stageDuration.dispatch("input");
    await app.pollState();
    assert.equal(stageEdit().find(element => element.tagName === "label" &&
      element.textContent === "Stage name").children[0].value, "Warmup");
    await clickRecipe("recipe-stage-save");
    const revisedGentle = recipeRequests.at(-1);
    assert.equal(revisedGentle.expected_revision, 1);
    assert.equal(revisedGentle.profile.definition.stages[0].name, "Warmup");
    assert.deepEqual(revisedGentle.profile.definition.stages[0].pump,
      {target: "time", output_g: 18, duration_s: 12});
    assert.deepEqual(revisedGentle.profile.definition.stages.at(-1).pump.count_time_from, [0],
      "selected count-time stages survive save and readback");
    assert.deepEqual(revisedGentle.profile.definition.stages[0].exits,
      gentleSave.profile.definition.stages[0].exits,
      "editing the time target preserves the stage's declared exits");
    assert.ok(descendants(recipeElement("recipe-reader-content")).some(element =>
      element.textContent.includes("Time priority · 18 g cup output in 12 s")));
    assert.equal(descendants(recipeElement("recipe-reader-content")).filter(element =>
      element.textContent.includes("Count time from 1 Warmup")).length,
    1, "the reader shows the selected scope once");
    const revisedFinishWater = revisedGentle.profile.definition.finish.find(item =>
      item.axis === "water_from_stage");
    assert.equal(revisedFinishWater.from_stage, revisedGentle.profile.definition.stages.findIndex(
      stage => stage.name === finishWaterStageName),
    "existing water references remain attached to their stage identity through reorder");
    assert.equal(revisedGentle.profile.original, gentle);
    assert.deepEqual(revisedGentle.profile.adaptations.map(({stage, ...item}) => item),
      gentleSave.profile.adaptations.map(({stage, ...item}) => item));
    assert.ok(descendants(recipeElement("recipe-reader-content"))
      .some(element => element.tagName === "dd" && element.textContent === "88–93 °C"));
    assert.equal(selectedRecipe.id, newScalar.id);
    await clickRecipe("recipe-edit");
    assert.equal(stageField(editStages()[0], "Pump objective").value, "time");
    assert.equal(Number(stageField(editStages()[0], "Total cup output · g").value), 18);
    assert.equal(Number(stageField(editStages()[0], "Time target · s").value), 12);
    assert.equal(scopeFor(0).checked, true, "saved count-time selection reopens checked");
    await clickRecipe("recipe-stage-save");
    const reopenedTime = recipeRequests.at(-1);
    assert.equal(reopenedTime.expected_revision, 2);
    assert.deepEqual(reopenedTime.profile.definition.stages[0].pump,
      {target: "time", output_g: 18, duration_s: 12});
    assert.deepEqual(reopenedTime.profile.definition.stages.at(-1).pump.count_time_from, [0]);
    await clickRecipe("recipe-use");
    assert.equal(selectedRecipe.id, gentleSave.recipe_id);
    assert.equal(selectedRecipe.revision, 3);
    assert.equal(recipeElement("task-chart-recipe").textContent, "New recipe");

    const savedKey = gentleSave.recipe_id + ":3";
    const savedDetail = recipeRecords.get(savedKey);
    const malformedDetail = JSON.parse(JSON.stringify(savedDetail));
    malformedDetail.profile.definition.stages.at(-1).pump.count_time_from = {malformed: true};
    recipeRecords.set(savedKey, malformedDetail);
    await clickRecipe("recipe-library-" + gentleSave.recipe_id);
    await clickRecipe("recipe-edit");
    const malformedStage = editStages().at(-1);
    assert.ok(descendants(malformedStage).some(element =>
      element.tagName === "span" && element.textContent === "Invalid count-time stage references."),
    "a malformed stored scope renders a repair action without throwing");
    assert.equal(recipeElement("recipe-stage-save").disabled, true);
    const requestsBeforeRepair = recipeRequests.length;
    stageButton("Clear references", malformedStage).dispatch("click");
    assert.equal(recipeElement("recipe-stage-save").disabled, false,
      "clearing a malformed scope restores save availability");
    assert.equal(recipeRequests.length, requestsBeforeRepair,
      "repairing the local draft does not submit it");
    stageButton("Cancel").dispatch("click");
    recipeRecords.set(savedKey, savedDetail);
    await clickRecipe("recipe-library-" + gentleSave.recipe_id);

    taskMode = "history";
    await app.pollState();
    assert.equal(recipeElement("task-chart-recipe").textContent, "New recipe");

    for (const [file, method] of [["gaggimate-gagne.json", "drop"], ["gaggiuino-blooming.json", "file"]]) {
      const original = sourceProfile(file);
      acceptAll(await reviewImported(original, method));
      await clickRecipe("recipe-stage-save");
      assert.equal(recipeRequests.at(-1).profile.original, original);
      assert.equal(selectedRecipe.revision, 3);
    }
    acceptAll(await reviewImported(sourceProfile("gaggiuino-blooming.json"), "paste"));
    await clickRecipe("recipe-stage-save");
    assert.match(recipeRequests.at(-1).name, / copy$/);
    assert.notEqual(recipeRequests.at(-1).recipe_id, recipeRequests.at(-2).recipe_id);

    await clickRecipe("recipe-library-fixture-espresso");
    await clickRecipe("recipe-edit");
    const remoteRecipe = {...recipeRecords.get("fixture-espresso:4"), revision: 5, name: "Remote revision"};
    recipeRecords.set("fixture-espresso:5", remoteRecipe);
    inputRecipe("recipe-name", "Unsaved conflicting name");
    await recipeElement("task-recipe-form").dispatch("submit");
    assert.match(recipeElement("recipe-action-status").textContent, /conflict/);
    assert.equal(recipeElement("recipe-name").value, "Unsaved conflicting name");
    await clickRecipe("recipe-simple-cancel");
    await clickRecipe("recipe-library-" + newScalar.id);
    await clickRecipe("recipe-use");
    await clickRecipe("recipe-library-" + gentleSave.recipe_id);
    await clickRecipe("recipe-clone");
    assert.equal(recipeElement("recipe-clone").disabled, true);
    await clickRecipe("recipe-stage-save");
    const stageCopy = recipeRequests.at(-1);
    assert.equal(stageCopy.action, "create");
    assert.notEqual(stageCopy.recipe_id, revisedGentle.recipe_id);
    assert.equal(stageCopy.name, revisedGentle.name + " copy");
    assert.deepEqual(stageCopy.profile, revisedGentle.profile);
    assert.equal(selectedRecipe.id, newScalar.id);
    await clickRecipe("recipe-library-" + newScalar.id);
    await clickRecipe("recipe-clone");
    assert.equal(recipeElement("recipe-name").value, newScalar.name + " copy");
    assert.equal(recipeElement("recipe-target-temperature").value, String(newScalar.target_temperature_c));
    await recipeElement("task-recipe-form").dispatch("submit");
    const scalarCopy = recipeRequests.at(-1);
    assert.equal(scalarCopy.action, "create");
    assert.notEqual(scalarCopy.recipe_id, newScalar.id);
    assert.equal(selectedRecipe.id, newScalar.id);
    assert.equal(picker.value, scalarCopy.recipe_id + ":1", "the mobile picker includes an open copy beyond the current page");

    await clickRecipe("recipe-new");
    await clickRecipe("recipe-new-stages");
    const rampRecipeName = stageField(recipeElement("recipe-stage-editor"), "Name");
    rampRecipeName.value = "Timed pressure ramp";
    rampRecipeName.dispatch("input");
    const transition = stageField(editStages()[0], "Transition");
    transition.value = "linear";
    transition.dispatch("change");
    const rampTarget = stageField(editStages()[0], "Target · bar");
    rampTarget.value = "9";
    rampTarget.dispatch("input");
    const setRampSpan = value => {
      const span = stageField(editStages()[0], "Span · s");
      span.value = value;
      span.dispatch("input");
    };
    setRampSpan("10");
    const addRampExit = stageButton("Add advance at 10 s", editStages()[0]);
    assert.equal(addRampExit.disabled, false);
    addRampExit.dispatch("click");
    assert.equal(stageButton("Add advance at 10 s", editStages()[0]).disabled, true,
      "the shortcut cannot duplicate an equivalent exit");
    setRampSpan("12");
    assert.equal(stageButton("Add advance at 12 s", editStages()[0]).disabled, false);
    await clickRecipe("recipe-stage-save");
    const savedRamp = recipeRequests.at(-1).profile.definition.stages[0];
    assert.deepEqual(savedRamp.pump, {target: "pressure", start: {source: "actual"},
      end: 9, curve: "linear", axis: "stage_time", span: 12});
    assert.deepEqual(savedRamp.exits, [
      {axis: "stage_time", op: "gte", value: 15, action: "advance"},
      {axis: "stage_time", op: "gte", value: 10, action: "advance"},
    ], "the shortcut adds an independent exit without rewriting the existing rule");
    assert.ok(descendants(recipeElement("recipe-reader-content")).some(element =>
      element.textContent === "Advance · Stage time ≥ 10 s"));

    pinnedRecipe = null;
    taskMode = "ready";
    await app.pollState();
    await app.showView("monitor");
    assert.equal(document.getElementById("recipes-view").hidden, true);
    assert.equal(document.getElementById("show-recipes")["aria-pressed"], "false");

    const override = document.getElementById("task-temperature-override");
    override.checked = false;
    await override.dispatch("change");
    assert.deepEqual(taskActions.at(-1), {runtime_id: "runtime-task",
      action: "override", enabled: false});
    assert.equal(document.getElementById("task-temperature-override").checked, false);

    stopToggle.checked = false;
    stopToggle.dispatch("change");
    for (let attempt = 0; attempt < 15 && !stopRequests.length; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    for (let attempt = 0; attempt < 15 && stopRequests.length < 3; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(stopRequests.length, 3);
    for (let attempt = 0; attempt < 15 && stopToggle.disabled; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(stopToggle.disabled, false);
    assert.equal(stopRequests[0].enabled, true);
    assert.equal(stopRequests[2].enabled, false);
    assert.equal(Object.hasOwn(stopRequests[0], "target_g"), false,
      "output stop is armed against the immutable recipe target, without a global grams write");
    stopRunout.value = "6.2";
    stopDelay.value = "750";
    stopRunout.dispatch("change");
    for (let attempt = 0; attempt < 15 && stopRequests.length < 4; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.equal(stopRequests.length, 4);
    assert.equal(stopRequests[3].runout_g, 6.2);
    assert.equal(stopRequests[3].delay_ms, 750);
    assert.equal(stopRequests[3].enabled, false);
    assert.equal(document.getElementById("task-stop-target").textContent, "40 g");

    taskMode = "cold";
    await app.pollState();
    assert.equal(document.getElementById("task-chart-view").hidden, false,
      "the cold ready view continues to show its machine history graph");
    assert.equal(document.getElementById("task-ready-check").hidden, false);
    assert.equal(document.getElementById("task-ready-check").textContent, "PREHEATING");
    taskMode = "cooling";
    await app.pollState();
    assert.equal(document.getElementById("task-ready-check").textContent, "COOLING DOWN",
      "the monitor shows the current temperature status after a shot");
    taskMode = "legacy";
    await app.pollState();
    assert.equal(document.getElementById("task-dose").textContent, "— g");
    assert.equal(document.getElementById("task-output").textContent, "— g");
    assert.equal(document.getElementById("task-recipe-temperature").textContent, "— °C");
    assert.equal(document.getElementById("task-recipe-pump-strength").textContent, "100%",
      "recipes from before the field existed display the 100 percent default");
    taskMode = "multibyte";
    await app.pollState();
    assert.equal(document.getElementById("task-recipe-name").textContent, "☕️".repeat(20));

    taskMode = "result";
    await app.pollState();
    assert.equal(document.getElementById("task-chart-view").hidden, false);
    assert.equal(document.getElementById("task-total-duration").textContent, "18.0 s");
    assert.equal(document.getElementById("task-coffee-duration").textContent, "11.0 s");
    assert.equal(document.getElementById("task-average-flow").textContent, "2.30 g/s");
    const frozenChart = document.getElementById("live-chart").chart;
    assert.equal(frozenChart.options.scales.x.max, 30);
    assert.equal(frozenChart.options.scales.flow.min, 0);
    assert.equal(frozenChart.options.scales.flow.max, 2.5);
    assert.equal(frozenChart.options.series.find(series => series.scale === "flow").spanGaps,
      true, "joined chart timestamps cannot introduce new flow breaks");
    assert.ok(frozenChart.data[0][1].includes(null), "missing telemetry bins remain gaps");
    const frozenData = JSON.parse(JSON.stringify(frozenChart.data));
    assert.equal(frozenChart.options.axes.some(axis => axis.scale === "heat"), true,
      "heater and pump request share a visible zero to 100 percent axis");
    taskMode = "history";
    await app.pollState();
    assert.equal(document.getElementById("task-chart-recipe").textContent, "New recipe");
    assert.equal(document.getElementById("task-total-duration").textContent, "18.0 s");
    assert.deepEqual(document.getElementById("live-chart").chart.data, frozenData,
      "the selected history chart uses the same prepared trace and x extent as the frozen result");
    await document.getElementById("task-center-chart").dispatch("click");
    assert.equal(taskMode, "ready");
    flowMetricsAvailable = false;
    taskMode = "result";
    await app.pollState();
    assert.equal(document.getElementById("task-average-flow").textContent, "—",
      "a scale gap does not become a made-up zero average");
    const gappedResult = JSON.parse(JSON.stringify(document.getElementById("live-chart").chart.data));
    taskMode = "history";
    await app.pollState();
    assert.equal(document.getElementById("task-average-flow").textContent, "—");
    assert.deepEqual(document.getElementById("live-chart").chart.data, gappedResult);
    await document.getElementById("task-center-chart").dispatch("click");
    flowMetricsAvailable = true;
    taskMode = "brew";
    await app.pollState();
    assert.equal(document.getElementById("task-chart-view").hidden, false,
      "a new live brew replaces the loaded result/history view");
    assert.equal(document.getElementById("task-center-chart").disabled, true,
      "the live brew view remains under controller authority");
    taskMode = "steam";
    await app.pollState();
    assert.equal(document.getElementById("task-ready-view").hidden, false);
    assert.equal(document.getElementById("task-task-steam").hidden, false,
      "the existing steam status stays visible in the ready task view");
    assert.equal(document.getElementById("task-temperature").textContent, "124.8 °C");
    assert.equal(document.getElementById("task-recipe-name-row").hidden, true);
    assert.equal(document.getElementById("task-ready-target-controls").hidden, true);
    assert.equal(document.getElementById("task-recipe-specs").hidden, true);
    assert.equal(document.getElementById("task-ready-check").hidden, true);
    assert.equal(document.getElementById("task-ready-controls").hidden, true);
    assert.equal(document.getElementById("task-stop-label").hidden, true);
    assert.equal(document.getElementById("task-steam-details").hidden, false);
    assert.equal(document.getElementById("task-steam-target").textContent, "130.0 °C");
    assert.equal(document.getElementById("task-steam-heater").textContent, "42%");
    assert.equal(document.getElementById("task-steam-control").textContent,
      "Enabled · active");
    steamOverrideActive = false;
    await app.pollState();
    assert.equal(document.getElementById("task-steam-control").textContent,
      "Enabled · paused", "saved enablement does not imply active control");
    steamOverrideEnabled = false;
    await app.pollState();
    assert.equal(document.getElementById("task-steam-control").textContent, "Disabled");
    assert.equal(document.getElementById("task-chart-view").hidden, false);
    assert.equal(document.getElementById("task-flow-legend").hidden, true);
    assert.equal(document.getElementById("task-metrics").hidden, true);
    assert.equal(document.getElementById("live-chart").chartConfig.options.xMin, -59);
    assert.equal(document.getElementById("live-chart").chartConfig.options.xMax, 0);
    assert.equal(document.getElementById("live-chart").chartConfig.series.length, 3,
      "steam reuses the temperature/heater chart without scale flow or shot target details");
    assert.equal(document.getElementById("live-chart").chartConfig.series.some(
      item => item.scale === "flow"), false,
      "steam graph never includes the scale flow series");

    taskMode = "steam-cleaning";
    await app.pollState();
    assert.equal(document.getElementById("task-ready-view").hidden, false,
      "cleaning remains visible in the normal task panel");
    assert.equal(document.getElementById("task-task-steam").hidden, true,
      "cleaning takes precedence over the steam indicator");
    assert.equal(document.getElementById("task-cleaning-banner").hidden, false);
    assert.equal(document.getElementById("task-cleaning-banner-flushes").textContent,
      "Flushes 2+");
    assert.equal(document.getElementById("task-ready-target-controls").hidden, false,
      "the cleaning indicator leaves recipe target controls available");
    assert.equal(document.getElementById("task-open-recipes").hidden, false,
      "recipe editing remains available while cleaning");
    assert.equal(document.getElementById("task-ready-check").hidden, true,
      "cleaning does not claim the machine is simply ready");
    assert.equal(document.getElementById("steam-indicator").hidden, true,
      "the diagnostic temperature panel gives cleaning precedence over steam");
    assert.equal(document.getElementById("live-cleaning-indicator").hidden, false);
    assert.equal(document.getElementById("live-cleaning-flushes").textContent,
      "Flushes 2+");
    assert.equal(document.getElementById("mode-source").textContent,
      "Cleaning cycle");

    for (const [mode, visibleView, hiddenView] of [
      ["cleaning-history", "task-chart-view", "task-ready-view"],
      ["cleaning-result", "task-chart-view", "task-ready-view"],
      ["cleaning-standby", "task-standby-view", "task-ready-view"],
    ]) {
      taskMode = mode;
      await app.pollState();
      assert.equal(document.getElementById(visibleView).hidden, false,
        "cleaning indicator does not replace the selected " + mode + " view");
      assert.equal(document.getElementById(hiddenView).hidden, true);
      assert.equal(document.getElementById("task-cleaning-banner").hidden, false);
      assert.equal(document.getElementById("task-cleaning-banner-flushes").textContent,
        "Flushes 2+");
    }
    taskMode = "ready";
    await app.pollState();
    assert.equal(document.getElementById("task-cleaning-banner").hidden, true,
      "the browser cleaning banner hides when the native timer leaves cleaning");

    taskMode = "steam-shot";
    await app.pollState();
    assert.equal(document.getElementById("task-ready-view").hidden, true,
      "an active shot keeps precedence over the steam view");
    assert.equal(document.getElementById("task-chart-view").hidden, false);
    assert.equal(document.getElementById("task-steam-details").hidden, true);
    assert.equal(document.getElementById("task-flow-legend").hidden, false);

    taskMode = "standby";
    await app.pollState();
    assert.equal(document.getElementById("task-standby-view").hidden, false);
    assert.equal(document.getElementById("task-ready-view").hidden, true);
    assert.equal(document.getElementById("task-chart-view").hidden, true);
    assert.equal(document.getElementById("task-standby-label").textContent, "standby");
    assert.equal(document.getElementById("task-wake").disabled, true);
    await app.showView("settings");
    document.getElementById("task-auth-details").open = true;
    document.getElementById("wake-url").value = "https://homeassistant/path";
    await document.getElementById("wake-config-form").dispatch("submit");
    assert.equal(wakeConfigRequests.length, 0,
      "HTTPS is rejected before it reaches the controller's one-shot HTTP client");
    document.getElementById("wake-url").value = "http://example.com/path";
    await document.getElementById("wake-config-form").dispatch("submit");
    assert.equal(wakeConfigRequests.length, 0,
      "nonlocal webhook targets are rejected before they leave the browser");
    const wakeUrl = "http://homeassistant:8123/api/webhook/example";
    document.getElementById("wake-url").value = wakeUrl;
    await document.getElementById("wake-config-form").dispatch("submit");
    assert.deepEqual(wakeConfigRequests, [{method: "POST", url: wakeUrl}]);
    assert.equal(document.getElementById("wake-url").value, "",
      "the write-only wake URL input clears after save");
    assert.equal(document.getElementById("wake-config-status").textContent,
      "Saved · URL hidden");
    assert.equal(document.getElementById("task-wake").disabled, false);
    assert.equal(document.getElementById("task-action-status").textContent.includes(wakeUrl), false);
    const powerHost = document.getElementById("machine-power-host");
    const powerId = document.getElementById("machine-power-device-id");
    powerHost.value = "192.168.1.8";
    powerId.value = "shellyplugsg3-001122334455";
    document.getElementById("machine-power-form").dispatch("input", {target: powerHost});
    await document.getElementById("machine-power-form").dispatch("submit");
    assert.equal(machinePowerRequests.length, 1);
    assert.equal(machinePowerRequests[0].no_shot_minutes, 60);
    assert.equal(machinePowerRequests[0].after_shot_minutes, 15);
    assert.equal(machinePowerSettings.revision, 5);

    failMachinePowerSave = true;
    powerHost.value = "192.168.1.9";
    document.getElementById("machine-power-form").dispatch("input", {target: powerHost});
    await document.getElementById("machine-power-form").dispatch("submit");
    await app.pollState();
    assert.equal(powerHost.value, "192.168.1.9",
      "a failed revision save retains the user's draft through later state polls");
    assert.match(document.getElementById("machine-power-settings-status").textContent,
      /draft kept/);

    await app.showShotSubview("statistics");
    await app.showView("shots");
    const statisticsRequestsBeforeShot = shotStatisticsRequests.length;
    taskMode = "steam-shot";
    await app.pollState();
    taskMode = "result";
    await app.pollState();
    assert.equal(shotStatisticsRequests.length, statisticsRequestsBeforeShot,
      "recorder timer transitions do not refresh statistics before durable storage changes");
    shotHistoryRevision += 1;
    await app.pollState();
    for (let attempt = 0; attempt < 20 &&
         shotStatisticsRequests.length === statisticsRequestsBeforeShot; attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.ok(shotStatisticsRequests.length > statisticsRequestsBeforeShot,
      "a durable history revision refreshes the active statistics view");

    document.dispatch("click", {target: {closest: () => ({})}});
    document.dispatch("click", {target: {closest: () => ({})}});
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(machinePowerActivity.length, 1,
      "deliberate browser input is throttled and reported separately from state polling");
    assert.equal(machinePowerActivity[0].runtime_id, "runtime-task");
    await app.showView("monitor");
    await document.getElementById("task-wake").dispatch("click");
    assert.equal(wakeRequests.length, 1,
      "a lost wake response causes one request and no automatic retry");
    assert.match(wakeRequests[0].request_id, /^wake-[a-z0-9-]+$/);
    assert.match(document.getElementById("task-action-status").textContent,
      /Wake outcome unknown · not resent/);
    assert.equal(JSON.stringify(stateSnapshot()).includes(wakeUrl), false);
    assert.equal(JSON.stringify(storageWrites).includes("fixture-token"), false);
    assert.ok(calls.filter(call => call.path.startsWith("/v1/recipes"))
      .every(call => call.options.headers.Authorization === undefined),
      "recipe creation, revision, and result reads require no browser token");
    assert.ok(!calls.some(call => call.path.startsWith("/v1/workspace/")),
      "ordinary UI actions never submit workspace code");
    console.log("PASS controller-prepared task views, token-free recipes, and one-shot wake");
  } finally {
    global.setInterval = oldSetInterval;
  }
}

async function testSerializedControllerStateReachesMonitor() {
  const statePath = process.env.COFFEE_MONITOR_STATE_PATH;
  assert.ok(statePath, "the integration mode requires a serialized controller response");
  const state = JSON.parse(fs.readFileSync(statePath, "utf8"));
  const document = new FakeDocument();
  document.getElementById("task-chart-view").hidden = true;
  document.getElementById("header-wifi").dataset.state = "unknown";
  const paths = [];
  const response = value => ({ok: true, status: 200, json: async () => value});
  const fetchImpl = async url => {
    const pathname = new URL(url, "http://controller").pathname;
    paths.push(pathname);
    if (pathname === "/v1/state") return response(state);
    if (pathname === "/v1/logs") return response({files: []});
    throw new Error("Unexpected serialized-state integration request: " + pathname);
  };
  const oldSetInterval = global.setInterval;
  global.setInterval = () => 1;
  try {
    boot(document, fetchImpl, FakeWorker,
      {getItem: () => null, setItem() {}});
    for (let attempt = 0; attempt < 30 && !paths.includes("/v1/logs"); attempt++) {
      await new Promise(resolve => setImmediate(resolve));
    }
    assert.ok(paths.includes("/v1/state"), "the real state payload reached boot()");
    const sample = decodeTaskTrace(state.task_view).inspection;
    assert.equal(sample.weight[0][1], 1.5, "half-gram bins decode to cup weight in grams");
    assert.equal(sample.pump[0][1], 0, "a recorded zero request remains measurable");
    assert.ok(paths.includes("/v1/logs"), "initial state rendering completed");
    assert.equal(document.getElementById("task-chart-view").hidden, false,
      "a task_view from the server selects the prepared Monitor chart");
    assert.equal(document.getElementById("task-chart-timestamp").hidden, false);
    assert.notEqual(document.getElementById("task-chart-timestamp").textContent, "—");
    assert.equal(document.getElementById("header-wifi").dataset.state, "connected",
      "the compact network projection drives the Wi-Fi indicator");
    assert.equal(document.getElementById("task-chart-shot-state").textContent,
      "", "a normal history graph needs no internal recording index");
    console.log("PASS serialized /v1/state Monitor integration");
  } finally {
    global.setInterval = oldSetInterval;
  }
}

async function main() {
  if (process.env.COFFEE_MONITOR_STATE_PATH) {
    await testSerializedControllerStateReachesMonitor();
    return;
  }
  testColumnRecordingExpansion();
  await testGraphSettingsClientCoalescesAndUsesControllerReadback();
  await testTargetFlowLoadsCalibrationAfterCompactStartupPolls();
  await testTargetFlowRetiresPreviousRuntimeWrite();
  await testRecipeDraftRestartAndConnectionFence();
  await testRecipeLibraryFencesRuntimeReads();
  await testDisplayRotationClientReconcilesAndRetriesSameRequest();
  const makeTaskChart = (rows, target_s = 20) => ({
    schema: "coffee-task-trace-v1",
    units: ["deci_c", "percent", "centi_g_s", "percent", "decibar"],
    bins: rows.length, target_s, revision: 1, rows,
  });
  const makeTraceTask = (rows, target_s = 20, extra = {}) =>
    ({...extra, chart_trace: makeTaskChart(rows, target_s)});
  const decodedRows = [
    [916, 100, 250, 0, 75],
    [65535, 255, 255, 254, 254],
    [1600, 101, 251, 100, 255],
  ];
  const decodedTrace = decodeTaskTrace(makeTraceTask(decodedRows, 20,
    {total_duration_s: 20}));
  assert.deepEqual(decodedTrace.temperature, [[0, 91.6], [10, null], [20, null]]);
  assert.deepEqual(decodedTrace.heat, [[0, 100], [10, null], [20, null]]);
  assert.deepEqual(decodedTrace.flow, [[0, 2.5], [20, 2.5]],
    "flow holds through missing readings while other channels retain their gaps");
  assert.deepEqual(decodedTrace.pressure, [[0, 7.5], [20, null]],
    "pressure shares row alignment and preserves explicit missing samples");
  const decodedPump = decodeTaskTrace(makeTraceTask(decodedRows, 20));
  const loadingTrace = decodeTaskTrace(makeTraceTask(decodedRows, 20,
    {total_duration_s: 0, trace_observed_span_s: 10, shot_loading: true}));
  assert.deepEqual(loadingTrace.pressure, [[0, 7.5]],
    "loading observations use the request clock before extraction begins");
  assert.deepEqual(decodedPump.pump, [[0, 0], [20, 100]],
    "unobserved pump bins are omitted and zero remains a valid request");
  assert.deepEqual(decodeTaskTrace(makeTraceTask([
    [65534, 254, 255, 43, 254],
    [65534, 254, 255, 255, 254],
    [65534, 254, 255, 75, 254],
  ], 20)).pump,
  [[0, 43], [10, null], [20, 75]],
  "explicit unavailable pump samples break the request line");
  assert.deepEqual(decodeTaskTrace(makeTraceTask([
    [65535, 255, 255, 255, 255],
    [65535, 255, 255, 255, 255],
    [65535, 255, 255, 255, 255],
  ], 20)).pump, [[0, null], [10, null], [20, null]],
  "missing aligned pump values remain unknown, not fabricated");
  const fallbackTrace = decodeTaskTrace({chart_trace: makeTaskChart([], null)});
  assert.equal(fallbackTrace.targetSeconds, 40,
    "unknown trace targets include ten seconds of headroom");
  assert.equal(decodeTaskTrace(makeTraceTask(decodedRows, 1220))
    .temperature[2][0], 1220,
    "expanded traces keep their full time axis beyond 600 seconds");
  const noObservation = decodeTaskTrace(makeTraceTask(
    [[65534, 254, 255, 254, 254]], 30));
  assert.deepEqual(noObservation.temperature, []);
  assert.deepEqual(noObservation.heat, []);
  assert.deepEqual(noObservation.flow, []);
  const oneObservation = decodeTaskTrace(makeTraceTask(
    [[916, 25, 250, 50, 75]], 30));
  assert.deepEqual(oneObservation.temperature, [[0, 91.6]]);
  assert.deepEqual(oneObservation.heat, [[0, 25]]);
  assert.deepEqual(oneObservation.flow, [[0, 2.5]]);

  const sparseRows = Array.from({length: 10},
    () => [65534, 254, 255, 254, 254]);
  const setTrace = (index, temperature, heat, flow, pump = 254, pressure = 254) => {
    const row = sparseRows[index];
    if (temperature !== null) row[0] = Math.round(temperature * 10);
    row[1] = heat; row[2] = flow; row[3] = pump; row[4] = pressure;
  };
  setTrace(0, 92, 20, 100, 0, 75);
  setTrace(2, 93, 30, 120, 43, 80);
  setTrace(3, null, 254, 255, 255, 255);
  sparseRows[3][0] = 65535;
  setTrace(4, 94, 40, 140, 75, 90);
  setTrace(5, null, 255, 255, 254, 255);
  setTrace(6, 95, 50, 160, 50, 100);
  setTrace(7, null, 254, 255, 255, 255);
  setTrace(8, 96, 60, 180, 60, 110);
  const sparseDecoded = decodeTaskTrace(makeTraceTask(sparseRows, 9,
    {total_duration_s: 9}));
  assert.deepEqual(sparseDecoded.temperature, [[0, 92], [2, 93], [3, null],
    [4, 94], [6, 95], [8, 96]],
  "unobserved bins are omitted while explicit temperature breaks remain null");
  assert.deepEqual(sparseDecoded.heat, [[0, 20], [2, 30], [4, 40], [5, null],
    [6, 50], [8, 60]],
  "heater-only gaps remain distinct from unobserved bins");
  assert.deepEqual(sparseDecoded.flow, [[0, 1], [2, 1.2], [4, 1.4],
    [6, 1.6], [8, 1.8], [9, 1.8]],
  "flow bridges both kinds of gaps and holds to observed shot end");
  assert.deepEqual(sparseDecoded.pump, [[0, 0], [2, 43], [3, null], [4, 75],
    [6, 50], [7, null], [8, 60]],
  "pump samples remain aligned across explicit and unobserved bins");
  assert.deepEqual(sparseDecoded.pressure, [[0, 7.5], [2, 8], [3, null],
    [4, 9], [5, null], [6, 10], [7, null], [8, 11]],
  "pressure preserves loss gaps and does not draw unobserved bins");

  const edgeRows = Array.from({length: 10},
    () => [65535, 255, 255, 254, 254]);
  edgeRows[4][2] = 140;
  edgeRows[8][2] = 180;
  edgeRows[9][2] = 200;
  assert.deepEqual(decodeTaskTrace(makeTraceTask(edgeRows, 9,
    {total_duration_s: 8.75})).flow,
  [[0, 1.4], [4, 1.4], [8, 1.8], [8.75, 1.8]],
  "flow holds both observed edges without extending into future recipe padding");
  for (const view of ["history", "result"]) {
    assert.deepEqual(decodeTaskTrace(makeTraceTask(edgeRows, 9,
      {view, total_duration_s: 100,
      history_detail: {start_monotonic_us: 1000000, end_monotonic_us: 8500000}})).flow,
    [[0, 1.4], [4, 1.4], [7.5, 1.4]],
    "recorded machine end bounds flow even when other duration metadata includes tail");
  }
  const absentFlowRows = Array.from({length: 10},
    () => [65535, 255, 255, 254, 254]);
  assert.deepEqual(decodeTaskTrace(makeTraceTask(absentFlowRows, 9,
    {total_duration_s: 9})).flow, [],
  "an absent scale does not fabricate a zero flow line");
  edgeRows[0][2] = 0;
  assert.deepEqual(decodeTaskTrace(makeTraceTask(edgeRows, 9,
    {total_duration_s: 0})).flow, [[0, 0]],
  "zero flow remains a valid observation at shot start");
  const signedRows = [[65534, 254, -35, 254, 254]];
  assert.deepEqual(decodeTaskTrace(makeTraceTask(signedRows, 1,
    {total_duration_s: 1})).flow, [[0, -0.35], [1, -0.35]],
  "signed centi-flow values remain representable in aligned chart rows");

  const draftState = {server: null, draft: {}, enabledDraft: false,
    steamEnabledDraft: false, preheatEnabledDraft: false,
    dirty: false, pending: null};
  const settings = Object.fromEntries(BREW_SETTING_FIELDS.map((field, index) =>
    [field.key, index + 1]));
  const config = {runtime_id: "runtime-config", revision: 4, enabled: false,
    steam_enabled: false, preheat_enabled: false,
    settings: {...settings}};
  mergeBrewTemperatureConfig(draftState, config);
  assert.deepEqual(draftState.draft, settings);
  assert.equal(draftState.steamEnabledDraft, false);
  assert.equal(draftState.preheatEnabledDraft, false);
  draftState.draft.kp = 0.37;
  draftState.enabledDraft = true;
  draftState.steamEnabledDraft = true;
  draftState.preheatEnabledDraft = true;
  draftState.dirty = true;
  mergeBrewTemperatureConfig(draftState, {...config, revision: 5,
    runtime_id: "runtime-rebooted",
    settings: {...settings, kp: 0.5}});
  assert.equal(draftState.conflict, true,
    "polling a new revision marks the dirty draft stale instead of rebasing it silently");
  assert.equal(draftState.draft.kp, 0.37,
    "server polling cannot overwrite a locally edited settings draft");
  const payload = prepareBrewTemperatureRequest(draftState, "browser-request-1");
  assert.equal(payload.runtime_id, "runtime-config");
  assert.equal(payload.expected_revision, 4,
    "a dirty draft keeps the revision it was based on and cannot overwrite a polled update");
  assert.equal(payload.settings.kp, 0.37);
  assert.equal(Object.keys(payload.settings).length, BREW_SETTING_FIELDS.length,
    "the browser sends the complete shared settings record");
  assert.equal(payload.enabled, true);
  assert.equal(payload.steam_enabled, true,
    "steam override has a separate enable preference");
  assert.equal(payload.preheat_enabled, true,
    "preheat override has a separate enable preference");
  const prepared = prepareBrewTemperatureRequest(draftState, "browser-request-2");
  draftState.pending.uncertain = true;
  assert.strictEqual(prepareBrewTemperatureRequest(draftState, "new-id-on-retry"), prepared,
    "retry after an unknown outcome preserves the exact request id and payload");

  let now = 1000, controlCalls = [], failResponse = false;
  let controlSnapshot = {available: true, runtime_id: "runtime-1", signals: {},
    heat: {mode: "auto"}, requests: []};
  const clone = value => JSON.parse(JSON.stringify(value));
  const direct = createDirectControlClient(async (url, options) => {
    assert.equal(url, "/v1/control");
    if (options) {
      const request = JSON.parse(options.body);
      controlCalls.push(request);
      controlSnapshot.requests.push({...request, state: "accepted"});
      if (request.action === "set") {
        const entry = {mode: request.signal === "heater_request" ? "manual" : request.value,
          remaining_ms: 10000, client_id: request.client_id, percent: request.value};
        if (request.signal === "heater_request") controlSnapshot.heat = entry;
        else controlSnapshot.signals[request.signal] = entry;
      }
      if (failResponse) { failResponse = false; throw new Error("lost response"); }
    }
    return {value: clone(controlSnapshot)};
  }, "browser-test", () => now);
  assert.equal(direct.state().available, false);
  await direct.refresh();
  assert.equal(direct.state().available, true);
  await direct.change("set", "heater_request", 35);
  now += 3500;
  assert.equal(direct.needsRenewal(), false, "heat alone must never request renewal");
  assert.equal(direct.state().heat.remaining_ms, 6500);
  await direct.change("set", "brew_path_valve", "on");
  now += 3500;
  assert.equal(direct.needsRenewal(), true, "a browser-owned nonheat override gets a heartbeat");
  await direct.change("renew");
  assert.equal(controlCalls.at(-1).action, "renew");
  assert.equal(controlCalls.at(-1).signal, undefined, "renewal cannot reapply heater demand");
  failResponse = true;
  await direct.change("set", "top_brew_led", "on");
  assert.equal(direct.state().pending, null, "lost HTTP response reconciles against the controller journal");
  assert.equal(controlCalls.filter(item => item.signal === "top_brew_led").length, 1,
    "an uncertain mutation is never replayed");
  now += 10001;
  assert.equal(direct.state().heat.mode, "auto");
  assert.equal(direct.state().signals.brew_path_valve.mode, "auto");
  assert.equal(direct.state().available, false, "stale status cannot enable actuation or renew leases");
  assert.equal(await direct.change("set", "brew_path_pump", "on"), false);

  // An older read cannot overwrite a later mutation's authoritative snapshot.
  let finishRead;
  const raced = createDirectControlClient(async (_url, options) => {
    if (options) return {value: {available: true, runtime_id: "r", signals: {
      brew_path_pump: {mode: "on", client_id: "race", remaining_ms: 10000}}, requests: []}};
    if (finishRead === undefined) return {value: {available: true, runtime_id: "r", signals: {}}};
    return new Promise(resolve => { finishRead = resolve; });
  }, "race", () => now);
  await raced.refresh();
  finishRead = null;
  const oldRead = raced.refresh();
  await raced.change("set", "brew_path_pump", "on");
  finishRead({value: {available: true, runtime_id: "r", signals: {}}});
  await oldRead;
  assert.equal(raced.state().signals.brew_path_pump.mode, "on");

  let missingJournal = true, unknownPosts = 0;
  const unknown = createDirectControlClient(async (_url, options) => {
    if (options) { unknownPosts++; throw new Error("connection lost"); }
    return {value: {available: true, runtime_id: "unknown-r", signals: {},
      requests: missingJournal ? [] : [{request_id: "unknown-client-1",
        client_id: "unknown-client", state: "accepted"}]}};
  }, "unknown-client", () => now);
  await unknown.refresh();
  await unknown.change("set", "heater_request", 100);
  assert.ok(unknown.state().pending, "an absent receipt leaves the outcome unresolved");
  assert.equal(await unknown.change("set", "heater_request", 100), false);
  await unknown.refresh();
  assert.equal(unknownPosts, 1, "polling and another click cannot replay an unresolved action");
  missingJournal = false;
  await unknown.refresh();
  assert.equal(unknown.state().pending, null);

  const canvas = {clientWidth: 480, chart: null};
  const readout = {};
  assert.deepEqual(liveTemperatureProfile({target_temperature_c: 94,
    effective_target_temperature_c: 140, steam_mode: true, steam_mode_known: true,
    steam_mode_source: "inferred_gicar_0x10_toggle"}),
  {configuredTarget: 94, effectiveTarget: 140, modeKnown: true, steamActive: true,
    modeSource: "inferred_gicar_0x10_toggle",
    modeSourceLabel: "Steam · inferred",
    modeSourceTitle: "Gicar steam-button toggle inference. Brew is assumed at startup and after gaps; a clean release is required before another toggle.",
    targetLabel: "Steam target "});
  assert.deepEqual(liveTemperatureProfile({target_temperature_c: 96.5,
    effective_target_temperature_c: 96.5, steam_mode: true, steam_mode_known: false}),
  {configuredTarget: 96.5, effectiveTarget: 96.5, modeKnown: false,
    steamActive: false, modeSource: "unknown", modeSourceLabel: "Mode unknown",
    modeSourceTitle: "Mode source is unavailable.",
    targetLabel: "Mode unknown · "},
  "unknown mode keeps the configured target and does not show the steam state");
  const brewProfile = liveTemperatureProfile({target_temperature_c: 94,
    effective_target_temperature_c: 94, steam_mode: false,
    steam_mode_known: true, steam_mode_source: "assumed_brew_baseline"});
  assert.equal(brewProfile.targetLabel, "Target ");
  assert.equal(brewProfile.modeSourceLabel,
    "Brew · assumed");
  assert.match(brewProfile.modeSourceTitle, /startup and after signal gaps/);
  assert.deepEqual(captureModeDisplay({steam_mode: true,
    steam_mode_source: "inferred_gicar_0x10_toggle",
    steam_mode_limitation: "Assumes brew at capture start."}),
  {label: "Steam · inferred", title: "Assumes brew at capture start."});
  assert.deepEqual(captureModeDisplay({steam_mode: false,
    steam_mode_source: "assumed_brew_baseline", steam_mode_limitation: "Gap note"}),
  {label: "Brew · assumed", title: "Gap note"});
  const pumpExitSource = "inferred_lcc_control_b_0x10_pump_exit";
  const pumpExitProfile = liveTemperatureProfile({target_temperature_c: 94,
    effective_target_temperature_c: 94, steam_mode: false, steam_mode_known: true,
    steam_mode_source: pumpExitSource});
  assert.equal(pumpExitProfile.modeSourceLabel, "Brew · LCC inferred");
  assert.match(pumpExitProfile.modeSourceTitle, /LCC payload B bit 0x10/);
  assert.match(pumpExitProfile.modeSourceTitle, /pump command/);
  assert.deepEqual(captureModeDisplay({steam_mode: false,
    steam_mode_source: pumpExitSource,
    steam_mode_limitation: "Brew baseline assumed at capture start."}), {
    label: "Brew · LCC inferred",
    title: "Brew inferred from the LCC payload B bit 0x10 pump command. Brew baseline assumed at capture start.",
  });
  const steamProfile = liveTemperatureProfile({target_temperature_c: 94,
    effective_target_temperature_c: 140, steam_mode: true, steam_mode_known: true,
    steam_mode_source: "inferred_gicar_0x10_toggle"});
  drawSeries(canvas, [[-59, null], [-1, 126.5], [0, 127]],
    steamProfile.effectiveTarget, "#80c0ff", {xMin: -59, xMax: 0, unit: "°C"});
  assert.equal(canvas.chart.options.scales.y.min, 125.42);
  assert.equal(canvas.chart.options.scales.y.max, 141.08,
    "the live steam graph scales around its effective target");
  const chartOptions = {yMin: 0, yMax: 100, xMin: -59, xMax: 0,
    unit: "%", readout, timeLabel: value => value === 0 ? "Now" : value + "s"};
  drawSeries(canvas, [[-59, 20], [-1, null], [0, 30]], null, "#ffb860", chartOptions);
  assert.equal(canvas.chart.options.scales.y.min, 0);
  assert.equal(canvas.chart.options.scales.y.max, 100);
  assert.ok(canvas.chart.data[0][1].includes(null), "missing samples remain chart gaps");
  drawSeries(canvas, [], null, "#ffb860", chartOptions);
  assert.equal(canvas.chart.options.scales.y.max, 100, "empty heater history keeps its scale");

  drawSeries(canvas, [[-59, 93], [-1, 94], [0, 95]], 94, "#80c0ff", {
    xMin: -59, xMax: 0, unit: "°C", readout,
    timeLabel: value => value === 0 ? "Now" : value + "s",
    secondary: {rows: [[-59, 0], [-1, null], [0, 25]], color: "#ffb860",
      label: "Heat demand"},
    secondaryOverlays: [{rows: [[-59, 75], [-1, 43], [0, null]],
      color: "#8b6fb1", label: "Pump request"}]
  });
  assert.equal(canvas.chart.options.scales.y.min, 92.5, "heater values do not change temperature scale");
  assert.equal(canvas.chart.options.scales.y.max, 95.5);
  assert.equal(canvas.chart.options.scales.heat.max, 100);
  assert.equal(canvas.chart.data[1][1].includes(null), true);
  assert.equal(canvas.chartConfig.series[1].label, "Heat demand");
  assert.equal(canvas.chartConfig.series[2].label, "Pump request");
  assert.equal(canvas.chartConfig.series[2].scale, "heat",
    "pump and heater requests share the same percentage axis");

  drawSeries(canvas, [[0, 92], [1, 93], [2, 94]], 94, "#527c6c", {
    xMin: 0, xMax: 2, unit: "°C", readout,
    pressure: {rows: [[0, 8], [1, null], [2, 16]],
      color: "#c14a90", label: "Pressure"}});
  const pressureSeries = canvas.chartConfig.series.find(item =>
    item.scale === "pressure");
  assert.equal(canvas.chart.options.scales.pressure.min, 0);
  assert.equal(canvas.chart.options.scales.pressure.max, 12);
  assert.deepEqual(pressureSeries.values[1], [8, null, 16],
    "the 0–12 bar display axis never clamps stored 16 bar evidence");
  const pressureAxis = canvas.chart.options.axes.find(axis =>
    axis.scale === "pressure");
  assert.ok(pressureAxis, "pressure uses a separate axis outside the plot");
  assert.equal(pressureAxis.side, 3);
  assert.equal(pressureAxis.size, 36);
  assert.equal(pressureAxis.stroke, "#c14a90");
  assert.deepEqual(canvas.chart.options.axes.map(axis => axis.scale || "x/y"),
    ["x/y", "x/y", "pressure"]);
  assert.deepEqual(pressureAxis.values(canvas.chart, [0, 6, 12]),
    ["0", "6", "12 bar"],
    "the independent 0–12 bar scale labels are outside the plot");

  const bloomHost = new FakeElement(new FakeDocument());
  bloomHost.clientWidth = 300;
  drawSeries(bloomHost, [[0, 92], [10, 94]], 94, "#527c6c", {
    xMin: 0, xMax: 10, unit: "°C",
    bloomInterval: {start: 2, end: 4}});
  const bloomPlot = bloomHost.chart;
  bloomPlot.bbox = {left: 10, top: 20, width: 100, height: 60};
  bloomPlot.scales.x = {min: 0, max: 10};
  bloomPlot.valToPos = value => 10 + value * 10;
  bloomPlot.options.hooks.drawClear[1](bloomPlot);
  assert.deepEqual(bloomPlot.fillRects, [[30, 20, 20, 60]],
    "the chart shades the stored bloom interval inside the plot bounds");
  const plainBloomHost = new FakeElement(new FakeDocument());
  plainBloomHost.clientWidth = 300;
  drawSeries(plainBloomHost, [[0, 92], [10, 94]], 94, "#527c6c", {
    xMin: 0, xMax: 10, unit: "°C"});
  plainBloomHost.chart.options.hooks.drawClear[1](plainBloomHost.chart);
  assert.deepEqual(plainBloomHost.chart.fillRects, [],
    "disabled or legacy recipes have no bloom background");

  const narrowHost = new FakeElement(new FakeDocument());
  narrowHost.clientWidth = 240;
  drawSeries(narrowHost, [[0, 92], [1, 93], [2, 94]], 94, "#527c6c", {
    xMin: 0, xMax: 2, unit: "°C",
    secondary: {rows: [[0, 50], [1, 50], [2, 50]], color: "#956536"},
    secondaryOverlays: [{rows: [[0, 60], [1, 60], [2, 60]],
      color: "#8b6fb1"}],
    tertiary: {rows: [[0, 0.8], [1, 1.0], [2, 1.2]], color: "#54768b"},
    pressure: {rows: [[0, 8], [1, 9], [2, 10]], color: "#c14a90"}});
  const narrowOptions = narrowHost.chart.options;
  const leftAxisWidth = narrowOptions.axes.reduce((width, axis, index) =>
    width + (index === 1 || axis.side === 3 ? axis.size || 0 : 0), 0);
  const rightAxisWidth = narrowOptions.axes.reduce((width, axis) =>
    width + (axis.side === 1 ? axis.size || 0 : 0), 0);
  const plotWidth = narrowOptions.width - narrowOptions.padding[1] -
    narrowOptions.padding[3] - leftAxisWidth - rightAxisWidth;
  assert.equal(narrowOptions.width, 240);
  assert.ok(plotWidth > 0,
    "the mobile chart keeps positive plot width beside its side axes");

  let created;
  const client = createAnalysisWorker(class extends FakeWorker {
    constructor(url) { super(url); created = this; }
  });
  assert.match(created.url, /^analysis-worker\.js\?v=\d+$/,
    "the default analysis worker URL is cache-versioned");
  const pending = client.request({type: "reset", filename: "capture.jsonl"});
  const requestId = created.sent[0].request_id;
  assert.equal(created.sent[0].type, "reset");
  created.deliver({type: "reset", filename: "capture.jsonl", request_id: requestId});
  assert.equal((await pending).filename, "capture.jsonl");
  client.terminate();
  assert.equal(created.terminated, true);

  let cappedWorker;
  const capped = createAnalysisWorker(class extends FakeWorker {
    constructor(url) { super(url); cappedWorker = this; }
  });
  const queued = Array.from({length: 8}, (_, index) =>
    capped.request({type: "test", index}));
  await assert.rejects(capped.request({type: "overflow"}),
    error => error.code === "worker_queue_full");
  for (const message of cappedWorker.sent) {
    cappedWorker.deliver({type: "ok", worker_request_id: message.worker_request_id});
  }
  await Promise.all(queued);
  capped.terminate();

  const settingsSections = [...shippedIndexHtml.matchAll(/<details\b[^>]*>/g)]
    .map(match => match[0]).filter(tag => tag.includes("settings-area"));
  assert.ok(settingsSections.length > 0);
  assert.ok(settingsSections.every(tag => !/\sopen(?:\s|=|>)/.test(tag)),
    "all settings sections start collapsed in the production HTML");
  assert.ok(shippedHtmlIds.has("machine-power-settings"));
  assert.ok(shippedHtmlIds.has("machine-power-form"));
  for (const id of ["graph-temperature", "graph-heat", "graph-pump", "graph-flow",
      "graph-series-status", "stored-graph-temperature", "stored-graph-heat",
      "stored-graph-pump", "stored-graph-flow", "stored-graph-series-status",
      "stored-scale-chart", "stored-scale-value", "display-rotation-select",
      "display-rotation-save", "display-rotation-retry",
      "display-rotation-reload", "display-rotation-status"]) {
    assert.ok(shippedHtmlIds.has(id), "the graph preference UI ID is present: " + id);
  }
  assert.match(shippedIndexHtml, /<option value="1">Landscape<\/option>/,
    "the persistent screen setting exposes the default CoreS3 landscape orientation");
  assert.match(shippedIndexHtml, /id="steam-indicator"[^>]+hidden/);
  assert.doesNotMatch(shippedIndexHtml, /controller-token|controller-auth-form/);
  for (const id of ["mode-source", "log-mode-source", "header-bluetooth",
      "header-pressure", "header-pump", "task-view-panel"]) {
    assert.ok(shippedHtmlIds.has(id));
  }
  const baseFrame = [0x81, 0x00, ...new Array(15).fill(0), 0x01];
  const capture = "truncated\n" + JSON.stringify({origin: "mirrored", source: "gicar",
    hex: baseFrame.map(value => value.toString(16).padStart(2, "0")).join("")}) + "\n";
  const latest = latestGicarFrameFromCapture(capture);
  assert.deepEqual(latest, baseFrame);
  const brew = buildSemanticCommand("brew_toggle", latest);
  const brewBytes = Array.from(brew.payload_hex.match(/../g), value => parseInt(value, 16));
  assert.equal(brew.direction, "gicar_to_lcc");
  assert.equal(brewBytes[1] & 0x08, 0x08);
  assert.equal(brewBytes.slice(0, -1).reduce((sum, value) => sum + value, 0) & 0x7f,
    brewBytes[17]);
  const steam = buildSemanticCommand("steam_toggle", latest);
  const steamBytes = Array.from(steam.payload_hex.match(/../g), value => parseInt(value, 16));
  assert.equal(steamBytes[1] & 0x10, 0x10);
  assert.equal(steamBytes.slice(0, -1).reduce((sum, value) => sum + value, 0) & 0x7f,
    steamBytes[17]);
  const pressedFrame = latest.slice();
  pressedFrame[1] = 0x08;
  pressedFrame[17] = pressedFrame.slice(0, -1).reduce((sum, value) => sum + value, 0) & 0x7f;
  assert.throws(() => buildSemanticCommand("brew_toggle", pressedFrame),
    /already reported as pressed/);
  await testBootKeepsRawSettingsTextAcrossPollsAndSave();
  await testIncrementalLiveGraphsAndSessionIsolation();
  await testTaskViewBrowserActionsRecipesAndWake();
  testShotStatisticsCalendarAndCoverage();
  await testShotStatisticsConsumer();
  await testFlowFitDisclosure();
  await testStoredShotHistoryInteraction();
  await testScaleControlsAndLiveReadings();
  console.log("PASS board-hosted dashboard uses a Worker and the typed controller API");
}

main().catch(error => { console.error(error); process.exitCode = 1; });
